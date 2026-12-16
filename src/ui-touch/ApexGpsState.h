// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.1: what the GPS is doing, for the status-bar icon, the lock screen,
// the GPS page and the map, plus the satellites-in-view the NMEA stream reports.
//
// Pure logic, no Arduino or LVGL: host-tested in test/test_apex_v041.cpp.
//
// States:
//   Off        the GPS switch is off (grey icon with a slash)
//   Searching  on, no fix yet (icon + magnifying glass; "GPS 3/9" alternates with the clock)
//   Fix        a position (green icon + 1..4 bars from HDOP and satellites used)
//   Failed     the receiver does not answer: no valid NMEA for 30 s while on (or no module,
//              as on a plain T-Deck), or searching for longer than 20 minutes (red X)
//   Resting    the battery saver has the receiver off between checks on purpose
//              (drawn like Searching, without the animation; never "Failed")
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

namespace apexgps {

enum State : uint8_t { kOff = 0, kSearching = 1, kFix = 2, kFailed = 3, kResting = 4 };

static constexpr uint32_t kNoDataMs   = 30000u;          // no NMEA for this long while on: failed
static constexpr uint32_t kSearchMaxMs = 20u * 60000u;   // searching longer than this: failed
static constexpr uint32_t kUnknown    = 0xFFFFFFFFu;

struct Inputs {
  bool     enabled = false;           // the GPS switch
  bool     resting = false;           // the saver has it off between checks
  bool     fix = false;               // the parser holds a valid position
  bool     can_tell_silence = true;   // this board knows whether sentences arrive
  uint32_t on_ms = 0;                 // how long it has been switched on (or awake)
  uint32_t ms_since_sentence = kUnknown;   // since the last checksummed sentence (kUnknown: none yet)
  uint32_t searching_ms = 0;          // how long this search has run without a fix
};

inline State classify(const Inputs& in) {
  if (!in.enabled) return kOff;
  if (in.resting) return kResting;
  if (in.can_tell_silence) {
    // Silent: nothing ever arrived and it has been on long enough, or the stream stopped.
    const bool silent = in.ms_since_sentence == kUnknown ? in.on_ms >= kNoDataMs
                                                        : in.ms_since_sentence >= kNoDataMs;
    if (silent) return kFailed;
  }
  if (in.fix) return kFix;
  if (in.searching_ms >= kSearchMaxMs) return kFailed;
  return kSearching;
}

// ---- Fix hysteresis (0.4.1 field bug: the icon flapped Fix <-> Searching outdoors) ----------
// The parser's fix flag is whatever the LAST GGA or RMC said: one GGA with quality 0/6 or one
// RMC with status V (both normal for a second while the receiver re-solves), or the parser being
// cleared when the battery saver wakes the receiver, drops it for a second or two. Shown as is,
// that flips the icon and restarts the "GPS 3/9" clock alternation. The shown fix holds until
// there has been NO valid fix for kFixHoldMs.
static constexpr uint32_t kFixHoldMs = 30000u;

class FixHold {
 public:
  // raw: the parser says it has a fix now. Returns the fix to show.
  bool update(bool raw, uint32_t now) {
    if (raw) { last_ = now ? now : 1; ever_ = true; return true; }
    return held(now);
  }
  bool held(uint32_t now) const { return last_ && (uint32_t)(now - last_) < kFixHoldMs; }
  bool ever() const { return ever_; }                // a fix since the last reset
  uint32_t lastMs() const { return last_; }
  void reset() { last_ = 0; ever_ = false; }        // GPS switched off, or "Restart GPS search"
 private:
  uint32_t last_ = 0;
  bool ever_ = false;
};

// Fix quality as 1..4 bars from HDOP (tenths: 11 = 1.1; 0 or 255 = not reported) and the
// satellites used in the fix (-1/0 = not reported).
inline int fixBars(int hdop10, int sats_used) {
  const bool hd = hdop10 > 0 && hdop10 < 255;
  const bool sa = sats_used > 0;
  if (!hd && !sa) return 1;
  int by_h = 4, by_s = 4;
  if (hd) by_h = hdop10 <= 10 ? 4 : hdop10 <= 20 ? 3 : hdop10 <= 50 ? 2 : 1;
  if (sa) by_s = sats_used >= 8 ? 4 : sats_used >= 6 ? 3 : sats_used >= 4 ? 2 : 1;
  return by_h < by_s ? by_h : by_s;
}

// ---- Satellites in view, from GSV sentences ---------------------------------------
// $GPGSV,<msgs>,<msg#>,<in view>,<prn>,<elev>,<az>,<snr>,... per talker (GP GPS, GL GLONASS,
// GA Galileo, GB/BD BeiDou, GQ QZSS). The in-view count is summed over talkers heard in the
// last few seconds; each satellite keeps its SNR (dB-Hz, 0 = tracked but not heard).
struct Sat { char talker; uint8_t prn; uint8_t snr; uint32_t at; };

class Sky {
 public:
  static constexpr int kMaxSats = 40;
  static constexpr int kTalkers = 6;
  static constexpr uint32_t kStaleMs = 6000u;

