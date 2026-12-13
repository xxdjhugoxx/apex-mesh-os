// SPDX-License-Identifier: MIT
// APEX Mesh OS: team position sharing over a PRIVATE MeshCore channel (host-testable).
//
// Wire format: the "#TEL:" / "#CAP:" channel texts that MeshCore TEAM defines and that
// MeshCore Open TAK (and its ATAK plugin) read as team members. Written from the public
// wire description only (no code from either app):
//   #TEL:<standard base64, no padding> of 11 bytes
//        lat  int32 big-endian, degrees x 1e7
//        lon  int32 big-endian, degrees x 1e7
//        radio battery byte  (0/1 unknown, else (mV - 2750) / 6 + 2, max 254)
//        phone battery byte  (0xFF = a radio on its own GPS, no phone)
//        forwarding byte     (0 = sent by the node itself)
//   #CAP:2:<flags hex>:<radio key: 12 hex of the public key, or ->:<app id or ->:<alias>
// The firmware prepends "<node name>: " to every channel text, so the receiver learns
// the sender from that; #CAP maps the node to a callsign (alias).
#pragma once
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace apex {

// ---- base64 (standard alphabet, no padding on output, padding tolerated on input) ----
inline int b64enc(const uint8_t* in, int n, char* out, int cap) {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  int o = 0;
  for (int i = 0; i < n; i += 3) {
    const uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
    const int chars = (n - i >= 3) ? 4 : (n - i == 2 ? 3 : 2);
    for (int k = 0; k < chars; ++k) {
      if (o + 1 >= cap) return -1;
      out[o++] = A[(v >> (18 - 6 * k)) & 63];
    }
  }
  if (o >= cap) return -1;
  out[o] = '\0';
  return o;
}

inline int b64val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+' || c == '-') return 62;
  if (c == '/' || c == '_') return 63;
  return -1;
}

inline int b64dec(const char* in, uint8_t* out, int cap) {
  uint32_t acc = 0; int bits = 0, o = 0;
  for (const char* p = in; *p && *p != ' '; ++p) {
    if (*p == '=') break;
    const int v = b64val(*p);
    if (v < 0) return -1;
    acc = acc << 6 | (uint32_t)v; bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (o >= cap) return -1;
      out[o++] = (uint8_t)(acc >> bits);
    }
  }
  return o;
}

inline uint8_t battByteFromMv(uint16_t mv) {
  if (mv == 0) return 0;
  if (mv <= 2750) return 2;
  uint32_t v = (uint32_t)(mv - 2750) / 6 + 2;
  return v > 254 ? 254 : (uint8_t)v;
}
inline uint16_t mvFromBattByte(uint8_t b) { return b < 2 ? 0 : (uint16_t)(2750 + (b - 2) * 6); }

struct TeamFix { double lat = 0, lon = 0; uint8_t radio_batt = 0, phone_batt = 0xFF, fwd = 0; };

// "#TEL:..." for this node. Returns the length, or -1 if `cap` is too small.
inline int encodeTel(double lat, double lon, uint16_t batt_mv, char* out, int cap) {
  const int32_t la = (int32_t)lround(lat * 1e7), lo = (int32_t)lround(lon * 1e7);
  uint8_t b[11] = {
    (uint8_t)(la >> 24), (uint8_t)(la >> 16), (uint8_t)(la >> 8), (uint8_t)la,
    (uint8_t)(lo >> 24), (uint8_t)(lo >> 16), (uint8_t)(lo >> 8), (uint8_t)lo,
    battByteFromMv(batt_mv), 0xFF, 0};
  if (cap < 6) return -1;
  memcpy(out, "#TEL:", 5);
  const int n = b64enc(b, 11, out + 5, cap - 5);
  return n < 0 ? -1 : 5 + n;
}

// Parse "#TEL:..." or "#T:..." (the latter carries extra mesh fields after the 11 bytes;
// only position and batteries are read). `text` is the body (sender prefix removed).
inline bool decodeTel(const char* text, TeamFix& f) {
  const char* p;
  if (!strncmp(text, "#TEL:", 5)) p = text + 5;
  else if (!strncmp(text, "#T:", 3)) p = text + 3;
  else return false;
  uint8_t b[48];
  const int n = b64dec(p, b, sizeof b);
  if (n < 11) return false;
  const int32_t la = (int32_t)((uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]);
  const int32_t lo = (int32_t)((uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7]);
  f.lat = la / 1e7; f.lon = lo / 1e7;
  if (f.lat < -90 || f.lat > 90 || f.lon < -180 || f.lon > 180) return false;
  if (la == 0 && lo == 0) return false;   // "no fix"
  f.radio_batt = b[8]; f.phone_batt = b[9]; f.fwd = b[10];
  return true;
}

