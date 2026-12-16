#pragma once
// APEX Mesh OS 0.4.7: GPS receiver identification and the pure parts of the GPS details screen
// (no Arduino, no LVGL), so test/test_apex_gnss.cpp runs them on the host.
//   - which receiver is on the wire: UBX MON-VER (u-blox 6 / 7 / 8 / M10 / F9), else the NMEA
//     talker IDs and $GPTXT / $PCAS replies (Quectel L76K and other CASIC chips)
//   - the ONLY commands APEX sends to a receiver, per chip, built here and checked by the tests:
//     version polls and the start / restart a module documents. Nothing is ever saved to the
//     receiver (no UBX-CFG-CFG save, no CFG-VALSET to BBR/flash, no $PCAS00), and the backup /
//     standby request goes to u-blox M10 only.
//   - position formats: decimal, DMS, MGRS; single-band L1 frequencies per system
// MIT, APEX Mesh OS.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

namespace apexgnss {

// ---- Receivers ---------------------------------------------------------------------------
enum Chip : uint8_t {
  kUnknown = 0,
  kUblox6,     // NEO-6M and clones (GPS + SBAS)
  kUblox7,     // NEO-7M, GT-U7 (GPS or GLONASS, + SBAS + QZSS)
  kUblox8,     // NEO-M8N, M8Q (GPS + GLONASS + Galileo + BeiDou, concurrent)
  kUbloxM10,   // MAX-M10S, Beitian BE-250 / BE-280 / BE-880 (4 systems concurrent)
  kUbloxF9,    // ZED-F9P (dual band; reported, not configured)
  kQuectelL76K,// CASIC AT6558 core (GPS + BeiDou + GLONASS)
  kNmeaOnly,   // talks NMEA, never answered a version poll
};
inline bool isUblox(Chip c) { return c >= kUblox6 && c <= kUbloxF9; }

inline const char* chipName(Chip c) {
  switch (c) {
    case kUblox6:      return "u-blox 6";
    case kUblox7:      return "u-blox 7";
    case kUblox8:      return "u-blox M8";
    case kUbloxM10:    return "u-blox M10";
    case kUbloxF9:     return "u-blox F9";
    case kQuectelL76K: return "Quectel L76K";
    case kNmeaOnly:    return "NMEA receiver";
    default:           return "Unknown receiver";
  }
}

// MON-VER payload: swVersion[30], hwVersion[10], then extension[30] x n (ASCII, NUL padded).
// The hardware version names the generation: 00040007 = 6, 00070000 = 7, 00080000 = M8,
// 00190000 = F9, 000A0000 = M10.
struct Ident {
  Chip chip = kUnknown;
  char model[24] = "";      // "NEO-7M", "MAX-M10S" (from "MOD=" when the module reports it)
  char fw[32] = "";         // "ROM CORE 1.00 (59842)", "FWVER=SPG 5.10", "URANUS5,V5.3.0.0"
};
inline void copyField(char* dst, size_t cap, const uint8_t* src, size_t n) {
  size_t k = 0;
  for (size_t i = 0; i < n && k + 1 < cap; ++i) {
    const char ch = (char)src[i];
    if (!ch) break;
    if (ch >= 32 && ch < 127) dst[k++] = ch;
  }
  dst[k] = 0;
}
inline bool parseMonVer(const uint8_t* p, size_t len, Ident& out) {
  if (!p || len < 40) return false;
  char hw[11];
  copyField(hw, sizeof hw, p + 30, 10);
  if (!strcmp(hw, "00040007") || !strncmp(hw, "0004", 4)) out.chip = kUblox6;
  else if (!strncmp(hw, "0007", 4)) out.chip = kUblox7;
  else if (!strncmp(hw, "0008", 4)) out.chip = kUblox8;
  else if (!strncmp(hw, "0019", 4)) out.chip = kUbloxF9;
  else if (!strncmp(hw, "000A", 4) || !strncmp(hw, "000a", 4)) out.chip = kUbloxM10;
  else return false;
  copyField(out.fw, sizeof out.fw, p, 30);
  for (size_t off = 40; off + 30 <= len; off += 30) {
    char ext[31];
    copyField(ext, sizeof ext, p + off, 30);
    if (!strncmp(ext, "MOD=", 4)) snprintf(out.model, sizeof out.model, "%s", ext + 4);
    else if (!strncmp(ext, "FWVER=", 6)) snprintf(out.fw, sizeof out.fw, "%s", ext + 6);
  }
  return true;
}
// $GPTXT / $GNTXT lines: a CASIC chip (the L76K) answers $PCAS06,0 with "SW=URANUS..." or
// reports "...CASIC..." at start-up. Returns true when it named the receiver.
inline bool parseTxt(const char* s, Ident& out) {
  if (!s || s[0] != '$' || strncmp(s + 3, "TXT,", 4)) return false;
  const char* sw = strstr(s, "SW=");
  if (strstr(s, "URANUS") || strstr(s, "CASIC") || strstr(s, "Quectel") || strstr(s, "L76K")) {
    out.chip = kQuectelL76K;
    if (sw) {
      size_t k = 0;
      for (const char* q = sw + 3; *q && *q != '*' && k + 1 < sizeof out.fw; ++q) out.fw[k++] = *q;
      out.fw[k] = 0;
    }
    return true;
  }
  return false;
}

// The talker IDs seen: one bit per system, to name an NMEA-only receiver and fill the
// per-system satellite rows.
enum Sys : uint8_t { kGps = 0, kGlonass = 1, kGalileo = 2, kBeidou = 3, kQzss = 4, kSbas = 5, kSysN = 6 };
inline int talkerSys(const char* s) {   // "$GPGSV" -> kGps; "$GN..." (combined) -> -1
  if (!s || s[0] != '$' || !s[1] || !s[2]) return -1;
  const char a = s[1], b = s[2];
  if (a == 'G' && b == 'P') return kGps;
  if (a == 'G' && b == 'L') return kGlonass;
  if (a == 'G' && b == 'A') return kGalileo;
  if ((a == 'G' && b == 'B') || (a == 'B' && b == 'D')) return kBeidou;
  if (a == 'G' && b == 'Q') return kQzss;
  return -1;
}
inline const char* sysName(int s) {
  static const char* const k[kSysN] = { "GPS", "GLONASS", "Galileo", "BeiDou", "QZSS", "SBAS" };
  return s >= 0 && s < kSysN ? k[s] : "?";
}
// Single-band L1 centre frequency per system, MHz (GLONASS is FDMA: 1602 + k x 0.5625).
inline double l1MHz(int s) {
  switch (s) {
    case kGps: case kGalileo: case kQzss: case kSbas: return 1575.42;
    case kBeidou: return 1561.098;
    case kGlonass: return 1602.0;
    default: return 0;
  }
}
// The system of a satellite from its NMEA PRN (NMEA 4.x numbering, as most receivers send).
inline int prnSys(int prn) {
  if (prn >= 1 && prn <= 32) return kGps;
  if (prn >= 33 && prn <= 64) return kSbas;
  if (prn >= 65 && prn <= 96) return kGlonass;
  if (prn >= 193 && prn <= 202) return kQzss;
  if (prn >= 201 && prn <= 263) return kBeidou;   // 201..237 (u-blox "BeiDou") / 401+ elsewhere
  if (prn >= 301 && prn <= 336) return kGalileo;
  return -1;
}

// ---- Commands (the only bytes APEX writes to a receiver) -----------------------------------
// UBX frame: B5 62 class id len16 payload ck_a ck_b. Returns the frame length, 0 when it does
// not fit.
inline size_t ubxFrame(uint8_t cls, uint8_t id, const uint8_t* pl, uint16_t n, uint8_t* out, size_t cap) {
  if (cap < (size_t)n + 8u) return 0;
  out[0] = 0xB5; out[1] = 0x62; out[2] = cls; out[3] = id; out[4] = (uint8_t)(n & 0xFF); out[5] = (uint8_t)(n >> 8);
  for (uint16_t i = 0; i < n; ++i) out[6 + i] = pl[i];
  uint8_t a = 0, b = 0;
  for (size_t i = 2; i < (size_t)n + 6u; ++i) { a = (uint8_t)(a + out[i]); b = (uint8_t)(b + a); }
  out[6 + n] = a; out[7 + n] = b;
  return (size_t)n + 8u;
}
inline bool ubxChecksumOk(const uint8_t* f, size_t len) {
  if (len < 8 || f[0] != 0xB5 || f[1] != 0x62) return false;
  const size_t n = (size_t)f[4] | ((size_t)f[5] << 8);
  if (len != n + 8) return false;
  uint8_t a = 0, b = 0;
  for (size_t i = 2; i < n + 6; ++i) { a = (uint8_t)(a + f[i]); b = (uint8_t)(b + a); }
  return f[n + 6] == a && f[n + 7] == b;
}
// UBX-MON-VER poll (every u-blox generation answers; other receivers ignore it).
inline size_t monVerPoll(uint8_t* out, size_t cap) { return ubxFrame(0x0A, 0x04, nullptr, 0, out, cap); }

// "Reset GPS module": a restart of the GNSS engine only (UBX-CFG-RST resetMode 0x02, controlled
// software reset of the GNSS) - hot keeps everything, warm forgets the ephemeris, cold forgets
// almanac + ephemeris + position. Valid on u-blox 6/7/8/M10. The configuration is not touched.
enum Start : uint8_t { kHot = 0, kWarm = 1, kCold = 2 };
inline size_t ubxRestart(Start s, uint8_t* out, size_t cap) {
  const uint16_t mask = s == kHot ? 0x0000 : s == kWarm ? 0x0001 : 0xFFFF;
  const uint8_t pl[4] = { (uint8_t)(mask & 0xFF), (uint8_t)(mask >> 8), 0x02, 0x00 };
  return ubxFrame(0x06, 0x04, pl, 4, out, cap);
}
// NMEA command with its checksum: "$PCAS10,2" -> "$PCAS10,2*1E\r\n".
inline size_t nmeaCmd(const char* body, char* out, size_t cap) {
  if (!body || body[0] != '$') return 0;
  uint8_t ck = 0;
  for (const char* q = body + 1; *q; ++q) ck ^= (uint8_t)*q;
  const int n = snprintf(out, cap, "%s*%02X\r\n", body, ck);
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}
// CASIC (L76K): $PCAS06,0 asks the firmware version; $PCAS10,<0 hot|1 warm|2 cold> restarts.
// $PCAS10,3 (factory reset) and $PCAS00 (save) are never sent.
inline size_t casicVersionQuery(char* out, size_t cap) { return nmeaCmd("$PCAS06,0", out, cap); }
inline size_t casicRestart(Start s, char* out, size_t cap) {
  return nmeaCmd(s == kHot ? "$PCAS10,0" : s == kWarm ? "$PCAS10,1" : "$PCAS10,2", out, cap);
}
// What a "Reset GPS module" may send to this chip. Unknown / NMEA-only / F9: nothing (a byte a
// receiver does not expect is not worth the risk).
inline bool canRestart(Chip c) { return c == kUblox6 || c == kUblox7 || c == kUblox8 || c == kUbloxM10 || c == kQuectelL76K; }
// The u-blox backup / standby request (RXM-PMREQ, 16-byte M10 form) only on an M10.
inline bool mayStandby(Chip c) { return c == kUbloxM10; }
// Is a command one of the forbidden kinds? (Used by the tests and as a last check before a write.)
inline bool isForbiddenUbx(const uint8_t* f, size_t len) {
  if (len < 6 || f[0] != 0xB5 || f[1] != 0x62) return false;
  if (f[2] == 0x06 && f[3] == 0x09) return true;                    // CFG-CFG (save / load / clear)
  if (f[2] == 0x06 && f[3] == 0x8A && len > 7 && (f[7] & 0x06)) return true;   // VALSET to BBR / flash
  if (f[2] == 0x06 && f[3] == 0x04 && len >= 10 && f[8] != 0x02 && f[8] != 0x08 && f[8] != 0x09) return true;   // CFG-RST other than GNSS-only
  return false;
}

// ---- Position formats ----------------------------------------------------------------------
inline void fmtDecimal(double lat, double lon, char* b, size_t cap) { snprintf(b, cap, "%.6f, %.6f", lat, lon); }
inline void fmtDms(double lat, double lon, char* b, size_t cap) {
  auto part = [](double v, char* o, size_t c, char pos, char neg) {
    const char h = v >= 0 ? pos : neg;
    v = fabs(v);
    int d = (int)v;
    const double mf = (v - d) * 60.0;
    int m = (int)mf;
    double s = (mf - m) * 60.0;
    if (s >= 59.95) { s = 0; if (++m == 60) { m = 0; ++d; } }
    snprintf(o, c, "%d\xC2\xB0%02d'%04.1f\"%c", d, m, s, h);
  };
  char a[24], o[24];
  part(lat, a, sizeof a, 'N', 'S');
  part(lon, o, sizeof o, 'E', 'W');
  snprintf(b, cap, "%s %s", a, o);
}
// MGRS (WGS84, 1 m): "17R NL 12345 67890". Outside -80..84 latitude (UPS): empty.
inline bool fmtMgrs(double lat, double lon, char* b, size_t cap) {
  if (!(lat >= -80.0 && lat < 84.0) || !(lon >= -180.0 && lon <= 180.0)) { if (cap) b[0] = 0; return false; }
  int zone = (int)floor((lon + 180.0) / 6.0) + 1;
  if (zone > 60) zone = 60;
  if (lat >= 56.0 && lat < 64.0 && lon >= 3.0 && lon < 12.0) zone = 32;   // Norway
  if (lat >= 72.0 && lat < 84.0) {                                         // Svalbard
    if (lon >= 0.0 && lon < 9.0) zone = 31; else if (lon >= 9.0 && lon < 21.0) zone = 33;
    else if (lon >= 21.0 && lon < 33.0) zone = 35; else if (lon >= 33.0 && lon < 42.0) zone = 37;
  }
  const double a = 6378137.0, f = 1 / 298.257223563, e2 = f * (2 - f), ep2 = e2 / (1 - e2), k0 = 0.9996;
  const double lon0 = ((zone - 1) * 6 - 180 + 3) * M_PI / 180.0;
  const double phi = lat * M_PI / 180.0, lam = lon * M_PI / 180.0;
  const double N = a / sqrt(1 - e2 * sin(phi) * sin(phi));
  const double T = tan(phi) * tan(phi), C = ep2 * cos(phi) * cos(phi), A = cos(phi) * (lam - lon0);
  const double M = a * ((1 - e2 / 4 - 3 * e2 * e2 / 64 - 5 * e2 * e2 * e2 / 256) * phi
                       - (3 * e2 / 8 + 3 * e2 * e2 / 32 + 45 * e2 * e2 * e2 / 1024) * sin(2 * phi)
                       + (15 * e2 * e2 / 256 + 45 * e2 * e2 * e2 / 1024) * sin(4 * phi)
                       - (35 * e2 * e2 * e2 / 3072) * sin(6 * phi));
  const double E = k0 * N * (A + (1 - T + C) * A * A * A / 6 + (5 - 18 * T + T * T + 72 * C - 58 * ep2) * pow(A, 5) / 120) + 500000.0;
  double Nn = k0 * (M + N * tan(phi) * (A * A / 2 + (5 - T + 9 * C + 4 * C * C) * pow(A, 4) / 24
                                       + (61 - 58 * T + T * T + 600 * C - 330 * ep2) * pow(A, 6) / 720));
  if (lat < 0) Nn += 10000000.0;
  static const char kBand[] = "CDEFGHJKLMNPQRSTUVWX";
  int bi = (int)floor((lat + 80.0) / 8.0);
  if (bi > 19) bi = 19;
  const char band = kBand[bi];
  static const char kCol[] = "ABCDEFGHJKLMNPQRSTUVWXYZ";   // 24 letters, no I / O
  static const char kRow[] = "ABCDEFGHJKLMNPQRSTUV";       // 20 letters
  const int set = (zone - 1) % 6;                           // 6 column sets of 8 letters
  const int e100k = (int)floor(E / 100000.0);
  const char col = kCol[((set % 3) * 8 + e100k - 1) % 24];
  const int n100k = (int)floor(fmod(Nn, 2000000.0) / 100000.0);
  const char row = kRow[(n100k + (zone % 2 == 0 ? 5 : 0)) % 20];
  const long e5 = (long)floor(fmod(E, 100000.0)), n5 = (long)floor(fmod(Nn, 100000.0));
  snprintf(b, cap, "%d%c %c%c %05ld %05ld", zone, band, col, row, e5, n5);
  return true;
}

// ---- Time to first fix ---------------------------------------------------------------------
// Cold start = the receiver had no fix since power-on and no recent one; warm = a fix within
// the last 4 hours (the ephemeris may still be good); hot = a fix within the last 30 min.
enum StartKind : uint8_t { kStartCold = 0, kStartWarm = 1, kStartHot = 2 };
inline StartKind startKind(uint32_t since_last_fix_s, bool ever) {
  if (!ever) return kStartCold;
  if (since_last_fix_s <= 1800u) return kStartHot;
  if (since_last_fix_s <= 4u * 3600u) return kStartWarm;
  return kStartCold;
}
inline const char* startName(StartKind k) { return k == kStartHot ? "hot" : k == kStartWarm ? "warm" : "cold"; }

}  // namespace apexgnss
