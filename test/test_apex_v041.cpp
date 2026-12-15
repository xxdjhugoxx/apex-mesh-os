// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.1 host tests: the GPS state machine (off / searching / fix quality /
// failed timeouts), the satellites-in-view parser (GSV), and the lock screen's
// notification list.
// Build + run from the repo root (scripts/run-host-tests.sh does this):
//   g++ -std=c++17 -I src -I src/ui-touch test/test_apex_v041.cpp -o /tmp/t && /tmp/t
#include <stdio.h>
#include <string.h>

#include "ApexGpsState.h"
#include "ApexLockNotes.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

using namespace apexgps;

static Inputs on(uint32_t on_ms, uint32_t since, bool fix, uint32_t searching) {
  Inputs in;
  in.enabled = true;
  in.on_ms = on_ms;
  in.ms_since_sentence = since;
  in.fix = fix;
  in.searching_ms = searching;
  return in;
}

static void testStates() {
  Inputs off;
  CHECK(classify(off) == kOff);
  off.fix = true;   // a stale fix in the parser does not matter while off
  CHECK(classify(off) == kOff);

  // Just switched on, nothing heard yet: searching, not failed.
  CHECK(classify(on(5000, kUnknown, false, 5000)) == kSearching);
  CHECK(classify(on(29999, kUnknown, false, 29999)) == kSearching);
  // No module (a plain T-Deck), or a dead one: nothing for 30 s.
  CHECK(classify(on(30000, kUnknown, false, 30000)) == kFailed);
  // Sentences arriving, no fix: searching.
  CHECK(classify(on(600000, 800, false, 600000)) == kSearching);
  // The stream stopped for 30 s: failed, even with a fix still held by the parser.
  CHECK(classify(on(600000, 30000, true, 0)) == kFailed);
  CHECK(classify(on(600000, 29999, true, 0)) == kFix);
  // Searching longer than 20 minutes: failed.
  CHECK(classify(on(20 * 60000u - 1, 500, false, 20 * 60000u - 1)) == kSearching);
  CHECK(classify(on(20 * 60000u, 500, false, 20 * 60000u)) == kFailed);
  // A fix.
  CHECK(classify(on(90000, 200, true, 0)) == kFix);

  // Resting (battery saver): never failed, whatever the silence.
  Inputs r = on(3600000, kUnknown, false, 0);
  r.resting = true;
  CHECK(classify(r) == kResting);

  // A source that cannot report silence (the browser's location): only the 20 minutes count.
  Inputs w = on(3600000, kUnknown, false, 60000);
  w.can_tell_silence = false;
  CHECK(classify(w) == kSearching);
  w.searching_ms = 20 * 60000u;
  CHECK(classify(w) == kFailed);
  w.fix = true;
  CHECK(classify(w) == kFix);
}

static void testBars() {
  CHECK(fixBars(9, 10) == 4);    // HDOP 0.9, 10 sats
  CHECK(fixBars(10, 8) == 4);
  CHECK(fixBars(15, 8) == 3);    // HDOP 1.5
  CHECK(fixBars(10, 6) == 3);    // 6 sats
  CHECK(fixBars(35, 9) == 2);    // HDOP 3.5
  CHECK(fixBars(9, 4) == 2);
  CHECK(fixBars(80, 9) == 1);    // HDOP 8.0
  CHECK(fixBars(9, 3) == 1);
  CHECK(fixBars(255, -1) == 1);  // nothing reported
  CHECK(fixBars(0, 0) == 1);
  CHECK(fixBars(255, 9) == 4);   // HDOP not reported: satellites alone
  CHECK(fixBars(12, -1) == 3);   // satellites not reported: HDOP alone
}

