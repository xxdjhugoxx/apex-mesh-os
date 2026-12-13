// SPDX-License-Identifier: MIT
//
// APEX Mesh OS: host test for the team position format (src/ui-touch/ApexTeam.h):
// #TEL / #CAP encode and decode, battery bytes, the team table, distance and bearing.
//
//   c++ -std=c++17 -Wall -Wextra -I src test/test_apex_team.cpp -o /tmp/apexteam && /tmp/apexteam

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui-touch/ApexTeam.h"

namespace apex { TeamTable& teamTable() { static TeamTable t; return t; } }
using namespace apex;

static bool near(double a, double b, double eps) { return fabs(a - b) < eps; }

int main() {
  // base64 round trip, all lengths 0..11 (unpadded output, padded input tolerated)
  for (int n = 0; n <= 11; ++n) {
    uint8_t in[11], back[16];
    for (int i = 0; i < n; ++i) in[i] = (uint8_t)(i * 37 + 5);
    char enc[32];
    const int el = b64enc(in, n, enc, sizeof enc);
    assert(el == (n * 4 + 2) / 3);
    assert(!strchr(enc, '='));
    assert(b64dec(enc, back, sizeof back) == n && !memcmp(in, back, n));
  }
  { uint8_t b[4]; assert(b64dec("TWFu", b, 4) == 3 && !memcmp(b, "Man", 3)); }
  { uint8_t b[4]; assert(b64dec("TWE=", b, 4) == 2 && !memcmp(b, "Ma", 2)); }
  { uint8_t b[4]; assert(b64dec("T!E", b, 4) == -1); }

  // battery byte
  assert(battByteFromMv(0) == 0);
  assert(battByteFromMv(2750) == 2);
  assert(battByteFromMv(4200) == (4200 - 2750) / 6 + 2);
  assert(battByteFromMv(5000) == 254);
  assert(mvFromBattByte(battByteFromMv(4002)) == 4002 - (4002 - 2750) % 6);

  // #TEL encode -> decode (downtown Miami, 1e-7 deg precision)
  char tel[40];
  const int tl = encodeTel(25.7745678, -80.1934567, 4100, tel, sizeof tel);
  assert(tl == 5 + 15 && !strncmp(tel, "#TEL:", 5));
  TeamFix f;
  assert(decodeTel(tel, f));
  assert(near(f.lat, 25.7745678, 1e-7) && near(f.lon, -80.1934567, 1e-7));
  assert(f.radio_batt == battByteFromMv(4100) && f.phone_batt == 0xFF && f.fwd == 0);
  // negative latitude / east longitude survive the int32 big-endian packing
  assert(encodeTel(-33.8688, 151.2093, 0, tel, sizeof tel) > 0 && decodeTel(tel, f));
  assert(near(f.lat, -33.8688, 1e-7) && near(f.lon, 151.2093, 1e-7));
  // "#T:" (extra fields after the 11 bytes) is read for the position too
  {
    uint8_t b[14] = {0x0F, 0xA0, 0x00, 0x00, 0xD0, 0x00, 0x00, 0x00, 100, 0xFF, 0, 3, 0x12, 0x34};
    char t[40] = "#T:";
    assert(b64enc(b, 14, t + 3, sizeof t - 3) > 0);
    assert(decodeTel(t, f) && f.radio_batt == 100);
  }
  assert(!decodeTel("#TEL:AAAA", f));                // too short
  assert(!decodeTel("hello", f));
  assert(encodeTel(0, 0, 0, tel, 8) == -1);           // cap too small

  // #CAP
  const uint8_t key[6] = {0xde, 0xad, 0xbe, 0xef, 0x01, 0x02};
  char cap[80];
  assert(encodeCap(key, "Kaj", cap, sizeof cap) > 0 && !strcmp(cap, "#CAP:2:0:deadbeef0102:-:Kaj"));
  char al[25];
  assert(decodeCapAlias(cap, al, sizeof al) && !strcmp(al, "Kaj"));
  assert(encodeCap(nullptr, "a-very-long-callsign-over-24-bytes", cap, sizeof cap) > 0);
  assert(decodeCapAlias(cap, al, sizeof al) && strlen(al) == 24);
  assert(!decodeCapAlias("#CAP:R:-:x", al, sizeof al));
  // every team text fits the 140-byte channel budget with a 32-char node name prefix
  assert(32 + 2 + (int)strlen(cap) < 140 && 32 + 2 + tl < 140);

  // team table: only the team channel counts, positions keyed by node name
  TeamTable t;
  assert(!t.onChannelText(2, "Sanne: #TEL:AAAA", 10));   // team off
  t.channel = 2;
  char line[80];
  encodeTel(25.76, -80.19, 3900, tel, sizeof tel);
  snprintf(line, sizeof line, "Sanne: %s", tel);
  assert(!t.onChannelText(1, line, 100));                // another channel
  assert(t.onChannelText(2, line, 100));
  assert(t.count() == 1 && !strcmp(t.at(0).name, "Sanne") && near(t.at(0).lat, 25.76, 1e-6));
  assert(!t.onChannelText(2, "Sanne: hello all", 110));  // chat is not a team text
  assert(t.onChannelText(2, "Sanne: #CAP:2:0:-:-:Bravo-1", 120) && !strcmp(t.at(0).alias, "Bravo-1"));
  snprintf(line, sizeof line, "Lars: %s", tel);
  assert(t.onChannelText(2, line, 130) && t.count() == 2);
  const uint32_t g = t.generation();
  snprintf(line, sizeof line, "Sanne: %s", tel);
  assert(t.onChannelText(2, line, 140) && t.count() == 2 && t.generation() != g);   // update, no new slot
  for (int i = 0; i < 40; ++i) {   // more members than slots: the oldest is replaced
    char nm[16]; snprintf(nm, sizeof nm, "N%d", i); snprintf(line, sizeof line, "%s: %s", nm, tel);
    t.onChannelText(2, line, 200 + i);
  }
  assert(t.count() == TEAM_MAX);

  // distance / bearing
  assert(near(distanceM(26.0, -80.0, 26.0, -80.0), 0, 0.01));
  const double d = distanceM(25.7600, -80.1900, 25.7690, -80.1900);   // 0.009 deg north ~ 1001 m
  assert(d > 990 && d < 1010);
  assert(near(bearingDeg(26.0, -80.0, 26.1, -80.0), 0, 0.5));
  assert(near(bearingDeg(26.0, -80.0, 26.0, -79.9), 90, 0.5));
  assert(near(bearingDeg(26.0, -80.0, 25.9, -80.0), 180, 0.5));
  assert(!strcmp(compass8(10), "N") && !strcmp(compass8(100), "E") && !strcmp(compass8(350), "N") && !strcmp(compass8(225), "SW"));
  printf("test_apex_team: ok\n");
  return 0;
}
