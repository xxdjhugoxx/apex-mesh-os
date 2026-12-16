#pragma once
// APEX Mesh OS 0.4.7: what the GPS details screen knows about the receiver, fed byte by byte and
// sentence by sentence from WadaNmeaLocationProvider::loop() (no Arduino here: host-tested).
//   - UBX frames in the stream (the MON-VER answer) -> the receiver's name
//   - $..TXT -> a CASIC / L76K name
//   - $..GSV -> every satellite: system, PRN, elevation, azimuth, C/N0
//   - $..GSA -> which ones are used, the fix mode (2D / 3D) and PDOP / HDOP / VDOP
//   - sentences per second, the last 5 raw lines, time to first fix
// MIT, APEX Mesh OS.
#include "ApexGnss.h"

namespace apexgnss {

struct SatInfo {
  uint8_t sys;      // Sys
  uint16_t prn;
  int8_t elev;      // degrees, -1 unknown
  int16_t az;       // degrees, -1 unknown
  uint8_t cn0;      // dB-Hz, 0 = not tracked
  bool used;
  uint32_t at;      // millis() when last reported
};

class Rx {
 public:
  static constexpr int kMaxSats = 48;
  static constexpr int kLines = 5;
  static constexpr int kLineLen = 84;
  static constexpr uint32_t kStaleMs = 8000u;

  Ident id;
  bool ubx_answered = false;
  uint8_t fix_mode = 0;          // 1 none, 2 2D, 3 3D (GSA), 0 unknown
  uint16_t pdop10 = 0, hdop10 = 0, vdop10 = 0;   // tenths, 0 unknown
  uint32_t sentences = 0;        // all checksummed sentences
  uint16_t rate = 0;             // sentences in the last full second
  uint32_t first_byte_ms = 0;    // when the receiver was last powered / woken (the caller sets it)
  uint32_t ttff_ms = 0;          // first fix after that, 0 = not yet
  uint8_t talkers = 0;           // bit per Sys seen in GSV
  SatInfo sat[kMaxSats];
  int nsat = 0;

  void clear() { *this = Rx(); }

  // Every received byte (before the NMEA parser): catches UBX frames.
  void feedByte(uint8_t c) {
    switch (_ust) {
      case 0: if (c == 0xB5) _ust = 1; return;
      case 1: _ust = c == 0x62 ? 2 : (c == 0xB5 ? 1 : 0); return;
      case 2: _ubuf[0] = 0xB5; _ubuf[1] = 0x62; _ubuf[2] = c; _ust = 3; return;
      case 3: _ubuf[3] = c; _ust = 4; return;
      case 4: _ubuf[4] = c; _ust = 5; return;
      case 5:
        _ubuf[5] = c;
        _ulen = (uint16_t)(_ubuf[4] | (c << 8));
        if ((size_t)_ulen + 8u > sizeof _ubuf) { _ust = 0; return; }   // not a frame we keep
        _upos = 6; _ust = 6;
        return;
      default:
        _ubuf[_upos++] = c;
        if (_upos >= (size_t)_ulen + 8u) {
          _ust = 0;
          if (ubxChecksumOk(_ubuf, _upos) && _ubuf[2] == 0x0A && _ubuf[3] == 0x04) {
            Ident t;
            if (parseMonVer(_ubuf + 6, _ulen, t)) { id = t; ubx_answered = true; }
          }
        }
        return;
    }
  }

