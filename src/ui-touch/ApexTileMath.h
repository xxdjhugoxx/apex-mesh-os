// SPDX-License-Identifier: MIT
// APEX Mesh OS: slippy-map tile math for offline map packs (host-testable, no Arduino).
//
// A map pack is a list of parts; each part is a lat/lon bounding box and a zoom range.
// Tiles are the standard OSM z/x/y scheme (256 px, Web Mercator), stored on the SD card
// as /MAPS/osm/{z}/{x}/{y}.png, the layout the map already reads. A tile shared by two
// parts (e.g. South Florida z8-11 inside all-Florida z5-11) is counted and fetched once:
// a part skips any tile an EARLIER part of the same pack already covers.
#pragma once
#include <math.h>
#include <stdint.h>

namespace apex {

struct TileRange { uint8_t z; uint32_t x0, x1, y0, y1; };   // inclusive
struct PackPart  { double west, south, east, north; uint8_t zmin, zmax; };

inline uint32_t lonToTileX(double lon, uint8_t z) {
  const double n = (double)(1u << z);
  double x = floor((lon + 180.0) / 360.0 * n);
  if (x < 0) x = 0;
  if (x > n - 1) x = n - 1;
  return (uint32_t)x;
}

inline uint32_t latToTileY(double lat, uint8_t z) {
  if (lat > 85.05112878) lat = 85.05112878;
  if (lat < -85.05112878) lat = -85.05112878;
  const double n = (double)(1u << z);
  const double r = lat * M_PI / 180.0;
  double y = floor((1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * n);
  if (y < 0) y = 0;
  if (y > n - 1) y = n - 1;
  return (uint32_t)y;
}

inline TileRange tileRange(const PackPart& p, uint8_t z) {
  TileRange r;
  r.z = z;
  r.x0 = lonToTileX(p.west, z);
  r.x1 = lonToTileX(p.east, z);
  r.y0 = latToTileY(p.north, z);   // north = smaller y
  r.y1 = latToTileY(p.south, z);
  return r;
}

inline uint64_t rangeCount(const TileRange& r) {
  return (uint64_t)(r.x1 - r.x0 + 1) * (uint64_t)(r.y1 - r.y0 + 1);
}

inline bool rangeHas(const TileRange& r, uint8_t z, uint32_t x, uint32_t y) {
  return r.z == z && x >= r.x0 && x <= r.x1 && y >= r.y0 && y <= r.y1;
}

// Is tile (z,x,y) covered by any part before `part` in the pack?
inline bool coveredEarlier(const PackPart* parts, int part, uint8_t z, uint32_t x, uint32_t y) {
  for (int i = 0; i < part; ++i) {
    if (z < parts[i].zmin || z > parts[i].zmax) continue;
    if (rangeHas(tileRange(parts[i], z), z, x, y)) return true;
  }
  return false;
}

// Unique tiles of one zoom across all parts (overlaps counted once).
inline uint64_t packCountZoom(const PackPart* parts, int n, uint8_t z) {
  uint64_t total = 0;
  for (int i = 0; i < n; ++i) {
    if (z < parts[i].zmin || z > parts[i].zmax) continue;
    const TileRange r = tileRange(parts[i], z);
    total += rangeCount(r);
    // subtract the overlap with each earlier part's range at this zoom (ranges are boxes;
    // overlaps between more than two parts are rare in a pack and handled by the walk)
    for (int j = 0; j < i; ++j) {
      if (z < parts[j].zmin || z > parts[j].zmax) continue;
      const TileRange q = tileRange(parts[j], z);
      const uint32_t ox0 = r.x0 > q.x0 ? r.x0 : q.x0, ox1 = r.x1 < q.x1 ? r.x1 : q.x1;
      const uint32_t oy0 = r.y0 > q.y0 ? r.y0 : q.y0, oy1 = r.y1 < q.y1 ? r.y1 : q.y1;
      if (ox0 <= ox1 && oy0 <= oy1) total -= (uint64_t)(ox1 - ox0 + 1) * (oy1 - oy0 + 1);
    }
  }
  return total;
}

inline uint64_t packCount(const PackPart* parts, int n) {
  uint64_t t = 0;
  for (uint8_t z = 0; z <= 20; ++z) t += packCountZoom(parts, n, z);
  return t;
}

// Bytes on the card: the server's measured average tile size per zoom when known (the
// manifest carries it), else a default, plus FAT cluster slack (a 32 KB-cluster card
// stores a 9 KB PNG in a whole cluster, so the slack dominates on big cards).
inline uint32_t defaultTileBytes(uint8_t z) {
  // rough averages for rendered OSM PNG tiles (palette PNG): sparse low zooms are
  // larger per tile (whole region detail), z14+ is dominated by small/empty tiles
  static const uint16_t kb[21] = {20, 20, 20, 20, 20, 18, 18, 16, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 6, 6, 6};
  return (uint32_t)kb[z > 20 ? 20 : z] * 1024u;
}

inline uint64_t onCardBytes(uint64_t tiles, uint32_t avg_tile_bytes, uint32_t cluster_bytes) {
  if (cluster_bytes == 0) return tiles * avg_tile_bytes;
  const uint64_t per = ((uint64_t)avg_tile_bytes + cluster_bytes - 1) / cluster_bytes * cluster_bytes;
  return tiles * per;
}

// A resumable walk over a pack: a cursor (part, z, x, y) that advances one tile at a time
// in a fixed order, skipping tiles an earlier part already covered. Store the cursor and
// the walk picks up where it stopped after a reboot.
struct PackCursor { int16_t part = 0; uint8_t z = 0; uint32_t x = 0, y = 0; bool started = false, done = false; };

// Advance to the next tile to fetch. Returns false when the pack is finished.
inline bool packNext(const PackPart* parts, int n, PackCursor& c, uint8_t& oz, uint32_t& ox, uint32_t& oy) {
  if (c.done) return false;
  for (;;) {
    if (!c.started) {
      if (c.part >= n) { c.done = true; return false; }
      c.z = parts[c.part].zmin;
      const TileRange r = tileRange(parts[c.part], c.z);
      c.x = r.x0; c.y = r.y0; c.started = true;
    } else {
      const TileRange r = tileRange(parts[c.part], c.z);
      if (++c.y > r.y1) {
        c.y = r.y0;
        if (++c.x > r.x1) {
          if (++c.z > parts[c.part].zmax) { ++c.part; c.started = false; continue; }
          const TileRange r2 = tileRange(parts[c.part], c.z);
          c.x = r2.x0; c.y = r2.y0;
        }
      }
    }
    if (coveredEarlier(parts, c.part, c.z, c.x, c.y)) continue;
    oz = c.z; ox = c.x; oy = c.y;
    return true;
  }
}

}  // namespace apex
