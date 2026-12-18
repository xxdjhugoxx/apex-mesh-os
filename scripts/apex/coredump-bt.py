#!/usr/bin/env python3
"""Backtraces of every task in an ESP32-S3 core dump (ELF format), without gdb.
Usage: coredump-bt.py <coredump: raw partition dump, core ELF, or a report folder> <firmware.elf> [addr2line]
A report folder is one the T-Deck wrote by itself (0.4.8.3+): /APEX/reports/<date-time>-<version>/ with
summary.txt and core.elf; the summary is printed first.
Reads the per-task NT_PRSTATUS notes (pc, ps, ..., a0..a15), unwinds the windowed-ABI stack the way
esp_backtrace does (caller pc = a0, caller sp = [sp-12], caller a0 = [sp-16]) through the dumped
memory, and names each pc with addr2line."""
import os, struct, subprocess, sys

def load(path):
    b = open(path, 'rb').read()
    i = b.find(b'\x7fELF')
    if i < 0: sys.exit('no ELF in ' + path)
    return b[i:]

if len(sys.argv) < 3: sys.exit(__doc__)
src = sys.argv[1]
if os.path.isdir(src):   # a report folder from the SD card
    summ = os.path.join(src, 'summary.txt')
    if os.path.exists(summ):
        print(open(summ, encoding='utf-8', errors='replace').read().rstrip()); print('-' * 60)
    src = os.path.join(src, 'core.elf')
    if not os.path.exists(src): sys.exit('no core.elf in that report (the summary above is all there is)')
core = load(src); exe = sys.argv[2]
a2l = sys.argv[3] if len(sys.argv) > 3 else 'xtensa-esp32s3-elf-addr2line'
e_phoff, = struct.unpack_from('<I', core, 28)
e_phentsize, e_phnum = struct.unpack_from('<HH', core, 42)
mem, notes = [], []
for k in range(e_phnum):
    p_type, off, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from('<8I', core, e_phoff + k * e_phentsize)
    if p_type == 1: mem.append((vaddr, core[off:off + filesz]))
    elif p_type == 4:
        o, end = off, off + filesz
        while o + 12 <= end:
            nsz, dsz, typ = struct.unpack_from('<3I', core, o); o += 12
            name = core[o:o + nsz].split(b'\0')[0]; o += (nsz + 3) & ~3
            notes.append((name, typ, core[o:o + dsz])); o += (dsz + 3) & ~3

def rd(addr):
    for va, d in mem:
        if va <= addr and addr + 4 <= va + len(d): return struct.unpack_from('<I', d, addr - va)[0]
    return None

def name_of(tcb):
    s = b''
    for va, d in mem:
        if va <= tcb + 0x38 < va + len(d):
            s = d[tcb + 0x38 - va: tcb + 0x38 - va + 16].split(b'\0')[0]; break
    return s.decode('latin1', 'replace')

def sym(pcs):
    out = subprocess.run([a2l, '-pfiaC', '-e', exe] + ['0x%08x' % p for p in pcs], capture_output=True, text=True).stdout
    return out.strip().splitlines()

extra = [d for n, t, d in notes if n == b'EXTRA_INFO']
crashed = None
if extra:
    w = struct.unpack_from('<%dI' % (len(extra[0]) // 4), extra[0])
    crashed = w[0]
    print('EXTRA_INFO: crashed task TCB 0x%08x; regs %s' % (w[0], ' '.join('%x' % x for x in w[1:])))
for n, t, d in notes:
    if n == b'ESP_CORE_DUMP_INFO':
        print('core dump info:', d[:4].hex(), 'app sha256', d[4:].split(b'\0')[0].decode('latin1'))
for n, t, d in notes:
    if t != 1 or len(d) < 72 + 4 * 128: continue   # NT_PRSTATUS
    tcb = struct.unpack_from('<I', d, 24)[0]       # pr_pid = the task's TCB
    r = struct.unpack_from('<128I', d, 72)
    pc, ps, ar = r[0], r[1], r[64:]   # pc ps lbeg lend lcount sar windowstart windowbase reserved[56] ar[64]
    a0, sp = ar[0], ar[1]
    pcs = [pc]
    cur_pc, cur_a0, cur_sp = pc, a0, sp
    for _ in range(40):
        if not cur_a0: break
        nxt = (cur_a0 & 0x3fffffff) | (cur_pc & 0xc0000000)
        if nxt < 0x40000000: break
        ra, rs = rd(cur_sp - 16), rd(cur_sp - 12)
        pcs.append(nxt)
        if rs is None or ra is None or rs <= cur_sp: break
        cur_pc, cur_a0, cur_sp = nxt, ra, rs
    print('\n=== task "%s" (TCB 0x%08x)%s  pc=0x%08x sp=0x%08x' % (name_of(tcb), tcb, '  <== CRASHED (current task)' if tcb == crashed else '', pc, sp))
    for k, line in enumerate(sym([p - (3 if k else 0) for k, p in enumerate(pcs)])):
        print('  #%-2d %s' % (k, line))
