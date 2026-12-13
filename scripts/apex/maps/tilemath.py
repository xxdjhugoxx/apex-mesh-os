# SPDX-License-Identifier: MIT
"""Slippy-map tile math, the same walk as src/ui-touch/ApexTileMath.h (the device's
auto-sync), so the server, the renderer and the T-Deck agree on every tile of a pack."""
import math


def lon2x(lon, z):
    n = 1 << z
    x = math.floor((lon + 180.0) / 360.0 * n)
    return int(min(max(x, 0), n - 1))


def lat2y(lat, z):
    lat = max(min(lat, 85.05112878), -85.05112878)
    n = 1 << z
    r = math.radians(lat)
    y = math.floor((1.0 - math.log(math.tan(r) + 1.0 / math.cos(r)) / math.pi) / 2.0 * n)
    return int(min(max(y, 0), n - 1))


def trange(part, z):
    w, s, e, n = part["bbox"]
    return lon2x(w, z), lon2x(e, z), lat2y(n, z), lat2y(s, z)


def covered_earlier(parts, i, z, x, y):
    for p in parts[:i]:
        if p["zmin"] <= z <= p["zmax"]:
            x0, x1, y0, y1 = trange(p, z)
            if x0 <= x <= x1 and y0 <= y <= y1:
                return True
    return False


def walk(parts):
    """Every tile of the pack once, in the device's order: part, zoom, x, y."""
    for i, p in enumerate(parts):
        for z in range(p["zmin"], p["zmax"] + 1):
            x0, x1, y0, y1 = trange(p, z)
            for x in range(x0, x1 + 1):
                for y in range(y0, y1 + 1):
                    if not covered_earlier(parts, i, z, x, y):
                        yield z, x, y


def counts(parts):
    c = {}
    for z, _, _ in walk(parts):
        c[z] = c.get(z, 0) + 1
    return c
