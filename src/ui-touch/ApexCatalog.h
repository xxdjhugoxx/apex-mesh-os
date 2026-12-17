// SPDX-License-Identifier: MIT
// APEX Mesh OS: the offline map catalog (host-testable, no Arduino).
//
// The map server lists every region it can send at /catalog.txt, one line each:
//   id|level|name|west,south,east,north|zmin|zmax|tiles|bytes|built
// e.g.
//   fl-broward-county|county|Broward County, FL|-80.88,25.957,-80.031,26.335|8|16|16256|68570112|2026-12-14
// A region is ONE PMTiles file (<id>.pmtiles, `bytes` long). On the card it lives at
// /MAPS/<id>/<id>.pmtiles, the layout the map's PMTiles scan reads, with /MAPS/<id>/region.txt
// (the same line) beside it so the Offline maps page can list what is installed.
// Plain text, not JSON: 100 regions parse line by line with no document in RAM.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace apex {

enum Level : uint8_t { kLevelCity = 0, kLevelCounty, kLevelState, kLevelCountry, kLevelOther };

struct Region {
  char id[40];
  char name[44];
  char built[12];
  Level level;
  float w, s, e, n;
  uint8_t zmin, zmax;
  uint32_t tiles;
  uint64_t bytes;
};

inline Level levelOf(const char* s) {
  if (!strcmp(s, "city")) return kLevelCity;
  if (!strcmp(s, "county")) return kLevelCounty;
  if (!strcmp(s, "state")) return kLevelState;
  if (!strcmp(s, "country")) return kLevelCountry;
  return kLevelOther;
}
inline const char* levelName(Level l) {
  switch (l) { case kLevelCity: return "City"; case kLevelCounty: return "County"; case kLevelState: return "State"; case kLevelCountry: return "Country"; default: return "Other"; }
}
// What each level holds and why (shown in the picker).
inline const char* levelHelp(Level l) {
  switch (l) {
    case kLevelCity:    return "15 miles around a city, zoom 8-17: every house and footpath.";
    case kLevelCounty:  return "A whole county, zoom 8-16: every street.";
    case kLevelState:   return "A whole state, zoom 5-13: towns and main roads. Add your county or city for street detail.";
    case kLevelCountry: return "The whole country, zoom 3-10: an overview with highways and cities.";
    default:            return "";
  }
}

// An id is a file and folder name on a FAT card: letters, digits, '-' and '_' only.
inline bool idOk(const char* id) {
  if (!id[0]) return false;
  for (const char* p = id; *p; ++p)
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '-' || *p == '_')) return false;
  return true;
}

// Parse one catalog line (no trailing newline needed). False on anything malformed.
inline bool parseRegion(const char* line, Region& r) {
  memset(&r, 0, sizeof r);
  char buf[256];
  size_t n = strcspn(line, "\r\n");
  if (n == 0 || n >= sizeof buf) return false;
  memcpy(buf, line, n); buf[n] = 0;
  char* f[9];
  int k = 0;
  char* p = buf;
  f[k++] = p;
  while (*p && k < 9) { if (*p == '|') { *p = 0; f[k++] = p + 1; } ++p; }
  if (k != 9 || strchr(f[8], '|')) return false;
  if (strlen(f[0]) >= sizeof r.id || !idOk(f[0])) return false;
  snprintf(r.id, sizeof r.id, "%s", f[0]);
  r.level = levelOf(f[1]);
  snprintf(r.name, sizeof r.name, "%s", f[2]);
  if (sscanf(f[3], "%f,%f,%f,%f", &r.w, &r.s, &r.e, &r.n) != 4) return false;
  if (!(r.w < r.e && r.s < r.n && r.w >= -180 && r.e <= 180 && r.s >= -86 && r.n <= 86)) return false;
  const long zmin = strtol(f[4], nullptr, 10), zmax = strtol(f[5], nullptr, 10);
  if (zmin < 0 || zmax > 20 || zmin > zmax) return false;
  r.zmin = (uint8_t)zmin; r.zmax = (uint8_t)zmax;
  r.tiles = (uint32_t)strtoul(f[6], nullptr, 10);
  r.bytes = strtoull(f[7], nullptr, 10);
  if (!r.bytes) return false;
  snprintf(r.built, sizeof r.built, "%.10s", f[8]);
  return true;
}

