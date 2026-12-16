#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Minimal PMTiles v3 writer for APEX raster packs (PNG tiles, gzip directories).

One file per region: header (127 B) | root directory | metadata | leaf directories | tile data.
Identical tiles (open water, empty land) are stored once: entries point at the same bytes, and
consecutive identical tiles collapse into one run. The firmware reads it with wadamesh's
PmTiles reader (src/ui-touch/PmTiles.cpp); test/test_apex_pmtiles.cpp checks a file from here.
"""
import gzip, hashlib, io, json, struct

M32 = 0xFFFFFFFF


def _rotate(n, x, y, rx, ry):
    if ry == 0:
        if rx != 0:
            x = (n - 1 - x) & M32
            y = (n - 1 - y) & M32
        x, y = y, x
    return x, y


def zxy_to_id(z, x, y):
    """Same as PmTiles::zxyToTileId (Hilbert order inside each zoom)."""
    tid = ((1 << (2 * z)) - 1) // 3
    if z == 0:
        return tid
    tx, ty, bit, scale = x, y, z - 1, 1 << (z - 1)
    while scale > 0:
        rx, ry = scale & tx, scale & ty
        tx, ty = _rotate(scale, tx, ty, rx, ry)
        tid += ((3 * rx) ^ ry) << bit
        bit -= 1
        scale >>= 1
    return tid


def _varint(v, out):
    while True:
        b = v & 0x7F
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return


def _serialize(entries):
    """entries: list of (tile_id, offset, length, run_length) sorted by tile_id."""
    out = bytearray()
    _varint(len(entries), out)
    last = 0
    for e in entries:
        _varint(e[0] - last, out); last = e[0]
    for e in entries:
        _varint(e[3], out)
    for e in entries:
        _varint(e[2], out)
    for i, e in enumerate(entries):
        if i > 0 and e[1] == entries[i - 1][1] + entries[i - 1][2]:
            _varint(0, out)
        else:
            _varint(e[1] + 1, out)
    return gzip.compress(bytes(out), mtime=0)


def _directories(entries, root_cap=16384 - 127, leaf_size=4096):
    root = _serialize(entries)
    if len(root) <= root_cap:
        return root, b""
    while True:
        leaves, root_entries, off = [], [], 0
        for i in range(0, len(entries), leaf_size):
            chunk = entries[i:i + leaf_size]
            data = _serialize(chunk)
            root_entries.append((chunk[0][0], off, len(data), 0))
            leaves.append(data); off += len(data)
        root = _serialize(root_entries)
        if len(root) <= root_cap:
            return root, b"".join(leaves)
        leaf_size *= 2


def write(path, tiles, meta, bounds, center_zoom, root_cap=16384 - 127, leaf_size=4096):
    """tiles: iterable of (z, x, y, png_bytes or a function returning them). bounds: (w, s, e, n) degrees.
    Tile data goes through a temporary file beside `path`, so a whole state never sits in RAM. Returns stats."""
    import os, tempfile, shutil
    items = sorted(((zxy_to_id(z, x, y), z, data) for z, x, y, data in tiles), key=lambda t: t[0])
    data_buf = tempfile.TemporaryFile(dir=os.path.dirname(os.path.abspath(path)))
    by_hash, entries = {}, []
    minz, maxz, addressed = 99, 0, 0
    for tid, z, data in items:
        if callable(data):
            data = data()
        minz, maxz = min(minz, z), max(maxz, z); addressed += 1
        h = hashlib.sha1(data).digest()
        if h in by_hash:
            off, ln = by_hash[h]
        else:
            off, ln = data_buf.tell(), len(data)
            data_buf.write(data); by_hash[h] = (off, ln)
        if entries and entries[-1][1] == off and entries[-1][0] + entries[-1][3] == tid:
            e = entries[-1]; entries[-1] = (e[0], e[1], e[2], e[3] + 1)
        else:
            entries.append((tid, off, ln, 1))
    root, leaves = _directories(entries, root_cap, leaf_size)
    meta_bytes = gzip.compress(json.dumps(meta, separators=(",", ":")).encode(), mtime=0)
    tile_len = data_buf.tell()
    root_off = 127
    meta_off = root_off + len(root)
    leaf_off = meta_off + len(meta_bytes)
    data_off = leaf_off + len(leaves)
    w, s, e, n = bounds
    hdr = b"PMTiles" + bytes([3])
    hdr += struct.pack("<QQQQQQQQ", root_off, len(root), meta_off, len(meta_bytes), leaf_off, len(leaves),
                       data_off, tile_len)
    hdr += struct.pack("<QQQ", addressed, len(entries), len(by_hash))
    hdr += bytes([1, 2, 1, 2, minz if items else 0, maxz])      # clustered, gzip dirs, raw tiles, png
    hdr += struct.pack("<iiii", int(w * 1e7), int(s * 1e7), int(e * 1e7), int(n * 1e7))
    hdr += bytes([center_zoom]) + struct.pack("<ii", int((w + e) / 2 * 1e7), int((s + n) / 2 * 1e7))
    assert len(hdr) == 127
    with open(path + ".part", "wb") as f:
        f.write(hdr); f.write(root); f.write(meta_bytes); f.write(leaves)
        data_buf.seek(0); shutil.copyfileobj(data_buf, f, 1 << 20)
    data_buf.close()
    os.replace(path + ".part", path)
    return {"tiles": addressed, "unique": len(by_hash), "entries": len(entries), "bytes": data_off + tile_len,
            "minzoom": minz, "maxzoom": maxz}
