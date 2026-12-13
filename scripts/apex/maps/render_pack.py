#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render an APEX Mesh OS offline map pack from OpenStreetMap data, on your own machine.

No tile is taken from tile.openstreetmap.org or any other tile service: the map is built
locally from a Geofabrik OSM extract.

  1. Vector tiles: Planetiler (Docker) turns the .osm.pbf extract into an OpenMapTiles
     .mbtiles file (`--prepare` below runs it).
  2. Raster tiles: TileServer GL (Docker, bound to 127.0.0.1 only) draws each 256 px PNG
     with its bundled OSM Bright / basic style.
  3. Each PNG is reduced to a 256-colour palette PNG (about a third of the size; the
     T-Deck decodes it with lodepng) and written as <out>/<region>/MAPS/osm/z/x/y.png,
     the folder layout the T-Deck map reads from the SD card.

The run resumes: tiles already on disk are skipped. At the end it writes
<region>/MAPS/osm/apex-pack.json (counts and bytes per zoom, attribution, checksum).

  python3 render_pack.py --prepare --region south-florida --work ~/apex-maps
  python3 render_pack.py --region south-florida --work ~/apex-maps --zip
"""
import argparse, concurrent.futures as cf, hashlib, io, json, os, subprocess, sys, threading, time, urllib.request, zipfile

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import tilemath  # noqa: E402

TS_PORT = 18087
TS_NAME = "apex-tileserver"


def sh(cmd):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, check=True)


def prepare(work, extract):
    os.makedirs(work, exist_ok=True)
    mb = os.path.join(work, extract + ".mbtiles")
    if os.path.exists(mb) and os.path.getsize(mb) > 1 << 20:
        print("vector tiles already built:", mb)
        return mb
    sh(["docker", "run", "--rm", "--name", "apex-planetiler", "-e", "JAVA_TOOL_OPTIONS=-Xmx5g",
        "-v", os.path.abspath(work) + ":/data", "ghcr.io/onthegomap/planetiler:latest",
        "--download", "--area=" + extract, "--minzoom=0", "--maxzoom=14",
        "--output=/data/%s.mbtiles" % extract, "--force"])
    return mb


def tileserver_up(work, extract):
    try:
        urllib.request.urlopen("http://127.0.0.1:%d/styles.json" % TS_PORT, timeout=3).read()
        return
    except Exception:
        pass
    subprocess.run(["docker", "rm", "-f", TS_NAME], capture_output=True)
    sh(["docker", "run", "-d", "--rm", "--name", TS_NAME, "-v", os.path.abspath(work) + ":/data",
        "-p", "127.0.0.1:%d:8080" % TS_PORT, "maptiler/tileserver-gl:latest", "--mbtiles", extract + ".mbtiles"])
    for _ in range(90):
        try:
            urllib.request.urlopen("http://127.0.0.1:%d/styles.json" % TS_PORT, timeout=3).read()
            return
        except Exception:
            time.sleep(2)
    sys.exit("tileserver did not come up")


def style_id():
    styles = json.load(urllib.request.urlopen("http://127.0.0.1:%d/styles.json" % TS_PORT))
    ids = [s["id"] for s in styles]
    for pref in ("osm-bright", "basic-preview", "basic"):
        if pref in ids:
            return pref
    return ids[0]


def quantize(png):
    im = Image.open(io.BytesIO(png)).convert("RGB")
    q = im.quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    b = io.BytesIO()
    q.save(b, "PNG", optimize=True)
    return b.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--region", default="south-florida")
    ap.add_argument("--regions", default=os.path.join(HERE, "regions.json"))
    ap.add_argument("--work", default=os.path.expanduser("~/apex-maps"))
    ap.add_argument("--out", default=None, help="pack folder (default <work>/packs)")
    ap.add_argument("--prepare", action="store_true", help="build the vector tiles first")
    ap.add_argument("--threads", type=int, default=6)
    ap.add_argument("--zip", action="store_true", help="also write <region>-sd-pack.zip for copying from a PC")
    ap.add_argument("--count-only", action="store_true")
    a = ap.parse_args()

    cfg = json.load(open(a.regions))
    reg = next(r for r in cfg["regions"] if r["id"] == a.region)
    parts = reg["parts"]
    per_zoom = tilemath.counts(parts)
    total = sum(per_zoom.values())
    print("region %s: %d tiles  %s" % (a.region, total, " ".join("z%d=%d" % kv for kv in sorted(per_zoom.items()))))
    if a.count_only:
        return

    if a.prepare:
        prepare(a.work, reg["osm_extract"])
    tileserver_up(a.work, reg["osm_extract"])
    sid = style_id()
    print("style:", sid)
    out = os.path.join(a.out or os.path.join(a.work, "packs"), a.region, "MAPS", "osm")
    os.makedirs(out, exist_ok=True)

    lock = threading.Lock()
    done = [0, 0, 0]  # rendered, skipped, failed
    t0 = time.time()

    def one(zxy):
        z, x, y = zxy
        path = os.path.join(out, str(z), str(x), "%d.png" % y)
        if os.path.exists(path) and os.path.getsize(path) > 0:
            with lock:
                done[1] += 1
            return
        url = "http://127.0.0.1:%d/styles/%s/%d/%d/%d.png" % (TS_PORT, sid, z, x, y)
        for attempt in range(3):
            try:
                png = urllib.request.urlopen(url, timeout=60).read()
                data = quantize(png)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                tmp = path + ".part"
                with open(tmp, "wb") as f:
                    f.write(data)
                os.replace(tmp, path)
                with lock:
                    done[0] += 1
                return
            except Exception as e:  # retry, then count as failed
                err = e
                time.sleep(1 + attempt)
        with lock:
            done[2] += 1
        print("failed", z, x, y, err, flush=True)

    with cf.ThreadPoolExecutor(a.threads) as ex:
        for i, _ in enumerate(ex.map(one, tilemath.walk(parts))):
            if i % 2000 == 0:
                el = time.time() - t0
                print("  %d/%d  rendered=%d skipped=%d failed=%d  %.0fs" % (i, total, done[0], done[1], done[2], el), flush=True)
    print("rendered=%d skipped=%d failed=%d" % tuple(done))

    # manifest: per-zoom count + bytes, and a checksum over "z/x/y sha256" lines in walk order
    zb, zc, h = {}, {}, hashlib.sha256()
    for z, x, y in tilemath.walk(parts):
        p = os.path.join(out, str(z), str(x), "%d.png" % y)
        if not os.path.exists(p):
            continue
        data = open(p, "rb").read()
        zb[z] = zb.get(z, 0) + len(data)
        zc[z] = zc.get(z, 0) + 1
        h.update(("%d/%d/%d %s\n" % (z, x, y, hashlib.sha256(data).hexdigest())).encode())
    man = {
        "format": "apex-map-pack/1", "id": reg["id"], "name": reg["name"], "note": reg.get("note", ""),
        "layout": "MAPS/osm/{z}/{x}/{y}.png", "tile_size": 256, "image": "png8",
        "attribution": cfg["attribution"], "style": sid,
        "parts": parts, "tiles": sum(zc.values()), "bytes": sum(zb.values()),
        "zooms": {str(z): {"tiles": zc[z], "bytes": zb[z], "avg": zb[z] // max(1, zc[z])} for z in sorted(zc)},
        "sha256": h.hexdigest(), "built": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
    }
    json.dump(man, open(os.path.join(out, "apex-pack.json"), "w"), indent=1)
    print(json.dumps({k: man[k] for k in ("tiles", "bytes", "sha256")}))

    if a.zip:
        zp = os.path.join(a.out or os.path.join(a.work, "packs"), a.region + "-sd-pack.zip")
        root = os.path.join(a.out or os.path.join(a.work, "packs"), a.region)
        with zipfile.ZipFile(zp + ".part", "w", zipfile.ZIP_STORED, allowZip64=True) as zf:
            for dp, _, files in os.walk(os.path.join(root, "MAPS")):
                for fn in sorted(files):
                    full = os.path.join(dp, fn)
                    zf.write(full, os.path.relpath(full, root))
        os.replace(zp + ".part", zp)
        print("zip:", zp, os.path.getsize(zp))


if __name__ == "__main__":
    main()
