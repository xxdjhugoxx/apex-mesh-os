#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render the APEX map catalog into one PMTiles file per region.

  render_catalog.py --catalog catalog.json --work ~/apex-maps [--only id,level,...] [--threads 3]

Tiles are rendered once into a shared cache (<work>/cache-<source>/z/x/y.png) by TileServer GL
(OpenMapTiles vector tiles built by Planetiler from a Geofabrik extract), quantized to 256-colour
PNG, then packed per region into <work>/packs-v4/<id>.pmtiles with <id>.json beside it, and
<work>/packs-v4/index.json listing every built region (what map_server.py serves).
Resumable: cached tiles and finished packs are skipped. Run it niced:
  nice -n 15 ionice -c3 python3 render_catalog.py ...
"""
import argparse, concurrent.futures as cf, hashlib, io, json, os, sys, threading, time, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import catalog as catmod          # noqa: E402
import pmtiles_writer             # noqa: E402
from PIL import Image             # noqa: E402

SOURCES = {"florida": 18087, "usa": 18088}     # TileServer GL port per vector source (127.0.0.1 only)
ATTRIBUTION = ("Map data (c) OpenStreetMap contributors (ODbL), openstreetmap.org/copyright. "
               "Style (c) OpenMapTiles / MapTiler (CC-BY 4.0).")
LEVEL_ORDER = {"state": 0, "county": 1, "city": 2, "country": 3}
SEED_DIRS = ["packs/south-florida/MAPS/osm", "packs/florida-overview/MAPS/osm"]


def quantize(png):
    im = Image.open(io.BytesIO(png)).convert("RGB")
    q = im.quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    b = io.BytesIO()
    q.save(b, "PNG", optimize=True)
    return b.getvalue()


def style_id(port):
    ids = [s["id"] for s in json.load(urllib.request.urlopen("http://127.0.0.1:%d/styles.json" % port, timeout=10))]
    for pref in ("osm-bright", "basic-preview", "basic"):
        if pref in ids:
            return pref
    return ids[0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--catalog", required=True)
    ap.add_argument("--work", default=os.path.expanduser("~/apex-maps"))
    ap.add_argument("--only", default="", help="comma list of region ids and/or levels")
    ap.add_argument("--threads", type=int, default=3)
    ap.add_argument("--count-only", action="store_true")
    a = ap.parse_args()
    cat = catmod.load_catalog(a.catalog)
    want = set(filter(None, a.only.split(",")))
    regions = [r for r in cat["regions"] if not want or r["id"] in want or r["level"] in want]
    ids = [w for w in a.only.split(",") if w]
    if ids and all(any(r["id"] == w for r in cat["regions"]) for w in ids):
        regions.sort(key=lambda r: ids.index(r["id"]))          # ids only: render in the order given
    else:
        regions.sort(key=lambda r: (LEVEL_ORDER[r["level"]], r["id"]))
    out_dir = os.path.join(a.work, "packs-v4")
    os.makedirs(out_dir, exist_ok=True)
    lock = threading.Lock()

    for reg in regions:
        src = reg.get("source", "usa" if reg["level"] == "country" else "florida")
        pack = os.path.join(out_dir, reg["id"] + ".pmtiles")
        info_path = os.path.join(out_dir, reg["id"] + ".json")
        if os.path.exists(pack) and os.path.exists(info_path):
            print("done already:", reg["id"]); continue
        tiles = catmod.region_tiles(reg)
        total = sum(len(v) for v in tiles.values())
        print("%s %s: %d tiles z%d-%d (source %s)" % (reg["level"], reg["id"], total, reg["zmin"], reg["zmax"], src), flush=True)
        if a.count_only:
            continue
        port = SOURCES[src]
        try:
            sid = style_id(port)
        except Exception as e:
            print("  tileserver for %s not up on %d (%s): skipped" % (src, port, e), flush=True); continue
        cache = os.path.join(a.work, "cache-" + src)
        stats = [0, 0, 0]
        t0 = time.time()

        def one(zxy):
            z, x, y = zxy
            path = os.path.join(cache, str(z), str(x), "%d.png" % y)
            if os.path.exists(path):
                with lock: stats[1] += 1
                return
            if src == "florida":                      # tiles from the v0.3 packs (same style): link
                for sd in SEED_DIRS:
                    seed = os.path.join(a.work, sd, str(z), str(x), "%d.png" % y)
                    if os.path.exists(seed):
                        os.makedirs(os.path.dirname(path), exist_ok=True)
                        try: os.link(seed, path)
                        except FileExistsError: pass
                        with lock: stats[1] += 1
                        return
            url = "http://127.0.0.1:%d/styles/%s/%d/%d/%d.png" % (port, sid, z, x, y)
            err = None
            for attempt in range(4):
                try:
                    data = quantize(urllib.request.urlopen(url, timeout=90).read())
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    with open(path + ".part", "wb") as f: f.write(data)
                    os.replace(path + ".part", path)
                    with lock: stats[0] += 1
                    return
                except Exception as e:
                    err = e; time.sleep(2 + 3 * attempt)
            with lock: stats[2] += 1
            print("  failed %d/%d/%d %s" % (z, x, y, err), flush=True)

        order = [(z, x, y) for z in sorted(tiles) for (x, y) in sorted(tiles[z])]
        step = 20000                                  # in chunks: a whole state queued at once is GBs of futures
        with cf.ThreadPoolExecutor(a.threads) as ex:
            for c0 in range(0, len(order), step):
                list(ex.map(one, order[c0:c0 + step]))
                el = time.time() - t0
                print("  %d/%d rendered=%d cached=%d failed=%d %.0fs" % (min(c0 + step, total), total, stats[0], stats[1], stats[2], el), flush=True)
        if stats[2]:
            print("  %d tiles failed: pack not written (run again)" % stats[2], flush=True); continue

        def loader(z, x, y):
            def rd():
                with open(os.path.join(cache, str(z), str(x), "%d.png" % y), "rb") as f:
                    return f.read()
            return rd

        def gen():                                    # data read lazily, in PMTiles order, by the writer
            for z, x, y in order:
                yield z, x, y, loader(z, x, y)
        meta = {"name": reg["name"], "apex_id": reg["id"], "level": reg["level"], "format": "png",
                "type": "baselayer", "attribution": ATTRIBUTION, "style": sid,
                "built": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
        st = pmtiles_writer.write(pack, gen(), meta, reg["bbox"], min(reg["zmax"], reg["zmin"] + 4))
        h = hashlib.sha256()
        with open(pack, "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""): h.update(chunk)
        zoom_tiles = {str(z): len(v) for z, v in sorted(tiles.items())}
        info = {"id": reg["id"], "level": reg["level"], "name": reg["name"], "bbox": reg["bbox"],
                "zmin": reg["zmin"], "zmax": reg["zmax"], "tiles": st["tiles"], "unique": st["unique"],
                "bytes": st["bytes"], "sha256": h.hexdigest(), "built": meta["built"], "zoom_tiles": zoom_tiles,
                "file": reg["id"] + ".pmtiles"}
        json.dump(info, open(info_path, "w"), indent=1)
        print("  pack %s: %d tiles (%d unique) %.1f MB in %.0fs" % (reg["id"], st["tiles"], st["unique"], st["bytes"] / 1e6, time.time() - t0), flush=True)
        write_index(out_dir)
    write_index(out_dir)


def write_index(out_dir):
    regs = []
    for fn in sorted(os.listdir(out_dir)):
        if fn.endswith(".json") and fn != "index.json":
            try: regs.append(json.load(open(os.path.join(out_dir, fn))))
            except Exception: pass
    regs.sort(key=lambda r: (LEVEL_ORDER.get(r["level"], 9), r["name"]))
    json.dump({"format": "apex-map-index/1", "attribution": ATTRIBUTION, "regions": regs},
              open(os.path.join(out_dir, "index.json.part"), "w"), separators=(",", ":"))
    os.replace(os.path.join(out_dir, "index.json.part"), os.path.join(out_dir, "index.json"))


if __name__ == "__main__":
    main()
