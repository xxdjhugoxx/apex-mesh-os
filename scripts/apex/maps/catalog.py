#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""APEX map catalog: City / County / State / Country regions and the exact tiles each one holds.

  catalog.py build  --counties fl_counties.json --places gaz_place_12.txt --out catalog.json
  catalog.py count  --catalog catalog.json [--cluster 32768] [--avg-from packs/]   (size table)

Inputs are public US Census data (TIGERweb county outlines, Gazetteer place centres).
Levels and zooms (why):
  country  z3-10  whole contiguous USA: highways, cities, coastline. Overview only.
  state    z5-13  the state with towns and main roads; z11-13 only over land (+1 tile).
           Add a county or city for street detail.
  county   z8-16  street level (z16 ~ 2.4 m/px here) over the county outline (+1 tile), not its bbox.
  city     z8-17  15 miles around the centre, house-level z17 (~1.2 m/px).
Tiles are computed exactly (outline coverage at the top zoom, parents for the zooms above), so the
size estimate the device shows is the real tile count.
"""
import argparse, json, math, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)


def lon2x(lon, z):
    return int(math.floor((lon + 180.0) / 360.0 * (1 << z)))


def lat2y(lat, z):
    lat = max(-85.05112878, min(85.05112878, lat))
    r = math.radians(lat)
    return int(math.floor((1.0 - math.asinh(math.tan(r)) / math.pi) / 2.0 * (1 << z)))


def tile_center(x, y, z):
    n = 1 << z
    lon = (x + 0.5) / n * 360.0 - 180.0
    lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * (y + 0.5) / n))))
    return lon, lat


def point_in_rings(lon, lat, rings):
    inside = False
    for ring in rings:
        n = len(ring)
        j = n - 1
        for i in range(n):
            xi, yi = ring[i]
            xj, yj = ring[j]
            if (yi > lat) != (yj > lat) and lon < (xj - xi) * (lat - yi) / (yj - yi) + xi:
                inside = not inside
            j = i
    return inside


def cover_rings(rings, z, buffer=1):
    """Tiles at zoom z touching the polygon (even-odd rings), plus `buffer` tiles around."""
    tiles = set()
    step = 360.0 / (1 << z) / 3.0          # densify edges to a third of a tile
    for ring in rings:
        for (x0, y0), (x1, y1) in zip(ring, ring[1:] + ring[:1]):
            d = max(abs(x1 - x0), abs(y1 - y0))
            k = max(1, int(d / step) + 1)
            for i in range(k + 1):
                t = i / k
                tiles.add((lon2x(x0 + (x1 - x0) * t, z), lat2y(y0 + (y1 - y0) * t, z)))
    # Interior: tiles whose centre is inside (even-odd), one scanline per tile row at the centre latitude.
    # Same test as point_in_rings() on every tile centre, but fast enough for a whole state at z14.
    ys = [p[1] for r in rings for p in r]
    n = 1 << z
    edges = [(ring[i], ring[i - 1]) for ring in rings for i in range(len(ring))]
    for y in range(lat2y(max(ys), z), lat2y(min(ys), z) + 1):
        lat = tile_center(0, y, z)[1]
        xs = []
        for (xi, yi), (xj, yj) in edges:
            if (yi > lat) != (yj > lat):
                xs.append((xj - xi) * (lat - yi) / (yj - yi) + xi)
        xs.sort()
        for k in range(0, len(xs) - 1, 2):
            # centre lon of tile x = (x + 0.5) / n * 360 - 180; point_in_rings() counts edges with lon < crossing,
            # so a centre is inside when xs[k] <= lon < xs[k+1]
            a = (xs[k] + 180.0) / 360.0 * n - 0.5
            b = (xs[k + 1] + 180.0) / 360.0 * n - 0.5
            for x in range(max(0, math.ceil(a)), min(n - 1, math.ceil(b) - 1) + 1):
                tiles.add((x, y))
    if buffer:
        n = 1 << z
        grown = set(tiles)
        for x, y in tiles:
            for dx in range(-buffer, buffer + 1):
                for dy in range(-buffer, buffer + 1):
                    if 0 <= x + dx < n and 0 <= y + dy < n:
                        grown.add((x + dx, y + dy))
        tiles = grown
    return tiles


def bbox_tiles(bbox, z):
    w, s, e, n = bbox
    return {(x, y) for x in range(lon2x(w, z), lon2x(e, z) + 1) for y in range(lat2y(n, z), lat2y(s, z) + 1)}


def region_tiles(reg):
    """{z: set((x, y))} for a catalog region."""
    out = {}
    zmin, zmax = reg["zmin"], reg["zmax"]
    shape = reg.get("rings")
    full_to = reg.get("bbox_until", zmin - 1)      # zooms <= this use the whole bbox
    top = cover_rings(shape, zmax) if shape else bbox_tiles(reg["bbox"], zmax)
    out[zmax] = top
    for z in range(zmax - 1, zmin - 1, -1):
        out[z] = {(x >> 1, y >> 1) for (x, y) in out[z + 1]}
    for z in range(zmin, full_to + 1):
        out[z] = bbox_tiles(reg["bbox"], z)
    return out


def rings_of(feature):
    return [[(p[0], p[1]) for p in ring] for ring in feature["geometry"]["rings"]]


CITIES = [  # name as in the Gazetteer (the place's internal point is the centre)
    "Jacksonville city", "Miami city", "Tampa city", "Orlando city", "St. Petersburg city",
    "Tallahassee city", "Fort Lauderdale city", "Boca Raton city", "West Palm Beach city",
    "Port St. Lucie city", "Cape Coral city", "Fort Myers city", "Naples city", "Sarasota city",
    "Lakeland city", "Gainesville city", "Ocala city", "Daytona Beach city", "Palm Bay city",
    "Pensacola city", "Panama City city", "Key West city", "Homestead city",
]
CITY_RADIUS_KM = 24.14   # 15 miles
USA_BBOX = [-124.85, 24.40, -66.88, 49.40]   # contiguous USA
FL_BBOX = [-87.64, 24.39, -79.97, 31.00]


def build(args):
    feats = json.load(open(args.counties))["features"]
    regions = []
    all_rings = []
    for f in sorted(feats, key=lambda f: f["attributes"]["NAME"]):
        rings = rings_of(f)
        all_rings += rings
        xs = [p[0] for r in rings for p in r]; ys = [p[1] for r in rings for p in r]
        name = f["attributes"]["NAME"]
        rid = "fl-" + name.lower().replace(" county", "").replace(".", "").replace(" ", "-") + "-county"
        regions.append({"id": rid, "level": "county", "name": name + ", FL", "zmin": 8, "zmax": 16,
                        "bbox": [round(min(xs), 3), round(min(ys), 3), round(max(xs), 3), round(max(ys), 3)],
                        "rings": [[[round(a, 4), round(b, 4)] for a, b in r] for r in rings]})
    places = {}
    for line in open(args.places, encoding="utf-8", errors="replace").read().splitlines()[1:]:
        c = line.split("\t")
        if len(c) >= 12:
            places[c[3].strip()] = (float(c[10]), float(c[11]))
    for nm in CITIES:
        if nm not in places:
            print("city not found:", nm); continue
        lat, lon = places[nm]
        dlat = CITY_RADIUS_KM / 111.32
        dlon = dlat / math.cos(math.radians(lat))
        short = nm.rsplit(" ", 1)[0]
        regions.append({"id": "fl-" + short.lower().replace(".", "").replace(" ", "-") + "-city", "level": "city",
                        "name": short + ", FL (15 mi)", "zmin": 8, "zmax": 17,
                        "bbox": [round(lon - dlon, 3), round(lat - dlat, 3), round(lon + dlon, 3), round(lat + dlat, 3)]})
    regions.append({"id": "florida-state", "level": "state", "name": "Florida (state)", "zmin": 5, "zmax": 13,
                    "bbox": FL_BBOX, "bbox_until": 10, "rings": "@counties"})
    regions.append({"id": "usa-country", "level": "country", "name": "USA (country overview)", "zmin": 3, "zmax": 10,
                    "bbox": USA_BBOX})
    cat = {"format": "apex-map-catalog/1", "levels": {
        "city": "15 miles around a city centre, z8-17 (house level)",
        "county": "a whole county, z8-16 (street level)",
        "state": "a whole state, z5-13 (towns and main roads). Add a county or city for street detail.",
        "country": "the contiguous USA, z3-10 (overview)"},
        "regions": regions}
    json.dump(cat, open(args.out, "w"), separators=(",", ":"))
    print("wrote", args.out, len(regions), "regions")


def load_catalog(path):
    cat = json.load(open(path))
    county_rings = [r for reg in cat["regions"] if reg["level"] == "county" for r in reg["rings"]]
    for reg in cat["regions"]:
        if reg.get("rings") == "@counties":
            reg["rings"] = county_rings
    return cat


def count(args):
    cat = load_catalog(args.catalog)
    avg = {z: b for z, b in DEFAULT_AVG.items()}
    rows = []
    for reg in cat["regions"]:
        if args.only and reg["level"] not in args.only.split(","):
            continue
        t = region_tiles(reg)
        n = sum(len(v) for v in t.values())
        b = sum(len(v) * avg.get(z, 4000) for z, v in t.items())
        card = sum(len(v) * math.ceil(avg.get(z, 4000) / args.cluster) * args.cluster for z, v in t.items())
        rows.append((reg["level"], reg["id"], n, b))
        print("%-8s %-34s %9d tiles  %8.1f MB pack  %8.1f MB as z/x/y files" % (reg["level"], reg["id"], n, b / 1e6, card / 1e6))
    tot = {}
    for lv, _, n, b in rows:
        a = tot.setdefault(lv, [0, 0, 0]); a[0] += 1; a[1] += n; a[2] += b
    for lv, (k, n, b) in tot.items():
        print("TOTAL %-8s %3d regions %10d tiles %9.1f MB" % (lv, k, n, b / 1e6))


# Average PNG8 tile bytes per zoom, measured on the South Florida pack (basic-preview style).
DEFAULT_AVG = {3: 9000, 4: 9000, 5: 8646, 6: 7857, 7: 5589, 8: 6409, 9: 8206, 10: 9286, 11: 6970,
               12: 7241, 13: 5952, 14: 6418, 15: 5718, 16: 3635, 17: 2500}

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    b = sp.add_parser("build"); b.add_argument("--counties", required=True); b.add_argument("--places", required=True); b.add_argument("--out", required=True)
    c = sp.add_parser("count"); c.add_argument("--catalog", required=True); c.add_argument("--cluster", type=int, default=32768); c.add_argument("--only", default="")
    a = ap.parse_args()
    build(a) if a.cmd == "build" else count(a)