  // Every checksummed sentence ("$GPGSV,...*hh").
  void feedSentence(const char* s, uint32_t now) {
    if (!s || s[0] != '$') return;
    ++sentences;
    // rate: sentences counted per whole second
    if (!_sec_start || now - _sec_start >= 1000u) { rate = (uint16_t)_sec_n; _sec_n = 0; _sec_start = now ? now : 1; }
    ++_sec_n;
    // last lines (without the checksum's CR/LF)
    char* L = _lines[_line_head];
    size_t k = 0;
    for (const char* q = s; *q && *q != '\r' && *q != '\n' && k + 1 < (size_t)kLineLen; ++q) L[k++] = *q;
    L[k] = 0;
    _line_head = (_line_head + 1) % kLines;
    if (_line_n < kLines) ++_line_n;
    if (strlen(s) < 7) return;
    const char* body = s + 3;
    if (!strncmp(body, "TXT,", 4)) {
      if (!ubx_answered) { Ident t; if (parseTxt(s, t)) id = t; }
      return;
    }
    if (!strncmp(body, "GSV,", 4)) { gsv(s, now); return; }
    if (!strncmp(body, "GSA,", 4)) { gsa(s, now); return; }
  }

  // The receiver came on (power, wake): TTFF counts from here.
  void noteStart(uint32_t now) { first_byte_ms = now ? now : 1; ttff_ms = 0; }
  void noteFix(uint32_t now) { if (first_byte_ms && !ttff_ms) ttff_ms = (now - first_byte_ms) ? (now - first_byte_ms) : 1; }

  // The last lines, oldest first: i = 0.. lineCount()-1.
  int lineCount() const { return _line_n; }
  const char* line(int i) const { return _lines[(_line_head - _line_n + i + kLines * 2) % kLines]; }

  // Satellites currently reported (not stale), and per system used / in view.
  int inView(uint32_t now, int sys = -1) const { int n = 0; for (int i = 0; i < nsat; ++i) if (fresh(i, now) && (sys < 0 || sat[i].sys == sys)) ++n; return n; }
  int used(uint32_t now, int sys = -1) const { int n = 0; for (int i = 0; i < nsat; ++i) if (fresh(i, now) && sat[i].used && (sys < 0 || sat[i].sys == sys)) ++n; return n; }
  bool fresh(int i, uint32_t now) const { return i >= 0 && i < nsat && now - sat[i].at <= kStaleMs; }

  // A name for the screen: "u-blox 7", with the module when it reports one ("u-blox M10 (MAX-M10S)").
  void name(char* b, size_t cap, bool external) const {
    Chip c = id.chip;
    if (c == kUnknown && sentences) c = kNmeaOnly;
    if (id.model[0]) snprintf(b, cap, "%s (%s%s)", chipName(c), id.model, external ? ", external" : "");
    else if (external) snprintf(b, cap, "%s (external%s)", chipName(c), c == kUblox7 ? " GT-U7 / NEO-7M" : "");
    else snprintf(b, cap, "%s", chipName(c));
  }

 private:
  uint8_t _ust = 0;
  uint16_t _ulen = 0;
  size_t _upos = 0;
  uint8_t _ubuf[6 + 40 + 30 * 10 + 2];
  uint32_t _sec_start = 0;
  uint32_t _sec_n = 0;
  char _lines[kLines][kLineLen] = {};
  int _line_head = 0, _line_n = 0;
  uint16_t _gsa_used[12 * kSysN] = {};
  uint32_t _gsa_at = 0;

