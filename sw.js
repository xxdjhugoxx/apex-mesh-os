// APEX Mesh OS installer: "Download one ZIP" for browsers that cannot write to the card directly.
// The page posts the plan ({name, url, size} maps and {name, text} region.txt files); a download of
// zip/<id>/APEX-maps.zip is answered here with one streamed ZIP: STORE (no compression), ZIP64 always,
// CRC-32 computed on the fly and written in a data descriptor after each file. Nothing is kept in memory
// but the piece in flight. Unzip it onto the card's top folder: it holds MAPS/<id>/<id>.pmtiles + region.txt.
'use strict';
const plans = new Map();
self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', e => e.waitUntil(self.clients.claim()));
self.addEventListener('message', e => {
  const m = e.data || {};
  if (m.type === 'apex-zip' && /^[a-z0-9]{4,20}$/.test(m.id) && Array.isArray(m.files)) plans.set(m.id, m.files);
});
self.addEventListener('fetch', e => {
  const u = new URL(e.request.url);
  const k = u.pathname.match(/\/zip\/([a-z0-9]{4,20})\/APEX-maps\.zip$/);
  if (!k || u.origin !== self.location.origin) return;
  const files = plans.get(k[1]);
  if (!files) { e.respondWith(new Response('This download has expired: click Download one ZIP again.', {status: 404})); return; }
  plans.delete(k[1]);
  e.respondWith(zipResponse(files));
});

const CRC = (() => { const t = new Uint32Array(256); for (let n = 0; n < 256; n++) { let c = n; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[n] = c >>> 0; } return t; })();
function crc32(c, d) { c = ~c >>> 0; for (let i = 0; i < d.length; i++) c = CRC[(c ^ d[i]) & 255] ^ (c >>> 8); return ~c >>> 0; }

class W {   // little-endian writer
  constructor(n) { this.b = new Uint8Array(n); this.v = new DataView(this.b.buffer); this.o = 0; }
  u16(x) { this.v.setUint16(this.o, x, true); this.o += 2; return this; }
  u32(x) { this.v.setUint32(this.o, x >>> 0, true); this.o += 4; return this; }
  u64(x) { this.v.setUint32(this.o, x % 0x100000000, true); this.v.setUint32(this.o + 4, Math.floor(x / 0x100000000), true); this.o += 8; return this; }
  bytes(a) { this.b.set(a, this.o); this.o += a.length; return this; }
}
const enc = new TextEncoder();
// MS-DOS time of now (the files are new copies).
function dosTime() { const d = new Date(); return [(d.getHours() << 11) | (d.getMinutes() << 5) | (d.getSeconds() >> 1), ((d.getFullYear() - 1980) << 9) | ((d.getMonth() + 1) << 5) | d.getDate()]; }

function localHeader(name, t) {
  return new W(30 + name.length + 20).u32(0x04034b50).u16(45).u16(0x0808).u16(0).u16(t[0]).u16(t[1])
    .u32(0).u32(0xFFFFFFFF).u32(0xFFFFFFFF).u16(name.length).u16(20).bytes(name)
    .u16(0x0001).u16(16).u64(0).u64(0).b;
}
function descriptor(crc, size) { return new W(24).u32(0x08074b50).u32(crc).u64(size).u64(size).b; }
function centralHeader(f, t) {
  return new W(46 + f.nameB.length + 28).u32(0x02014b50).u16(45).u16(45).u16(0x0808).u16(0).u16(t[0]).u16(t[1])
    .u32(f.crc).u32(0xFFFFFFFF).u32(0xFFFFFFFF).u16(f.nameB.length).u16(28).u16(0).u16(0).u16(0).u32(0).u32(0xFFFFFFFF)
    .bytes(f.nameB).u16(0x0001).u16(24).u64(f.size).u64(f.size).u64(f.offset).b;
}
function zipLength(files) {
  let n = 0;
  for (const f of files) {
    const nl = enc.encode(f.name).length, size = f.text !== undefined ? enc.encode(f.text).length : f.size;
    n += 30 + nl + 20 + size + 24 + 46 + nl + 28;
  }
  return n + 56 + 20 + 22;
}

function zipResponse(files) {
  const t = dosTime();
  const done = [];
  let offset = 0, i = 0, reader = null, cur = null;
  const stream = new ReadableStream({
    async pull(ctl) {
      try {
        if (cur && reader) {   // inside a map file: pass the next piece through
          const {done: end, value} = await reader.read();
          if (!end) {
            cur.crc = crc32(cur.crc, value); cur.got += value.length; offset += value.length;
            if (cur.got > cur.size) throw new Error(cur.name + ': more bytes than expected');
            ctl.enqueue(value); return;
          }
          if (cur.got !== cur.size) throw new Error(cur.name + ': ' + cur.got + ' of ' + cur.size + ' bytes');
          const d = descriptor(cur.crc, cur.size); ctl.enqueue(d); offset += d.length;
          done.push(cur); cur = null; reader = null; return;
        }
        if (i < files.length) {
          const f = files[i++];
          const nameB = enc.encode(f.name);
          const h = localHeader(nameB, t);
          const entry = {name: f.name, nameB, offset, crc: 0, size: 0, got: 0};
          ctl.enqueue(h); offset += h.length;
          if (f.text !== undefined) {
            const body = enc.encode(f.text);
            entry.crc = crc32(0, body); entry.size = body.length;
            ctl.enqueue(body); offset += body.length;
            const d = descriptor(entry.crc, entry.size); ctl.enqueue(d); offset += d.length;
            done.push(entry); return;
          }
          const r = await fetch(f.url, {cache: 'no-store'});
          if (!r.ok) throw new Error('HTTP ' + r.status + ' for ' + f.url);
          entry.size = f.size; cur = entry; reader = r.body.getReader();
          return;
        }
        // central directory, ZIP64 end record + locator, end record
        const cdStart = offset;
        for (const f of done) { const c = centralHeader(f, t); ctl.enqueue(c); offset += c.length; }
        const cdSize = offset - cdStart, z64 = offset;
        ctl.enqueue(new W(56).u32(0x06064b50).u64(44).u16(45).u16(45).u32(0).u32(0).u64(done.length).u64(done.length).u64(cdSize).u64(cdStart).b);
        ctl.enqueue(new W(20).u32(0x07064b50).u32(0).u64(z64).u32(1).b);
        ctl.enqueue(new W(22).u32(0x06054b50).u16(0).u16(0).u16(0xFFFF).u16(0xFFFF).u32(0xFFFFFFFF).u32(0xFFFFFFFF).u16(0).b);
        ctl.close();
      } catch (err) { ctl.error(err); }
    },
    cancel() { if (reader) reader.cancel(); },
  });
  return new Response(stream, {headers: {
    'Content-Type': 'application/zip',
    'Content-Disposition': 'attachment; filename="APEX-maps.zip"',
    'Content-Length': String(zipLength(files)),
  }});
}