// "#CAP:2:0:<12 hex key>:-:<alias>"
inline int encodeCap(const uint8_t* pub_key6, const char* alias, char* out, int cap) {
  char key[13] = "-";
  if (pub_key6) for (int i = 0; i < 6; ++i) snprintf(key + 2 * i, 3, "%02x", pub_key6[i]);
  char al[25]; size_t n = strlen(alias ? alias : "");
  if (n > 24) n = 24;
  memcpy(al, alias ? alias : "", n); al[n] = '\0';
  const int r = snprintf(out, cap, "#CAP:2:0:%s:-:%s", key, al);
  return (r < 0 || r >= cap) ? -1 : r;
}

// Alias from "#CAP:2:<flags>:<key>:<app>:<alias>", "" if not a #CAP:2 text.
inline bool decodeCapAlias(const char* text, char* alias, int cap) {
  if (strncmp(text, "#CAP:2:", 7)) return false;
  const char* p = text + 7;
  for (int f = 0; f < 3; ++f) { p = strchr(p, ':'); if (!p) return false; ++p; }
  snprintf(alias, cap, "%s", p);
  return true;
}

inline bool isTeamText(const char* body) {
  return !strncmp(body, "#TEL:", 5) || !strncmp(body, "#T:", 3) || !strncmp(body, "#CAP:", 5);
}

// ---- distance / bearing ----
inline double distanceM(double la1, double lo1, double la2, double lo2) {
  const double R = 6371000.0, r = M_PI / 180.0;
  const double dla = (la2 - la1) * r, dlo = (lo2 - lo1) * r;
  const double a = sin(dla / 2) * sin(dla / 2) + cos(la1 * r) * cos(la2 * r) * sin(dlo / 2) * sin(dlo / 2);
  return 2 * R * atan2(sqrt(a), sqrt(1 - a));
}
inline double bearingDeg(double la1, double lo1, double la2, double lo2) {
  const double r = M_PI / 180.0;
  const double y = sin((lo2 - lo1) * r) * cos(la2 * r);
  const double x = cos(la1 * r) * sin(la2 * r) - sin(la1 * r) * cos(la2 * r) * cos((lo2 - lo1) * r);
  double b = atan2(y, x) / r;
  return b < 0 ? b + 360.0 : b;
}
inline const char* compass8(double deg) {
  static const char* k[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  return k[(int)((deg + 22.5) / 45.0) & 7];
}

// ---- the team table: last fix per member, filled from the radio thread, read by the UI ----
struct TeamMember {
  char name[32];     // the node name from the channel prefix
  char alias[25];    // callsign from #CAP, "" if none heard
  double lat, lon;
  uint8_t radio_batt;
  uint32_t heard_ms; // millis() of the last fix
  bool used;
};

static constexpr int TEAM_MAX = 16;

class TeamTable {
 public:
  // Channel slot the team shares (-1 = off). Set by the UI; read by the radio side.
  volatile int channel = -1;

  // Feed every received channel text. `slot` = channel index, `text` = "<name>: <body>".
  // Returns true when it was a team text for the team channel (the UI hides those).
  bool onChannelText(int slot, const char* text, uint32_t now_ms) {
    if (slot < 0 || slot != channel || !text) return false;
    const char* sep = strstr(text, ": ");
    if (!sep) return false;
    char name[32]; size_t n = (size_t)(sep - text);
    if (n >= sizeof name) n = sizeof name - 1;
    memcpy(name, text, n); name[n] = '\0';
    const char* body = sep + 2;
    if (!isTeamText(body)) return false;
    TeamFix f;
    char alias[25];
    if (decodeTel(body, f)) {
      TeamMember* m = slotFor(name);
      m->lat = f.lat; m->lon = f.lon; m->radio_batt = f.radio_batt; m->heard_ms = now_ms ? now_ms : 1;
      ++gen_;
    } else if (decodeCapAlias(body, alias, sizeof alias)) {
      TeamMember* m = slotFor(name);
      snprintf(m->alias, sizeof m->alias, "%s", alias);
      ++gen_;
    }
    return true;
  }

  int count() const { int c = 0; for (const auto& m : m_) if (m.used && m.heard_ms) ++c; return c; }
  const TeamMember& at(int i) const { return m_[i]; }
  uint32_t generation() const { return gen_; }
  void clear() { for (auto& m : m_) m = TeamMember{}; ++gen_; }

 private:
  TeamMember* slotFor(const char* name) {
    TeamMember* oldest = &m_[0];
    for (auto& m : m_) {
      if (m.used && !strcmp(m.name, name)) return &m;
      if (!m.used) { oldest = &m; break; }
      if (m.heard_ms < oldest->heard_ms) oldest = &m;
    }
    *oldest = TeamMember{};
    oldest->used = true;
    snprintf(oldest->name, sizeof oldest->name, "%s", name);
    return oldest;
  }
  TeamMember m_[TEAM_MAX] = {};
  volatile uint32_t gen_ = 0;
};

TeamTable& teamTable();

}  // namespace apex