static void testSky() {
  Sky sky;
  sky.clear();
  CHECK(!sky.any());
  CHECK(sky.inView(1000) == 0);
  // A u-blox cold start: GPS and GLONASS in view, some heard.
  sky.feed("$GPGSV,3,1,11,03,03,111,00,04,15,270,32,06,01,010,,13,06,292,41*74", 1000);
  sky.feed("$GPGSV,3,2,11,14,25,170,27,16,57,208,39,18,67,296,40,19,40,246,*74", 1000);
  sky.feed("$GPGSV,3,3,11,22,42,067,42,24,14,311,43,27,05,244,00*4D", 1000);
  sky.feed("$GLGSV,1,1,03,65,20,100,30,66,40,200,,67,10,300,25*6A", 1100);
  CHECK(sky.any());
  CHECK(sky.inView(1200) == 14);           // 11 GPS + 3 GLONASS
  CHECK(sky.heard(1200) == 9);             // SNR > 0: 04 13 14 16 18 22 24 + 65 67
  Sat top[5];
  const int n = sky.strongest(top, 5, 1200);
  CHECK(n == 5);
  CHECK(top[0].snr == 43 && top[0].prn == 24);
  CHECK(top[1].snr == 42 && top[1].prn == 22);
  for (int i = 1; i < n; ++i) CHECK(top[i - 1].snr >= top[i].snr);

  // A new cycle replaces the talker's satellites (no duplicates, the ones gone drop out).
  sky.feed("$GPGSV,1,1,02,03,10,111,35,04,20,270,36*70", 3000);
  CHECK(sky.inView(3100) == 2 + 3);
  // Stale talkers stop counting after a few seconds.
  CHECK(sky.inView(1100 + Sky::kStaleMs + 1) == 2);
  CHECK(sky.inView(3000 + Sky::kStaleMs + 1) == 0);

  // Junk and other sentences are ignored.
  sky.clear();
  sky.feed("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47", 10);
  sky.feed("$GPGSV", 10);
  sky.feed("", 10);
  sky.feed(nullptr, 10);
  CHECK(!sky.any());
  // Empty in-view field: ignored.
  sky.feed("$GPGSV,1,1,,*49", 10);
  CHECK(!sky.any());
  // BeiDou under either talker id is one constellation.
  sky.feed("$GBGSV,1,1,02,01,10,10,30,02,10,10,31*00", 20);
  sky.feed("$BDGSV,1,1,03,01,10,10,30,02,10,10,31,03,1,1,0*00", 30);
  CHECK(sky.inView(40) == 3);
}

static void testNotes() {
  using namespace apexnotes;
  Feed f;
  CHECK(f.count() == 0);
  f.push(kBattery, 100, "Battery low", "15% left");
  f.push(kMapDone, 200, "Map ready", "Miami, FL");
  f.push(kTeam, 300, "Alice", "SOS");
  CHECK(f.count() == 3);
  // The same kind + title replaces (a battery that stays low).
  const uint32_t g = f.gen();
  f.push(kBattery, 400, "Battery low", "10% left");
  CHECK(f.count() == 3);
  CHECK(f.gen() != g);

  Note convs[2];
  set(convs[0], kDm, 350, "Bob", "are you on the ridge?\nover", 4);
  set(convs[1], kChannel, 50, "#public", "hello", 1);
  CHECK(strchr(convs[0].text, '\n') == nullptr);

  Note out[3];
  int n = newest(f, convs, 2, out, 3);
  CHECK(n == 3);
  CHECK(out[0].kind == kBattery && out[0].ts == 400 && !strcmp(out[0].text, "10% left"));
  CHECK(out[1].kind == kDm && out[1].thread == 4);
  CHECK(out[2].kind == kTeam);

  // Fewer than three.
  Feed e;
  n = newest(e, convs, 1, out, 3);
  CHECK(n == 1 && out[0].kind == kDm);
  n = newest(e, convs, 0, out, 3);
  CHECK(n == 0);

  // Same time: the later event first.
  Feed t;
  t.push(kTeam, 500, "A", "x");
  t.push(kMapDone, 500, "B", "y");
  n = newest(t, nullptr, 0, out, 3);
  CHECK(n == 2 && out[0].kind == kMapDone);

  // The ring keeps the newest kCap events.
  Feed r;
  for (int i = 0; i < Feed::kCap + 3; ++i) { char nm[8]; snprintf(nm, sizeof nm, "m%d", i); r.push(kTeam, 1000 + i, nm, "a"); }
  CHECK(r.count() == Feed::kCap);
  n = newest(r, nullptr, 0, out, 3);
  CHECK(n == 3 && out[0].ts == 1000 + Feed::kCap + 2 && out[2].ts == 1000 + Feed::kCap);
  r.clear();
  CHECK(r.count() == 0);

  // Long text is cut, never overflows.
  Note big;
  char longt[200]; memset(longt, 'x', sizeof longt - 1); longt[sizeof longt - 1] = 0;
  set(big, kDm, 1, longt, longt);
  CHECK(strlen(big.title) == sizeof big.title - 1 && strlen(big.text) == sizeof big.text - 1);
}