// 0.4.8: the catalog read as it arrives, in any block size, with no whole-file buffer.
// 0.4.7 kept at most 128 regions; the live catalog grew to 142 (all states, Florida counties and
// cities) plus a "#sha256|id|hash" line each. Lines starting with '#' are skipped, CR is ignored,
// a line longer than the buffer is dropped (counted in `bad`), and regions past `cap` are counted
// (`dropped`) so the screen can say so instead of silently losing them.
struct CatalogReader {
  Region* out = nullptr;
  int cap = 0, n = 0, dropped = 0, bad = 0;
  uint32_t bytes = 0;
  char line[256];
  size_t ll = 0;
  bool too_long = false;
  void begin(Region* o, int c) { out = o; cap = c; n = dropped = bad = 0; bytes = 0; ll = 0; too_long = false; }
  void endLine() {
    if (too_long) { ++bad; }
    else if (ll && line[0] != '#') {
      line[ll] = 0;
      if (n < cap) { if (parseRegion(line, out[n])) ++n; else ++bad; }
      else { Region tmp; if (parseRegion(line, tmp)) ++dropped; else ++bad; }
    }
    ll = 0; too_long = false;
  }
  void feed(const char* p, size_t len) {
    bytes += (uint32_t)len;
    for (size_t i = 0; i < len; ++i) {
      const char c = p[i];
      if (c == '\n') { endLine(); continue; }
      if (c == '\r') continue;
      if (ll + 1 < sizeof line) line[ll++] = c; else too_long = true;
    }
  }
  void finish() { if (ll || too_long) endLine(); }
};

inline void formatRegion(const Region& r, char* out, size_t cap) {
  static const char* lv[] = {"city", "county", "state", "country", "other"};
  snprintf(out, cap, "%s|%s|%s|%.3f,%.3f,%.3f,%.3f|%u|%u|%lu|%llu|%s", r.id, lv[r.level > 4 ? 4 : r.level], r.name,
           r.w, r.s, r.e, r.n, r.zmin, r.zmax, (unsigned long)r.tiles, (unsigned long long)r.bytes, r.built);
}

inline bool contains(const Region& r, double lat, double lon) {
  return lat >= r.s && lat <= r.n && lon >= r.w && lon <= r.e;
}

// Space one file of `bytes` takes on a card with `cluster`-byte clusters (whole clusters),
// plus the folder and region.txt (one cluster each).
inline uint64_t regionOnCard(uint64_t bytes, uint32_t cluster) {
  if (!cluster) return bytes;
  return (bytes + cluster - 1) / cluster * cluster + 2ull * cluster;
}

// Will it fit? Keeps 64 MB (or 2%) free for chats and the card's own needs.
inline bool fits(uint64_t need, uint64_t free_bytes, uint64_t total_bytes) {
  uint64_t reserve = total_bytes / 50;
  if (reserve < 64ull * 1024 * 1024) reserve = 64ull * 1024 * 1024;
  return free_bytes > reserve && need <= free_bytes - reserve;
}

// The same region as z/x/y files: every tile in its own cluster (for the pack-format note).
inline uint64_t tilesOnCard(uint64_t tiles, uint64_t bytes, uint32_t cluster) {
  if (!tiles) return 0;
  const uint64_t avg = bytes / tiles;
  if (!cluster) return bytes;
  return tiles * ((avg + cluster - 1) / cluster * cluster);
}

// Download time left from bytes done and elapsed seconds; 0 when not known yet.
inline uint32_t secondsLeft(uint64_t done, uint64_t total, uint32_t elapsed_s) {
  if (!done || !elapsed_s || done >= total) return 0;
  return (uint32_t)((double)(total - done) * elapsed_s / (double)done);
}

// Pick the "around me" regions for a position: everything that contains it, most
// detailed level first (city, county, state, country). Returns the count written to idx.
inline int aroundMe(const Region* regs, int n, double lat, double lon, int* idx, int cap) {
  int k = 0;
  for (int lv = kLevelCity; lv <= kLevelCountry && k < cap; ++lv)
    for (int i = 0; i < n && k < cap; ++i)
      if (regs[i].level == lv && contains(regs[i], lat, lon)) idx[k++] = i;
  return k;
}

// The deepest zoom any installed region has at a point; 0 if none covers it.
inline uint8_t maxZoomAt(const Region* regs, int n, double lat, double lon) {
  uint8_t z = 0;
  for (int i = 0; i < n; ++i)
    if (contains(regs[i], lat, lon) && regs[i].zmax > z) z = regs[i].zmax;
  return z;
}

}  // namespace apex