  void clear() { memset(this, 0, sizeof *this); }

  // Feed one checksummed NMEA sentence ("$..GSV,...*hh"). Other sentences are ignored.
  void feed(const char* s, uint32_t now) {
    if (!s || s[0] != '$' || strlen(s) < 7) return;
    if (strncmp(s + 3, "GSV", 3) != 0) return;
    const char tk = talkerKey(s[1], s[2]);
    int f[4 + 4 * 4];   // msgs, msg#, in view, then up to 4 x (prn, elev, az, snr)
    bool have[20];
    const int nf = fields(s + 6, f, have, 20);
    if (nf < 3 || !have[2]) return;
    const int t = talkerSlot(tk);
    if (t < 0) return;
    _view[t] = (uint8_t)(f[2] < 0 ? 0 : f[2] > 99 ? 99 : f[2]);
    _view_at[t] = now ? now : 1;
    _view_tk[t] = tk;
    if (have[1] && f[1] == 1) dropTalker(tk);   // a new cycle for this talker
    for (int g = 0; g < 4; ++g) {
      const int b = 3 + g * 4;
      if (b >= nf || !have[b]) break;
      const int prn = f[b];
      if (prn <= 0 || prn > 255) continue;
      const int snr = (b + 3 < nf && have[b + 3]) ? f[b + 3] : 0;
      put(tk, (uint8_t)prn, (uint8_t)(snr < 0 ? 0 : snr > 99 ? 99 : snr), now);
    }
  }

  // Satellites in view now (all talkers heard in the last kStaleMs).
  int inView(uint32_t now) const {
    int n = 0;
    for (int t = 0; t < kTalkers; ++t)
      if (_view_at[t] && now - _view_at[t] < kStaleMs) n += _view[t];
    return n;
  }
  // Satellites with a signal (SNR > 0), fresh.
  int heard(uint32_t now) const {
    int n = 0;
    for (int i = 0; i < _n; ++i) if (_s[i].snr > 0 && now - _s[i].at < kStaleMs) ++n;
    return n;
  }
  // Up to cap fresh satellites, strongest first. Returns how many.
  int strongest(Sat* out, int cap, uint32_t now) const {
    int k = 0;
    for (int i = 0; i < _n; ++i) {
      if (now - _s[i].at >= kStaleMs || cap <= 0) continue;
      int j;
      if (k < cap) j = k++;
      else if (_s[i].snr > out[cap - 1].snr) j = cap - 1;
      else continue;
      for (; j > 0 && out[j - 1].snr < _s[i].snr; --j) out[j] = out[j - 1];   // insert, strongest first
      out[j] = _s[i];
    }
    return k;
  }
  bool any() const { for (int t = 0; t < kTalkers; ++t) if (_view_at[t]) return true; return false; }

 private:
  Sat _s[kMaxSats];
  int _n;
  uint8_t _view[kTalkers];
  uint32_t _view_at[kTalkers];
  char _view_tk[kTalkers];