// 0.4.1 field bug: outdoors with a real fix the icon flipped Fix <-> Searching. The parser's
// flag drops for a second or a few (one GGA quality 0, one RMC "V", the parser cleared on a
// wake). Shown through FixHold + classify, the state must stay Fix through those gaps and
// only go back to Searching after 30 s with no valid fix.
static State shown(FixHold& h, bool raw, uint32_t now) {
  Inputs in = on(600000, 200, h.update(raw, now), 0);
  return classify(in);
}
static void testFixHold() {
  FixHold h;
  CHECK(!h.ever());
  CHECK(shown(h, false, 1000) == kSearching);
  // A fix every second for a minute, with gaps of 1..5 s: never anything but Fix.
  uint32_t t = 10000;
  bool all_fix = true;
  for (int gap = 1; gap <= 5; ++gap) {
    for (int i = 0; i < 10; ++i, t += 1000) all_fix &= shown(h, true, t) == kFix;
    for (int i = 0; i < gap; ++i, t += 1000) all_fix &= shown(h, false, t) == kFix;
  }
  CHECK(all_fix);
  CHECK(h.ever());
  // A 29 s gap still Fix; the flag back resets the 30 s.
  const uint32_t last = t; shown(h, true, last);
  CHECK(shown(h, false, last + 29000) == kFix);
  CHECK(shown(h, false, last + 29999) == kFix);
  CHECK(shown(h, false, last + 30000) == kSearching);   // 30 s without a fix: searching again
  CHECK(shown(h, true, last + 31000) == kFix);
  // Flapping raw flag (fix, no fix, fix, ...) every second for 5 minutes: Fix throughout.
  bool flap_ok = true;
  for (uint32_t k = 0; k < 300; ++k) flap_ok &= shown(h, (k & 1) == 0, last + 32000 + k * 1000) == kFix;
  CHECK(flap_ok);
  // millis() wrapping past 2^32 inside a gap.
  FixHold w;
  w.update(true, 0xFFFFF000u);
  CHECK(w.held(0x00000F00u));            // 7.9 s later, across the wrap
  CHECK(!w.held(0xFFFFF000u + 30000u));
  // Reset (GPS off / Restart GPS search) drops it at once.
  h.reset();
  CHECK(!h.ever());
  CHECK(shown(h, false, last + 400000) == kSearching);
  // A receiver that stops sending still goes Failed, hold or not.
  FixHold f; f.update(true, 1000);
  Inputs in = on(600000, 31000, f.update(false, 2000), 0);
  CHECK(classify(in) == kFailed);
}

int main() {
  testStates();
  testFixHold();
  testBars();
  testSky();
  testNotes();
  printf("%s: %d passed, %d failed\n", __FILE__, g_pass, g_fail);
  return g_fail ? 1 : 0;
}