  static int fields(const char* s, int* f, int max) {   // comma fields after the sentence id; -1 = empty
    int n = 0;
    const char* p = strchr(s, ',');
    while (p && n < max) {
      ++p;
      if (*p == ',' || *p == '*' || !*p) f[n++] = -1;
      else f[n++] = atoiSafe(p);
      p = strpbrk(p, ",*");
      if (p && *p == '*') { break; }
    }
    return n;
  }
  static int atoiSafe(const char* p) {
    int v = 0; bool any = false;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); ++p; any = true; }
    return any ? v : -1;
  }
  int slot(uint8_t sys, uint16_t prn, uint32_t now) {
    for (int i = 0; i < nsat; ++i) if (sat[i].sys == sys && sat[i].prn == prn) return i;
    if (nsat < kMaxSats) { sat[nsat] = SatInfo{sys, prn, -1, -1, 0, false, now}; return nsat++; }
    int old = 0;   // full: reuse the stalest
    for (int i = 1; i < nsat; ++i) if (sat[i].at < sat[old].at) old = i;
    sat[old] = SatInfo{sys, prn, -1, -1, 0, false, now};
    return old;
  }
  static int sysOf(const char* s, int prn) {
    const int t = talkerSys(s);
    if (t >= 0) {
      if (t == kGps && prn >= 33 && prn <= 64) return kSbas;
      if (t == kGps && prn >= 193 && prn <= 202) return kQzss;
      return t;
    }
    return prnSys(prn);
  }
  void gsv(const char* s, uint32_t now) {
    int f[4 + 4 * 4 + 1];
    const int n = fields(s, f, 21);
    if (n < 3) return;
    for (int g = 0; g < 4; ++g) {
      const int b = 3 + g * 4;
      if (b >= n || f[b] < 1) break;
      const int sys = sysOf(s, f[b]);
      if (sys < 0) continue;
      talkers |= (uint8_t)(1u << sys);
      const int i = slot((uint8_t)sys, (uint16_t)f[b], now);
      sat[i].elev = (int8_t)(b + 1 < n && f[b + 1] >= 0 && f[b + 1] <= 90 ? f[b + 1] : -1);
      sat[i].az = (int16_t)(b + 2 < n && f[b + 2] >= 0 && f[b + 2] < 360 ? f[b + 2] : -1);
      sat[i].cn0 = (uint8_t)(b + 3 < n && f[b + 3] >= 0 && f[b + 3] < 100 ? f[b + 3] : 0);
      sat[i].at = now ? now : 1;
      sat[i].used = isUsed((uint8_t)sys, sat[i].prn, now);
    }
  }
  bool isUsed(uint8_t sys, uint16_t prn, uint32_t now) const {
    if (!_gsa_at || now - _gsa_at > kStaleMs) return false;
    for (int k = 0; k < 12; ++k) if (_gsa_used[sys * 12 + k] == prn) return true;
    return false;
  }
  void gsa(const char* s, uint32_t now) {
    // $xxGSA,mode,fix,prn x12,pdop,hdop,vdop[,systemId]
    int f[20];
    const int n = fields(s, f, 18);
    if (n < 2) return;
    if (f[1] >= 1 && f[1] <= 3) fix_mode = (uint8_t)f[1];
    // DOPs are decimals: read them as text
    const char* p = s;
    for (int k = 0; k < 15 && p; ++k) p = strchr(p + 1, ',');
    if (p) {
      pdop10 = dop10(p + 1);
      const char* q = strchr(p + 1, ',');
      if (q) { hdop10 = dop10(q + 1); const char* r = strchr(q + 1, ','); if (r) vdop10 = dop10(r + 1); }
    }
    // Which system: the talker, or for $GNGSA the first PRN's range
    int sys = talkerSys(s);
    int first = -1;
    for (int k = 0; k < 12 && 2 + k < n; ++k) if (f[2 + k] > 0) { first = f[2 + k]; break; }
    if (sys < 0 && first > 0) sys = prnSys(first);
    if (sys < 0) return;
    if (_gsa_at && now - _gsa_at > 1500u) memset(_gsa_used, 0, sizeof _gsa_used);   // a new epoch
    _gsa_at = now ? now : 1;
    for (int k = 0; k < 12; ++k) _gsa_used[sys * 12 + k] = (uint16_t)(2 + k < n && f[2 + k] > 0 ? f[2 + k] : 0);
    for (int i = 0; i < nsat; ++i) sat[i].used = isUsed(sat[i].sys, sat[i].prn, now);
  }
  static uint16_t dop10(const char* p) {
    int ip = 0, fr = -1;
    bool any = false;
    while (*p >= '0' && *p <= '9') { ip = ip * 10 + (*p - '0'); ++p; any = true; }
    if (*p == '.') { ++p; if (*p >= '0' && *p <= '9') fr = *p - '0'; }
    if (!any) return 0;
    const int v = ip * 10 + (fr < 0 ? 0 : fr);
    return (uint16_t)(v > 999 ? 999 : v);
  }
};

}  // namespace apexgnss