  static char talkerKey(char a, char b) {
    if (a == 'G' && b == 'P') return 'P';
    if (a == 'G' && b == 'L') return 'L';
    if (a == 'G' && b == 'A') return 'A';
    if ((a == 'G' && b == 'B') || (a == 'B' && b == 'D')) return 'B';
    if (a == 'G' && b == 'Q') return 'Q';
    return 'N';
  }
  int talkerSlot(char tk) {
    for (int t = 0; t < kTalkers; ++t) if (_view_at[t] && _view_tk[t] == tk) return t;
    for (int t = 0; t < kTalkers; ++t) if (!_view_at[t]) return t;
    return -1;
  }
  void dropTalker(char tk) {
    int w = 0;
    for (int i = 0; i < _n; ++i) if (_s[i].talker != tk) _s[w++] = _s[i];
    _n = w;
  }
  void put(char tk, uint8_t prn, uint8_t snr, uint32_t now) {
    for (int i = 0; i < _n; ++i)
      if (_s[i].talker == tk && _s[i].prn == prn) { _s[i].snr = snr; _s[i].at = now; return; }
    if (_n < kMaxSats) { _s[_n++] = { tk, prn, snr, now }; return; }
    int old = 0;   // full: replace the oldest
    for (int i = 1; i < _n; ++i) if (_s[i].at < _s[old].at) old = i;
    _s[old] = { tk, prn, snr, now };
  }
  // Comma-separated integers after p (which points at the first ','), up to '*' or the
  // end; empty fields are marked absent.
  static int fields(const char* p, int* out, bool* have, int cap) {
    int n = 0;
    while (n < cap && *p == ',') {
      ++p;
      const char* q = p;
      while (*q && *q != ',' && *q != '*' && *q != '\r' && *q != '\n') ++q;
      have[n] = q > p;
      out[n] = have[n] ? atoi(p) : 0;
      ++n;
      p = q;
    }
    return n;
  }
};

// ---- 0.4.3: last known and manual positions ------------------------------------------
// Where "my position" comes from. Only a live GPS fix is ever shared (team/ATAK
// updates, adverts); the last fix and a hand-set position are drawn gray on the map
// and never sent as if they were a fix.
enum PosSource : uint8_t { kPosNone = 0, kPosGps, kPosLast, kPosManual };
inline PosSource pickPosition(bool gps_fix, bool have_last, bool have_manual) {
  if (gps_fix) return kPosGps;
  if (have_manual) return kPosManual;   // the user said where they are: it beats an old fix
  if (have_last) return kPosLast;
  return kPosNone;
}
inline bool shareable(PosSource s) { return s == kPosGps; }

// A saved fix (epoch seconds, from the clock the GPS set). Older than kLastFixMaxAge it
// is no longer drawn; age 0..max is drawn gray with its age.
constexpr uint32_t kLastFixMaxAge = 7u * 24u * 3600u;
inline bool lastFixUsable(uint32_t fix_epoch, uint32_t now_epoch) {
  if (!fix_epoch) return false;
  if (now_epoch < fix_epoch) return fix_epoch - now_epoch <= 300;   // clock a little behind: fine
  return now_epoch - fix_epoch <= kLastFixMaxAge;
}
// Save the running fix to NVS this often (and once when it is lost): flash wear stays tiny.
constexpr uint32_t kLastFixSaveS = 600;
inline bool lastFixSaveDue(uint32_t saved_epoch, uint32_t now_epoch) {
  return !saved_epoch || now_epoch < saved_epoch || now_epoch - saved_epoch >= kLastFixSaveS;
}
// "Last fix 2 h ago"
inline void ageText(char* b, size_t cap, uint32_t age_s) {
  if (age_s < 90) snprintf(b, cap, "just now");
  else if (age_s < 3600) snprintf(b, cap, "%u min ago", (unsigned)(age_s / 60));
  else if (age_s < 48u * 3600u) snprintf(b, cap, "%u h ago", (unsigned)(age_s / 3600));
  else snprintf(b, cap, "%u d ago", (unsigned)(age_s / 86400));
}

}  // namespace apexgps
