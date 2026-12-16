#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check a finished region pack before it is uploaded.

  verify_pack.py --packs packs-v4 --id florida-state [--catalog catalog-states.json] [--cache cache-florida]
                 [--sample 300]

Reads <id>.pmtiles with its own PMTiles v3 reader (not the writer's code) and checks:
  - header: magic, version 3, PNG tiles, gzip directories, zoom range = <id>.json
  - size and SHA-256 of the file = <id>.json ("bytes", "sha256")
  - every directory entry points inside the tile data; addressed tiles and unique tiles = <id>.json
  - with --catalog: the pack holds exactly the region's tiles (catalog.region_tiles), no more, no less
  - a random sample of tiles decodes as a 256x256 PNG (8-bit palette, what the T-Deck decodes),
    and with --cache equals the cached tile it was packed from
Prints OK or the first problems found and exits 1.
"""
import argparse, gzip, hashlib, io, json, os, random, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)


def varint(b, i):
    v = s = 0
    while True:
        c = b[i]; i += 1
        v |= (c & 0x7F) << s; s += 7
        if not c & 0x80:
            return v, i


def read_dir(buf):
    b = gzip.decompress(buf)
    n, i = varint(b, 0)
    ids, runs, lens, offs = [], [], [], []
    last = 0
    for _ in range(n):
        d, i = varint(b, i); last += d; ids.append(last)
    for _ in range(n):
        v, i = varint(b, i); runs.append(v)
    for _ in range(n):
        v, i = varint(b, i); lens.append(v)
    for k in range(n):
        v, i = varint(b, i)
        offs.append(offs[k - 1] + lens[k - 1] if v == 0 and k > 0 else v - 1)
    return list(zip(ids, offs, lens, runs))


def id_to_zxy(tid):
    z = 0; acc = 0
    while True:
        n = (1 << z) * (1 << z)
        if tid < acc + n:
            break
        acc += n; z += 1
    pos = tid - acc
    n = 1 << z
    x = y = 0
    s = 1
    t = pos
    while s < n:                                    # Hilbert curve index -> x, y (as in the PMTiles spec)
        rx = 1 & (t // 2); ry = 1 & (t ^ rx)
        if ry == 0:
            if rx == 1:
                x = s - 1 - x; y = s - 1 - y
            x, y = y, x
        x += s * rx; y += s * ry
        t //= 4; s *= 2
    return z, x, y


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--packs", required=True); ap.add_argument("--id", required=True)
    ap.add_argument("--catalog"); ap.add_argument("--cache"); ap.add_argument("--sample", type=int, default=300)
    a = ap.parse_args()
    p = os.path.join(a.packs, a.id + ".pmtiles")
    info = json.load(open(os.path.join(a.packs, a.id + ".json")))
    bad = []
    size = os.path.getsize(p)
    if size != info["bytes"]:
        bad.append("file is %d bytes, json says %d" % (size, info["bytes"]))
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for c in iter(lambda: f.read(1 << 20), b""): h.update(c)
    if h.hexdigest() != info["sha256"]:
        bad.append("sha256 differs from json")
    f = open(p, "rb")
    hdr = f.read(127)
    if hdr[:7] != b"PMTiles" or hdr[7] != 3:
        sys.exit("not a PMTiles v3 file")
    (root_off, root_len, meta_off, meta_len, leaf_off, leaf_len, data_off, data_len) = struct.unpack("<8Q", hdr[8:72])
    addressed, n_entries, n_contents = struct.unpack("<3Q", hdr[72:96])
    clustered, icomp, tcomp, ttype, minz, maxz = hdr[96:102]
    if (icomp, tcomp, ttype) != (2, 1, 2):
        bad.append("header compression/type %d/%d/%d, want gzip dirs, raw PNG" % (icomp, tcomp, ttype))
    if (minz, maxz) != (info["zmin"], info["zmax"]):
        bad.append("header zooms %d-%d, json %d-%d" % (minz, maxz, info["zmin"], info["zmax"]))
    if data_off + data_len != size:
        bad.append("tile data does not end at the end of the file")
    f.seek(root_off); root = read_dir(f.read(root_len))
    entries = []
    for e in root:
        if e[3] == 0:                               # leaf directory
            f.seek(leaf_off + e[1]); entries += read_dir(f.read(e[2]))
        else:
            entries.append(e)
    tiles = {}
    for tid, off, ln, run in entries:
        if off + ln > data_len:
            bad.append("entry %d points past the tile data" % tid); break
        for k in range(run):
            tiles[tid + k] = (off, ln)
    if len(tiles) != addressed or addressed != info["tiles"]:
        bad.append("addressed tiles: dirs %d, header %d, json %d" % (len(tiles), addressed, info["tiles"]))
    if n_contents != info["unique"]:
        bad.append("unique tiles: header %d, json %d" % (n_contents, info["unique"]))
    meta = json.loads(gzip.decompress((f.seek(meta_off), f.read(meta_len))[1]))
    if "OpenStreetMap" not in meta.get("attribution", ""):
        bad.append("attribution missing in the metadata")
    if a.catalog:
        import catalog as catmod
        reg = [r for r in catmod.load_catalog(a.catalog)["regions"] if r["id"] == a.id]
        if not reg:
            bad.append("%s not in %s" % (a.id, a.catalog))
        else:
            import pmtiles_writer
            want = {pmtiles_writer.zxy_to_id(z, x, y) for z, s in catmod.region_tiles(reg[0]).items() for x, y in s}
            if want != set(tiles):
                bad.append("tiles differ from the catalog: %d missing, %d extra" % (len(want - set(tiles)), len(set(tiles) - want)))
    from PIL import Image
    rnd = random.Random(1)
    ids = sorted(tiles)
    for tid in rnd.sample(ids, min(a.sample, len(ids))):
        off, ln = tiles[tid]
        f.seek(data_off + off); d = f.read(ln)
        z, x, y = id_to_zxy(tid)
        try:
            im = Image.open(io.BytesIO(d)); im.load()
            if im.size != (256, 256) or im.mode != "P":
                bad.append("tile %d/%d/%d is %s %s" % (z, x, y, im.size, im.mode))
        except Exception as e:
            bad.append("tile %d/%d/%d does not decode: %s" % (z, x, y, e))
        if a.cache:
            cp = os.path.join(a.cache, str(z), str(x), "%d.png" % y)
            if not os.path.exists(cp) or open(cp, "rb").read() != d:
                bad.append("tile %d/%d/%d differs from the cache" % (z, x, y))
        if len(bad) > 10:
            break
    print("%s: %d tiles (%d unique), %.1f MB, z%d-%d, %d sampled" % (
        a.id, addressed, n_contents, size / 1e6, minz, maxz, min(a.sample, len(ids))))
    if bad:
        print("PROBLEMS:"); [print("  " + b) for b in bad]; sys.exit(1)
    print("OK")


if __name__ == "__main__":
    main()
