#!/usr/bin/env bash
# APEX Mesh OS 0.4.8: no function may put a big frame on the T-Deck's 8-9 KB UI (loop) task stack.
# 0.4.7 shipped apexChBuild with 5.5 KB of locals; tapping Later in the setup wizard overflowed the
# stack and rebooted the T-Deck (the wizard then started again at Welcome). The simulator cannot
# catch this (its stacks are huge), so this reads every function's frame from the built ELF
# (Xtensa "entry a1, N") and fails on any frame >= LIMIT that is not a task of its own.
#   scripts/apex/check-stack-frames.sh [firmware.elf] [LIMIT bytes, default 2048]
set -euo pipefail
ELF="${1:-.pio/build/apex_tdeck/firmware.elf}"
LIMIT="${2:-2048}"
OD="${OBJDUMP:-$HOME/.platformio/packages/toolchain-xtensa-esp32s3/bin/xtensa-esp32s3-elf-objdump}"
# Functions that run on a task with its own (sized) stack, or reviewed upstream code:
ALLOW='apexWorker4Fn|tileFetchTaskFn|luaAudioWorker|readerFetchTaskFn|prefsWriterTask|apexSdStat4Worker'
# upstream wadamesh UI code, unchanged since 0.4.0 and run on hardware since (reviewed 0.4.8):
ALLOW="$ALLOW|chatVirtCreateMessageRow|openMessageInfoPopup"
bad=$("$OD" -d "$ELF" --no-show-raw-insn 2>/dev/null | awk -v lim="$LIMIT" '
  /^[0-9a-f]+ <.*>:$/ { fn = $2; first = 1; next }
  # Only a function'"'"'s FIRST instruction is its entry. objdump can lose step inside a function (Xtensa
  # instructions are 2 or 3 bytes) and read stray bytes as "entry a1, N" (0.4.8.1: a fake 31 KB frame in
  # RepeaterAdminProto::fmtDuration, a 70-byte function).
  first && /^ *[0-9a-f]+:\t/ { first = 0; if ($0 ~ /\tentry\ta1, /) { split($0, a, ", "); v = a[2]; n = (v ~ /^0x/) ? strtonum(v) : v + 0; if (n >= lim) print n, fn } }' \
  | c++filt | grep -vE "$ALLOW" || true)
if [ -n "$bad" ]; then echo "stack frames >= $LIMIT bytes (move big locals to the heap or a static):"; echo "$bad"; exit 1; fi
echo "stack frames: OK (none >= $LIMIT bytes outside the reviewed list)"
