#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""State packs for all 50 states + DC (z5-14), as an APEX map catalog.

  states.py build --states us_states.json --base catalog.json --out catalog-states.json
  states.py count --catalog catalog-states.json [--only id,...]

us_states.json: US Census TIGERweb State_County layer 0 (public), ArcGIS JSON in EPSG:4326, e.g.
  .../TIGERweb/State_County/MapServer/0/query?where=1%3D1&outFields=NAME,STUSAB&returnGeometry=true
  &outSR=4326&maxAllowableOffset=0.005&f=json
Florida keeps its county outlines from the base catalog (so its tiles match the county packs' cache) and
its "florida" vector source; every other state renders from the "usa" source (Geofabrik us-latest).
Territories are left out. Alaska: the islands west of 180 deg (Near Islands of the Aleutians) are left out,
so the pack's bbox does not wrap around the world.
"""
import argparse, json, math, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import catalog as catmod          # noqa: E402

STATES = {  # the 50 states + DC, as the installer lists them
    "Alabama", "Alaska", "Arizona", "Arkansas", "California", "Colorado", "Connecticut", "Delaware",
    "District of Columbia", "Florida", "Georgia", "Hawaii", "Idaho", "Illinois", "Indiana", "Iowa", "Kansas",
    "Kentucky", "Louisiana", "Maine", "Maryland", "Massachusetts", "Michigan", "Minnesota", "Mississippi",
    "Missouri", "Montana", "Nebraska", "Nevada", "New Hampshire", "New Jersey", "New Mexico", "New York",
    "North Carolina", "North Dakota", "Ohio", "Oklahoma", "Oregon", "Pennsylvania", "Rhode Island",
    "South Carolina", "South Dakota", "Tennessee", "Texas", "Utah", "Vermont", "Virginia", "Washington",
    "West Virginia", "Wisconsin", "Wyoming"}
ZMIN, ZMAX, BBOX_UNTIL = 5, 14, 10


def state_id(name):
    return name.lower().replace(" ", "-") + "-state"


def build(a):
    feats = json.load(open(a.states))["features"]
    base = catmod.load_catalog(a.base)
    fl_rings = [r for reg in base["regions"] if reg["level"] == "county" and reg["id"].startswith("fl-")
                for r in reg["rings"]]
    regions = []
    seen = set()
    for f in sorted(feats, key=lambda f: f["attributes"]["NAME"]):
        name = f["attributes"]["NAME"]
        if name not in STATES:
            continue
        seen.add(name)
        rings = catmod.rings_of(f)
        if name == "Alaska":
            rings = [r for r in rings if max(p[0] for p in r) < 0]
        src = "usa"
        if name == "Florida":
            rings, src = fl_rings, "florida"
        xs = [p[0] for r in rings for p in r]; ys = [p[1] for r in rings for p in r]
        reg = {"id": state_id(name), "level": "state", "name": name + " (state)", "zmin": ZMIN, "zmax": ZMAX,
               "bbox": [round(min(xs), 3), round(min(ys), 3), round(max(xs), 3), round(max(ys), 3)],
               "bbox_until": BBOX_UNTIL, "source": src,
               "rings": [[[round(x, 4), round(y, 4)] for x, y in r] for r in rings]}
        regions.append(reg)
    missing = STATES - seen
    if missing:
        sys.exit("missing in %s: %s" % (a.states, ", ".join(sorted(missing))))
    cat = {"format": "apex-map-catalog/1",
           "levels": {"state": "a whole state, z5-14 (streets and towns)"}, "regions": regions}
    json.dump(cat, open(a.out, "w"), separators=(",", ":"))
    print("wrote", a.out, len(regions), "state regions")


def count(a):
    cat = catmod.load_catalog(a.catalog)
    want = set(filter(None, a.only.split(",")))
    tot = 0
    for reg in cat["regions"]:
        if want and reg["id"] not in want:
            continue
        t = catmod.region_tiles(reg)
        n = sum(len(v) for v in t.values()); tot += n
        print("%-32s %9d tiles (z14 %8d)" % (reg["id"], n, len(t[reg["zmax"]])), flush=True)
    print("TOTAL %d tiles" % tot)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    b = sp.add_parser("build"); b.add_argument("--states", required=True); b.add_argument("--base", required=True)
    b.add_argument("--out", required=True)
    c = sp.add_parser("count"); c.add_argument("--catalog", required=True); c.add_argument("--only", default="")
    a = ap.parse_args()
    build(a) if a.cmd == "build" else count(a)
