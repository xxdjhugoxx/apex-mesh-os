// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: where the map opens, with or without GPS (host-testable, no Arduino).
//
// The offline map must work with no GPS ever (jammed, broken, indoors). The view it opens on:
//   1. a live GPS fix
//   2. the spot marked by hand ("Mark me here", long-press > I'm here, Settings > Profile)
//   3. the last GPS fix
//   4. the installed region used last (else the most detailed one), all of it on screen
//   5. the United States
// and never 0,0 (the ocean off Africa, which is what a missing position used to show).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace apexmap {

struct Pt {
  bool ok;
  double lat, lon;
};
struct Box {         // an installed region (from its PMTiles header)
  double w, s, e, n;
  uint8_t zmin, zmax;
  bool last;         // the region used or installed last
};
enum Src : uint8_t { kFix = 0, kMark, kLast, kRegion, kUsa };
struct View {
  double lat, lon;
  uint8_t zoom;      // 0 = keep the map's own zoom (a position: the caller picks the detail)
  Src src;
  int region;        // index into the boxes for kRegion, else -1
};

static constexpr double kUsaLat = 39.5, kUsaLon = -98.35;
static constexpr uint8_t kUsaZoom = 3;

// A usable position: finite, on the globe, and not the 0,0 "no position" value.
inline bool valid(double lat, double lon) {
  if (!(lat == lat) || !(lon == lon)) return false;   // NaN
  if (lat < -85.06 || lat > 85.06 || lon < -180.0 || lon > 180.0) return false;
  return !(fabs(lat) < 1e-7 && fabs(lon) < 1e-7);
}
inline bool valid(const Pt& p) { return p.ok && valid(p.lat, p.lon); }

inline double mercY(double lat) {
  const double s = sin(lat * M_PI / 180.0);
  return 0.5 - log((1 + s) / (1 - s)) / (4 * M_PI);
}
inline double latOfMercY(double y) { return atan(sinh(M_PI * (1 - 2 * y))) * 180.0 / M_PI; }

// The deepest zoom at which the whole box fits on a w x h screen (0 if even zoom 0 is too small).
inline uint8_t fitZoom(const Box& b, int scr_w, int scr_h) {
  const double fx = (b.e - b.w) / 360.0;
  const double fy = fabs(mercY(b.s) - mercY(b.n));
  for (int z = 19; z > 0; --z) {
    const double px = 256.0 * (double)(1u << z);
    if (fx * px <= scr_w && fy * px <= scr_h) return (uint8_t)z;
  }
  return 0;
}
// Where a box is centred on a Mercator map (the middle of its projected height).
inline void centre(const Box& b, double* lat, double* lon) {
  *lon = (b.w + b.e) / 2.0;
  *lat = latOfMercY((mercY(b.s) + mercY(b.n)) / 2.0);
}
// The zoom to show a region at: all of it on screen, but never shallower than its own first
// level (below that only the overview has tiles), never deeper than its last.
inline uint8_t regionZoom(const Box& b, int scr_w, int scr_h) {
  uint8_t z = fitZoom(b, scr_w, scr_h);
  if (z < b.zmin) z = b.zmin;
  if (z > b.zmax) z = b.zmax;
  return z;
}
// Which region to open on: the one used last, else the most detailed (smallest box).
inline int pickRegion(const Box* r, int n) {
  int best = -1;
  for (int i = 0; i < n; ++i) {
    if (!(r[i].w < r[i].e && r[i].s < r[i].n)) continue;
    if (r[i].last) return i;
    const double a = (r[i].e - r[i].w) * (r[i].n - r[i].s);
    if (best < 0 || a < (r[best].e - r[best].w) * (r[best].n - r[best].s)) best = i;
  }
  return best;
}

inline View choose(const Pt& fix, const Pt& mark, const Pt& last, const Box* regions, int n, int scr_w, int scr_h) {
  if (valid(fix)) return {fix.lat, fix.lon, 0, kFix, -1};
  if (valid(mark)) return {mark.lat, mark.lon, 0, kMark, -1};
  if (valid(last)) return {last.lat, last.lon, 0, kLast, -1};
  const int i = pickRegion(regions, n);
  if (i >= 0) {
    View v{0, 0, regionZoom(regions[i], scr_w, scr_h), kRegion, i};
    centre(regions[i], &v.lat, &v.lon);
    if (valid(v.lat, v.lon)) return v;
  }
  return {kUsaLat, kUsaLon, kUsaZoom, kUsa, -1};
}

inline const char* srcName(Src s) {
  switch (s) {
    case kFix: return "GPS";
    case kMark: return "your mark";
    case kLast: return "last GPS fix";
    case kRegion: return "your map";
    default: return "USA";
  }
}

// ---- the spot marked by hand: one store, the NVS "apex" man / man_lat / man_lon -----------
struct Mark {
  bool set = false;
  int32_t lat_e6 = 0, lon_e6 = 0;
  bool put(double lat, double lon) {   // false (and unchanged) for an unusable position
    if (!valid(lat, lon)) return false;
    lat_e6 = (int32_t)lround(lat * 1e6);
    lon_e6 = (int32_t)lround(lon * 1e6);
    set = true;
    return true;
  }
  void clear() { set = false; lat_e6 = lon_e6 = 0; }
  Pt pt() const { return {set, lat_e6 / 1e6, lon_e6 / 1e6}; }
};

// ---- pins: named spots to come back to (rally points), NVS "apex" "pins" ------------------
static constexpr int kPinMax = 8;
struct Pin {
  int32_t lat_e6, lon_e6;
  char name[16];
};
struct Pins {
  Pin p[kPinMax];
  uint8_t n = 0;
  uint16_t next = 1;   // "Pin 3": numbers are never reused while pins remain
  // Adds "Pin <k>"; when full the oldest goes. Returns the index, -1 for an unusable spot.
  int add(double lat, double lon) {
    if (!valid(lat, lon)) return -1;
    if (n == kPinMax) { memmove(&p[0], &p[1], sizeof(Pin) * (kPinMax - 1)); --n; }
    Pin& q = p[n];
    q.lat_e6 = (int32_t)lround(lat * 1e6);
    q.lon_e6 = (int32_t)lround(lon * 1e6);
    snprintf(q.name, sizeof q.name, "Pin %u", (unsigned)next);
    ++next;
    return n++;
  }
  void clear() { n = 0; next = 1; }
};

}  // namespace apexmap
