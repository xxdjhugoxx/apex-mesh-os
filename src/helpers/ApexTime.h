// SPDX-License-Identifier: MIT
// APEX Mesh OS: time zone helpers (host-testable, no Arduino).
//
//  * compose(): the zone's POSIX rule with the user's "Daylight saving time: Auto / On / Off"
//    and "+/- 1 hour" quick fix applied, still as one POSIX TZ string, so localtime() keeps
//    switching DST by itself in Auto.
//  * suggest(): a zone id (TimeZones.h) for a GPS position, from a small offline table:
//    US states by box (Arizona without DST, Indiana/Florida panhandle splits are by
//    longitude), then Canada/Mexico/Europe/... by box, then plain longitude as a last resort.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

namespace ApexTime {

enum DstMode : uint8_t { kDstAuto = 0, kDstOn = 1, kDstOff = 2 };

// One "name+offset" piece of a POSIX TZ. Offset in seconds, POSIX sign (west of UTC positive).
struct Piece { char name[16]; long off; bool has_off; };

inline const char* parseName(const char* p, char* out, size_t cap) {
  size_t n = 0;
  if (*p == '<') {
    ++p;
    while (*p && *p != '>') { if (n + 1 < cap) out[n++] = *p; ++p; }
    if (*p == '>') ++p;
  } else {
    while (*p && isalpha((unsigned char)*p)) { if (n + 1 < cap) out[n++] = *p; ++p; }
  }
  out[n] = 0;
  return p;
}
inline const char* parseOffset(const char* p, long& secs, bool& ok) {
  ok = false;
  int sign = 1;
  if (*p == '+') ++p; else if (*p == '-') { sign = -1; ++p; }
  if (!isdigit((unsigned char)*p)) return p;
  long h = 0, m = 0, s = 0;
  while (isdigit((unsigned char)*p)) h = h * 10 + (*p++ - '0');
  if (*p == ':') { ++p; while (isdigit((unsigned char)*p)) m = m * 10 + (*p++ - '0'); }
  if (*p == ':') { ++p; while (isdigit((unsigned char)*p)) s = s * 10 + (*p++ - '0'); }
  secs = sign * (h * 3600 + m * 60 + s);
  ok = true;
  return p;
}
inline int fmtOffset(char* out, size_t cap, long secs) {
  const char* sg = secs < 0 ? "-" : "";
  if (secs < 0) secs = -secs;
  const long h = secs / 3600, m = (secs % 3600) / 60;
  return m ? snprintf(out, cap, "%s%ld:%02ld", sg, h, m) : snprintf(out, cap, "%s%ld", sg, h);
}

// base: a POSIX TZ ("EST5EDT,M3.2.0,M11.1.0"). adjust_h: the quick fix, +1 = clock one hour later.
// Returns false (out = base) if base does not parse.
inline bool compose(const char* base, DstMode mode, int adjust_h, char* out, size_t cap) {
  if (!out || !cap) return false;
  snprintf(out, cap, "%s", base ? base : "UTC0");
  if (!base) return false;
  if (adjust_h < -12) adjust_h = -12;
  if (adjust_h > 12) adjust_h = 12;
  Piece st{}, dst{};
  const char* p = parseName(base, st.name, sizeof st.name);
  bool ok;
  p = parseOffset(p, st.off, ok);
  if (!st.name[0] || !ok) return false;
  bool has_dst = false;
  const char* rule = "";
  if (*p && *p != ',') {
    p = parseName(p, dst.name, sizeof dst.name);
    has_dst = dst.name[0] != 0;
    if (*p && *p != ',') { p = parseOffset(p, dst.off, ok); dst.has_off = ok; }
    if (!dst.has_off) dst.off = st.off - 3600;
    rule = p;   // ",M3.2.0,M11.1.0" or ""
  }
  const long adj = (long)adjust_h * 3600;
  char so[16], dso[16];
  if (mode == kDstOff || !has_dst) {
    long off = st.off - adj;
    if (mode == kDstOn) off -= 3600;      // a zone without DST forced to summer time
    fmtOffset(so, sizeof so, off);
    snprintf(out, cap, "<%s>%s", st.name, so);
    return true;
  }
  if (mode == kDstOn) {
    fmtOffset(dso, sizeof dso, dst.off - adj);
    snprintf(out, cap, "<%s>%s", dst.name, dso);
    return true;
  }
  fmtOffset(so, sizeof so, st.off - adj);
  fmtOffset(dso, sizeof dso, dst.off - adj);
  if (*rule == ',' || !*rule) snprintf(out, cap, "<%s>%s<%s>%s%s", st.name, so, dst.name, dso, rule);
  else return false;
  return true;
}

// ---- GPS -> zone suggestion -------------------------------------------------------------
// Zone ids from TimeZones.h (stable forever there).
enum : uint8_t {
  kCET = 0, kUK = 1, kUTC = 2, kUSEastern = 3, kUSCentral = 4, kUSMountain = 5, kUSArizona = 6,
  kUSPacific = 7, kUSAlaska = 8, kUSHawaii = 9, kCanAtlantic = 10, kBrazil = 11, kIndia = 12,
  kChina = 13, kJapan = 14, kSydney = 15, kCAT = 17, kSAST = 18, kEAT = 19, kWAT = 20, kEgypt = 21,
  kEET = 22, kWET = 23, kMoscow = 24, kTurkey = 25, kArabia = 26, kIran = 27, kGulf = 28,
  kPakistan = 29, kNepal = 30, kBangladesh = 31, kIndochina = 32, kSingapore = 33, kPerth = 34,
  kKorea = 35, kAdelaide = 36, kBrisbane = 37, kNZ = 38, kArgentina = 39, kMexicoCity = 40,
  kNewfoundland = 41,
};

struct Box { float s, w, n, e; uint8_t zone; };

// Checked in order: the first box holding the point wins, so exceptions come first.
static const Box kBoxes[] = {
  // ---- USA: exceptions before the big boxes ----
  {18.9f, -160.3f, 22.3f, -154.8f, kUSHawaii},
  {51.0f, -180.0f, 71.5f, -129.9f, kUSAlaska},
  {31.3f, -114.9f, 37.0f, -109.05f, kUSArizona},          // Arizona (Navajo Nation keeps DST; rare)
  {24.3f, -87.7f, 31.0f, -85.0f, kUSCentral},             // Florida panhandle west of the Apalachicola
  {24.3f, -85.0f, 31.0f, -79.8f, kUSEastern},             // rest of Florida
  {37.7f, -88.1f, 41.8f, -86.8f, kUSCentral},             // NW + SW Indiana (Chicago / Evansville)
  {37.7f, -86.8f, 41.8f, -84.7f, kUSEastern},             // Indiana
  {36.5f, -89.6f, 39.2f, -85.9f, kUSCentral},             // western Kentucky
  {34.9f, -90.4f, 36.7f, -85.6f, kUSCentral},             // middle + west Tennessee
  {34.9f, -85.6f, 36.7f, -81.6f, kUSEastern},             // east Tennessee (Chattanooga, Knoxville)
  {36.5f, -85.9f, 39.2f, -81.9f, kUSEastern},             // east Kentucky (Louisville, Lexington)
  {41.6f, -90.5f, 48.3f, -87.5f, kUSCentral},             // Wisconsin / Upper Peninsula edge
  {41.7f, -87.5f, 48.3f, -82.4f, kUSEastern},             // Michigan
  {45.9f, -104.1f, 49.0f, -101.0f, kUSMountain},          // SW North Dakota
  {42.4f, -104.1f, 45.95f, -101.0f, kUSMountain},         // W South Dakota
  {36.99f, -102.1f, 41.0f, -101.4f, kUSMountain},         // W Kansas / Nebraska strip
  {31.0f, -106.7f, 32.0f, -104.0f, kUSMountain},          // El Paso
  {41.9f, -117.1f, 49.0f, -111.0f, kUSMountain},          // Idaho south / Montana west edge (Boise)
  {45.5f, -117.2f, 49.0f, -116.0f, kUSPacific},           // Idaho panhandle
  {32.5f, -124.5f, 49.0f, -114.6f, kUSPacific},           // CA, OR, WA, NV
  {31.3f, -114.6f, 49.0f, -102.0f, kUSMountain},          // Mountain states
  {25.8f, -106.7f, 49.4f, -85.0f, kUSCentral},            // the middle
  {24.3f, -85.0f, 47.5f, -66.9f, kUSEastern},             // the east
  {43.0f, -69.0f, 47.5f, -66.9f, kUSEastern},             // Maine
  // ---- Canada (south parts) ----
  {46.5f, -59.5f, 52.0f, -52.5f, kNewfoundland},
  {43.3f, -67.0f, 48.0f, -59.5f, kCanAtlantic},
  {41.6f, -90.0f, 56.0f, -66.9f, kUSEastern},             // Ontario + Quebec
  {48.9f, -102.0f, 60.0f, -88.0f, kUSCentral},            // Manitoba (Saskatchewan: no DST, close enough)
  {48.9f, -120.0f, 60.0f, -102.0f, kUSMountain},          // Alberta
  {48.2f, -139.1f, 60.0f, -114.0f, kUSPacific},           // British Columbia
  // ---- Mexico, Caribbean, South America ----
  {14.5f, -118.5f, 32.8f, -86.7f, kMexicoCity},
  {-34.0f, -74.0f, 5.3f, -34.8f, kBrazil},
  {-55.1f, -73.6f, -21.8f, -53.6f, kArgentina},
  // ---- Europe / Africa / Asia / Oceania ----
  {49.8f, -10.7f, 60.9f, 1.8f, kUK},
  {36.9f, -9.6f, 42.2f, -6.2f, kWET},                     // Portugal
  {27.6f, -18.2f, 29.5f, -13.4f, kWET},                   // Canary Islands
  {54.0f, 20.0f, 70.1f, 31.6f, kEET},                     // Finland / Baltics
  {34.8f, 19.3f, 48.3f, 30.0f, kEET},                     // Greece, Romania, Bulgaria, Moldova
  {44.3f, 22.1f, 52.4f, 40.2f, kEET},                     // Ukraine
  {35.0f, -9.5f, 71.2f, 24.2f, kCET},
  {35.8f, 26.0f, 42.1f, 44.8f, kTurkey},
  {22.0f, 24.7f, 31.7f, 36.9f, kEgypt},
  {41.0f, 27.0f, 70.0f, 60.0f, kMoscow},
  {12.0f, 34.5f, 32.2f, 55.7f, kArabia},
  {22.6f, 51.0f, 26.1f, 59.9f, kGulf},
  {25.0f, 44.0f, 39.8f, 63.3f, kIran},
  {23.6f, 60.9f, 37.1f, 75.0f, kPakistan},
  {26.3f, 80.0f, 30.5f, 88.2f, kNepal},
  {6.7f, 68.1f, 35.7f, 97.4f, kIndia},
  {20.6f, 88.0f, 26.7f, 92.7f, kBangladesh},
  {-11.0f, 92.2f, 28.5f, 109.5f, kIndochina},
  {33.0f, 124.6f, 38.7f, 130.0f, kKorea},
  {24.0f, 122.9f, 45.6f, 146.0f, kJapan},
  {18.0f, 73.0f, 53.6f, 135.1f, kChina},
  {-11.0f, 95.0f, 20.0f, 127.0f, kSingapore},
  {-35.2f, 112.9f, -13.7f, 129.0f, kPerth},
  {-38.1f, 129.0f, -26.0f, 141.0f, kAdelaide},
  {-29.2f, 138.0f, -9.1f, 153.7f, kBrisbane},
  {-43.7f, 140.9f, -28.1f, 153.7f, kSydney},
  {-47.4f, 166.3f, -34.3f, 178.6f, kNZ},
  {-35.0f, 11.6f, -22.1f, 32.9f, kSAST},
  {-18.0f, 21.0f, -10.0f, 36.0f, kCAT},
  {-12.0f, 28.8f, 5.0f, 51.5f, kEAT},
  {-6.0f, -18.0f, 24.0f, 16.0f, kWAT},
};

// Fallback by longitude: the nearest whole-hour UTC zone among the list's no-DST zones,
// or UTC. Returns a zone id.
inline uint8_t byLongitude(double lon) {
  const int h = (int)(lon >= 0 ? (lon + 7.5) / 15.0 : (lon - 7.5) / 15.0);
  switch (h) {
    case -10: return kUSHawaii; case -9: return kUSAlaska; case -8: return kUSPacific; case -7: return kUSArizona;
    case -6: return kMexicoCity; case -5: return kUSEastern; case -4: return kCanAtlantic; case -3: return kBrazil;
    case 0: return kUTC; case 1: return kWAT; case 2: return kSAST; case 3: return kEAT; case 4: return kGulf;
    case 5: return kPakistan; case 6: return kBangladesh; case 7: return kIndochina; case 8: return kSingapore;
    case 9: return kJapan; case 10: return kBrisbane; case 12: return kNZ;
    default: return kUTC;
  }
}

// The suggested zone for a position; `exact` false when only the longitude fallback matched.
inline uint8_t suggest(double lat, double lon, bool* exact = nullptr) {
  for (const Box& b : kBoxes) {
    if (lat >= b.s && lat <= b.n && lon >= b.w && lon <= b.e) { if (exact) *exact = true; return b.zone; }
  }
  if (exact) *exact = false;
  return byLongitude(lon);
}

}  // namespace ApexTime
