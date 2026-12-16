#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Render the APEX overview map: the whole world at zoom 0-5 and the United States at 6-7.

It is the layer under every region pack, so a T-Deck with any map on its card can always
zoom out and pan to find its region, with or without GPS. It is drawn here, on our own
machine, from Natural Earth (public domain; naturalearthdata.com): land, water, lakes,
country and state lines, interstates and US highways, cities and state names. No tile comes
from any tile service.

Output: <out>/overview.pmtiles (PNG palette tiles, the format the T-Deck reads) and
<out>/overview.json (counts, bytes, sha256).

  python3 render_overview.py --ne <natural_earth dir> --roads <ne_10m_roads_north_america.zip> --out <dir>

Needs: pyshp, pillow.
"""
import argparse, hashlib, io, json, math, os, sys, time, zipfile

import shapefile
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import pmtiles_writer  # noqa: E402

SS = 2          # supersampling: draw at 512 px, reduce to 256
T = 256 * SS
WORLD_Z = 5     # the whole world up to here
US_Z = 7        # the United States up to here
# United States areas drawn at zoom 6-7 (w, s, e, n)
US_BOXES = [(-128.0, 23.0, -64.0, 50.5),     # lower 48 with the border lands
            (-170.0, 51.0, -129.0, 71.5),    # Alaska
            (-161.0, 18.5, -154.0, 22.5),    # Hawaii
            (-68.5, 17.5, -64.0, 19.0)]      # Puerto Rico and the Virgin Islands
BOUNDS = (-180.0, -85.0, 180.0, 85.0)

WATER = (160, 200, 240)
LAND = (248, 244, 240)
LAND_US = (246, 241, 232)
COUNTRY = (130, 120, 150)
STATE = (180, 160, 195)
INTERSTATE = (233, 132, 70)
FEDERAL = (240, 196, 90)
CITY = (40, 40, 48)
STATE_LABEL = (130, 110, 150)
HALO = (255, 255, 255)
ATTRIBUTION = "Overview: Natural Earth (public domain). Region maps: © OpenStreetMap contributors (ODbL)"

FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
FONT_B = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"


def mx(lon):
    return (lon + 180.0) / 360.0


def my(lat):
    lat = max(-85.0511, min(85.0511, lat))
    s = math.sin(math.radians(lat))
    return 0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)


def reader(path):
    z = zipfile.ZipFile(path)
    n = [x for x in z.namelist() if x.endswith(".shp")][0][:-4]
    return shapefile.Reader(shp=io.BytesIO(z.read(n + ".shp")), dbf=io.BytesIO(z.read(n + ".dbf")))


class Feat:
    __slots__ = ("pts", "bb", "kind", "minz", "hole")

    def __init__(self, ll, kind, minz, hole=False):
        self.pts = [(mx(x), my(y)) for x, y in ll]
        xs = [p[0] for p in self.pts]
        ys = [p[1] for p in self.pts]
        self.bb = (min(xs), min(ys), max(xs), max(ys))
        self.kind, self.minz, self.hole = kind, minz, hole


def parts(shape):
    idx = list(shape.parts) + [len(shape.points)]
    for i in range(len(idx) - 1):
        yield shape.points[idx[i]:idx[i + 1]]


def signed_area(ring):
    return sum(ring[i][0] * ring[i + 1][1] - ring[i + 1][0] * ring[i][1] for i in range(len(ring) - 1)) / 2


def load(ne, roads):
    polys, lines = [], []
    for sr in reader(os.path.join(ne, "ne_10m_admin_0_countries.zip")).iterShapeRecords():
        us = sr.record["ADM0_A3"] == "USA"
        for ring in parts(sr.shape):
            if len(ring) < 3:
                continue
            hole = signed_area(ring) > 0      # shapefile outer rings run clockwise
            polys.append(Feat(ring, "us" if us else "land", 0, hole))
    for sr in reader(os.path.join(ne, "ne_10m_lakes.zip")).iterShapeRecords():
        mz = float(sr.record["min_zoom"] or 0)
        for ring in parts(sr.shape):
            if len(ring) >= 3:
                polys.append(Feat(ring, "lake", max(0, mz - 2)))
    for sr in reader(os.path.join(ne, "ne_10m_admin_0_boundary_lines_land.zip")).iterShapeRecords():
        for ln in parts(sr.shape):
            lines.append(Feat(ln, "country", 1))
    for sr in reader(os.path.join(ne, "ne_10m_admin_1_states_provinces_lines.zip")).iterShapeRecords():
        a3 = sr.record["ADM0_A3"]
        mz = 3 if a3 in ("USA", "CAN", "MEX") else 5
        for ln in parts(sr.shape):
            lines.append(Feat(ln, "state", mz))
    for sr in reader(roads).iterShapeRecords():
        c, t = sr.record["class"], sr.record["type"]
        if c == "Interstate":
            kind, mz = "interstate", 5
        elif c == "Federal" and t in ("Freeway", "Primary", "Tollway"):
            kind, mz = "federal", 6
        else:
            continue
        for ln in parts(sr.shape):
            lines.append(Feat(ln, kind, mz))
    cities = []
    for rec in reader(os.path.join(ne, "ne_10m_populated_places.zip")).records():
        cities.append((int(rec["SCALERANK"]), rec["NAMEASCII"] or rec["NAME"], rec["LONGITUDE"], rec["LATITUDE"],
                       rec["ADM0_A3"] == "USA", int(rec["ADM0CAP"] or 0)))
    states = []
    for rec in reader(os.path.join(ne, "ne_10m_admin_1_states_provinces.zip")).records():
        if rec["adm0_a3"] == "USA":
            states.append((rec["name"], rec["longitude"], rec["latitude"]))
    return polys, lines, cities, states


class Grid:
    """Features by the zoom-4 tile they touch, so a tile only looks at what is near it."""

    def __init__(self, feats):
        self.cells = {}
        for f in feats:
            x0, y0, x1, y1 = (int(max(0, min(15, v * 16))) for v in f.bb)
            if (x1 - x0 + 1) * (y1 - y0 + 1) > 64:
                self.cells.setdefault("big", []).append(f)
                continue
            for x in range(x0, x1 + 1):
                for y in range(y0, y1 + 1):
                    self.cells.setdefault((x, y), []).append(f)

    def near(self, bb):
        out, seen = list(self.cells.get("big", [])), set()
        x0, y0, x1, y1 = (int(max(0, min(15, v * 16))) for v in bb)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                for f in self.cells.get((x, y), ()):
                    if id(f) not in seen:
                        seen.add(id(f))
                        out.append(f)
        return out


def city_minz(rank, us, cap):
    if cap and rank <= 2:
        return 2
    lim = {2: 0, 3: 1, 4: 2, 5: 3, 6: 5, 7: 6}
    for z in range(2, 8):
        if rank <= lim.get(z, 99) + (1 if us and z >= 4 else 0):
            return z
    return 99


def place_labels(z, cities, states, fonts):
    """One placement per zoom for the whole world, so a label cut by a tile edge is drawn
    the same way on both sides."""
    n = (1 << z) * T
    placed, boxes = [], []

    def free(b):
        for o in boxes:
            if not (b[2] < o[0] or b[0] > o[2] or b[3] < o[1] or b[1] > o[3]):
                return False
        return True

    if 4 <= z <= 6:
        f = fonts["state"]
        for name, lon, lat in states:
            text = name.upper() if z >= 5 else name
            w = f.getlength(text)
            x, y = mx(lon) * n, my(lat) * n
            b = (x - w / 2, y - 8 * SS, x + w / 2, y + 8 * SS)
            if free(b):
                boxes.append(b)
                placed.append(("state", text, x, y, f))
    for rank, name, lon, lat, us, cap in sorted(cities, key=lambda c: (c[0], -c[5])):
        if city_minz(rank, us, cap) > z:
            continue
        if not us and z >= 6:
            continue
        f = fonts["city_b"] if rank <= 2 else fonts["city"]
        x, y = mx(lon) * n, my(lat) * n
        w = f.getlength(name)
        h = 11 * SS
        b = (x - 3 * SS, y - h / 2 - 2 * SS, x + 6 * SS + w, y + h / 2 + 2 * SS)
        if free(b):
            boxes.append(b)
            placed.append(("city", name, x, y, f))
    return placed


def tiles_for(z):
    n = 1 << z
    if z <= WORLD_Z:
        return [(x, y) for x in range(n) for y in range(n)]
    out = set()
    for w, s, e, nn in US_BOXES:
        x0, x1 = int(mx(w) * n), int(mx(e) * n)
        y0, y1 = int(my(nn) * n), int(my(s) * n)
        out.update((x, y) for x in range(x0, x1 + 1) for y in range(y0, y1 + 1))
    return sorted(out)


def render_tile(z, x, y, pgrid, lgrid, labels):
    n = 1 << z
    bb = (x / n, y / n, (x + 1) / n, (y + 1) / n)
    pad = 2.0 / n / 256
    qb = (bb[0] - pad, bb[1] - pad, bb[2] + pad, bb[3] + pad)
    im = Image.new("RGB", (T, T), WATER)
    d = ImageDraw.Draw(im)
    S = n * T

    def px(pts):
        return [((u * S) - x * T, (v * S) - y * T) for u, v in pts]

    def hit(f):
        return f.minz <= z and not (f.bb[2] < qb[0] or f.bb[0] > qb[2] or f.bb[3] < qb[1] or f.bb[1] > qb[3])

    near = [f for f in pgrid.near(qb) if hit(f)]
    for f in near:
        if f.kind in ("land", "us") and not f.hole:
            d.polygon(px(f.pts), fill=LAND_US if f.kind == "us" else LAND)
    for f in near:
        if f.hole or f.kind == "lake":
            d.polygon(px(f.pts), fill=WATER)
    near = [f for f in lgrid.near(qb) if hit(f)]
    for kind, col, w in (("state", STATE, 1), ("country", COUNTRY, 1.5), ("federal", FEDERAL, 1.5 if z >= 7 else 1),
                         ("interstate", INTERSTATE, 2 if z >= 7 else 1.5 if z >= 6 else 1)):
        for f in near:
            if f.kind == kind and len(f.pts) >= 2:
                d.line(px(f.pts), fill=col, width=max(1, int(w * SS)), joint="curve")
    ox, oy = x * T, y * T
    for kind, text, lx, ly, font in labels:
        if lx < ox - 400 * SS or lx > ox + T + 400 * SS or ly < oy - 30 * SS or ly > oy + T + 30 * SS:
            continue
        cx, cy = lx - ox, ly - oy
        if kind == "state":
            d.text((cx, cy), text, font=font, fill=STATE_LABEL, anchor="mm", stroke_width=2 * SS // 2, stroke_fill=HALO)
        else:
            r = 2.5 * SS
            d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=CITY, outline=HALO)
            d.text((cx + 5 * SS, cy), text, font=font, fill=CITY, anchor="lm", stroke_width=2 * SS // 2,
                   stroke_fill=HALO)
    im = im.resize((256, 256), Image.LANCZOS)
    q = im.quantize(colors=64, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    b = io.BytesIO()
    q.save(b, "PNG", optimize=True)
    return b.getvalue()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ne", required=True, help="folder with the Natural Earth 10m zips")
    ap.add_argument("--roads", required=True, help="ne_10m_roads_north_america.zip")
    ap.add_argument("--out", required=True)
    ap.add_argument("--maxzoom", type=int, default=US_Z)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    t0 = time.time()
    polys, lines, cities, states = load(a.ne, a.roads)
    print("loaded %d areas, %d lines, %d cities in %.0fs" % (len(polys), len(lines), len(cities), time.time() - t0), flush=True)
    pgrid, lgrid = Grid(polys), Grid(lines)
    fonts = {"city": ImageFont.truetype(FONT, 10 * SS), "city_b": ImageFont.truetype(FONT_B, 11 * SS),
             "state": ImageFont.truetype(FONT, 10 * SS)}
    out_tiles, per_zoom = [], {}
    for z in range(0, a.maxzoom + 1):
        labels = place_labels(z, cities, states, fonts)
        tl = tiles_for(z)
        nb = 0
        for x, y in tl:
            png = render_tile(z, x, y, pgrid, lgrid, labels)
            out_tiles.append((z, x, y, png))
            nb += len(png)
        per_zoom[z] = {"tiles": len(tl), "bytes": nb}
        print("z%d: %d tiles, %.2f MB, %d labels, %.0fs" % (z, len(tl), nb / 1e6, len(labels), time.time() - t0), flush=True)
    path = os.path.join(a.out, "overview.pmtiles")
    meta = {"name": "World and USA overview", "apex_id": "overview", "level": "overview", "format": "png",
            "type": "baselayer", "attribution": ATTRIBUTION, "built": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())}
    st = pmtiles_writer.write(path, iter(out_tiles), meta, BOUNDS, 3)
    h = hashlib.sha256(open(path, "rb").read()).hexdigest()
    # The same metadata as a region pack (render_catalog.py), so map_server.py / publish-maps.sh list it:
    # catalog line "overview|overview|World and USA overview|-180,-85,180,85|0|7|...". Firmware 0.4.x pickers
    # list city/county/state/country only, so it never shows there; 0.4.5 queues it with the first region.
    info = {"id": "overview", "level": "overview", "name": "World and USA overview", "bbox": list(BOUNDS),
            "zmin": 0, "zmax": a.maxzoom, "tiles": st["tiles"], "unique": st["unique"], "bytes": st["bytes"],
            "sha256": h, "built": meta["built"], "zoom_tiles": {str(z): v["tiles"] for z, v in per_zoom.items()},
            "per_zoom": per_zoom, "file": "overview.pmtiles"}
    json.dump(info, open(os.path.join(a.out, "overview.json"), "w"), indent=1)
    print("overview: %d tiles (%d unique) %.2f MB in %.0fs" % (st["tiles"], st["unique"], st["bytes"] / 1e6, time.time() - t0))


if __name__ == "__main__":
    main()
