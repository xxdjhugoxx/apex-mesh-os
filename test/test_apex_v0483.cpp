// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.3 host tests: the zoom rule (Hugo, 2026-12-18).
//  - never enlarged tiles; the limit is the deepest installed pack covering the screen centre
//    (state 14, county 16, city 17); no pack there: the overview's 7;
//  - the four cases: state only, state + county, no pack, a pan across a pack's edge;
//  - Locate zoom (Close / Medium / Far) is capped by the same limit and the three differ.
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#define APEX_EXTRAS 1
#include "MapOverzoom.h"
#include "ApexUx.h"
#include "ApexReports.h"
#include "ApexTileCache.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexux;

// Test packs (Florida, Orlando's county, the overview). Coordinates are e7.
static const PackBox kOverview = { -850000000, 850000000, -1800000000, 1800000000, 7, true };
static const PackBox kFlorida  = { 244000000, 311000000, -876000000, -799000000, 14, true };
static const PackBox kOrange   = { 282000000, 288000000, -817000000, -808000000, 16, true };   // Orlando's county
static const PackBox kCity     = { 285000000, 286000000, -814000000, -813000000, 17, true };

static uint8_t apexhang_like_state() { return 2 | 1 | 16 | 32 | 64 | 128; }   // fix, BLE + phone, SD, screen off

struct Card { const PackBox* p[4]; int n; };
static uint8_t deepest(const Card& c, double lat, double lon) {
  return deepestAt(c.n, (int32_t)(lat * 1e7), (int32_t)(lon * 1e7), [&](int i, PackBox& b) { b = *c.p[i]; });
}
// Every zoom the + button can reach from z, as the map does it: the next allowed level.
static uint8_t zoomInAll(uint8_t z, uint8_t d) {
  const uint32_t levels = zoomLevels(d);
  for (;;) {
    int next = -1;
    for (int k = z + 1; k <= kZoomMax; ++k) if ((levels >> k) & 1u) { next = k; break; }
    if (next < 0) return z;
    z = (uint8_t)next;
  }
}

static const double kOrlando[2] = { 28.5384, -81.3789 }, kMiami[2] = { 25.7617, -80.1918 },
                    kAtlanta[2] = { 33.7490, -84.3880 };

static void testStateOnly() {
  const Card c = { { &kOverview, &kFlorida }, 2 };
  const uint8_t d = deepest(c, kMiami[0], kMiami[1]);
  CHECK(d == 14);
  CHECK(zoomCap(d) == 14);
  CHECK(zoomInAll(10, d) == 14);                  // + stops sharp at 14, never 15
  CHECK(atZoomLimit(14, d) && !atZoomLimit(13, d));
  CHECK(!((zoomLevels(d) >> 15) & 1u));
}

static void testStateAndCounty() {
  const Card c = { { &kOverview, &kFlorida, &kOrange }, 3 };
  CHECK(deepest(c, kOrlando[0], kOrlando[1]) == 16);   // inside the county: 16
  CHECK(deepest(c, kMiami[0], kMiami[1]) == 14);       // the same card in Miami: the state's 14
  CHECK(zoomInAll(12, 16) == 16);
  const Card city = { { &kOverview, &kFlorida, &kOrange, &kCity }, 4 };
  CHECK(deepest(city, 28.5384, -81.3789) == 17);        // a city pack: 17
  CHECK(zoomCap(17) == 17);
}

static void testNoPack() {
  const Card none = { { nullptr }, 0 };
  CHECK(deepest(none, kMiami[0], kMiami[1]) == 0);
  CHECK(zoomCap(0) == 7);                               // nothing at all: the overview's 7
  const Card ov = { { &kOverview, &kFlorida }, 2 };
  CHECK(deepest(ov, kAtlanta[0], kAtlanta[1]) == 7);     // outside Florida: the overview
  CHECK(zoomInAll(3, 7) == 7);
  CHECK(atZoomLimit(7, 7));
}

static void testPanAcrossEdge() {
  const Card c = { { &kOverview, &kFlorida, &kOrange }, 3 };
  // At z16 in the county, then pan east out of it (still in Florida): back to 14.
  uint8_t z = 16;
  double lon = kOrlando[1];
  int steps = 0;
  for (; lon < -80.5; lon += 0.05, ++steps) {
    z = zoomAfterMove(z, deepest(c, kOrlando[0], lon));
    CHECK(z <= zoomCap(deepest(c, kOrlando[0], lon)));   // never above what is installed here
  }
  CHECK(steps > 5 && z == 14);
  // Pan back into the county: the zoom stays at 14 (never zooms in by itself).
  z = zoomAfterMove(z, deepest(c, kOrlando[0], kOrlando[1]));
  CHECK(z == 14);
  // Out of Florida altogether at 14: the overview's 7.
  CHECK(zoomAfterMove(14, deepest(c, kAtlanta[0], kAtlanta[1])) == 7);
  // Inside, nothing moves.
  CHECK(zoomAfterMove(12, 16) == 12 && zoomAfterMove(16, 16) == 16);
}

static void testLocateZoomCapped() {
  // State 14: Close 14, Medium 13, Far 11 (three different zooms).
  CHECK(locateZoom(kClose, 14) == 14 && locateZoom(kMedium, 14) == 13 && locateZoom(kFar, 14) == 11);
  // County 16 and city 17: Close is the limit.
  CHECK(locateZoom(kClose, 16) == 16 && locateZoom(kMedium, 16) == 13 && locateZoom(kFar, 16) == 11);
  CHECK(locateZoom(kClose, 17) == 17);
  // Never above the limit, for every pack depth and choice.
  for (int d = 0; d <= 19; ++d)
    for (uint8_t ch = kClose; ch <= kFar; ++ch) {
      const uint8_t z = locateZoom(ch, (uint8_t)d);
      CHECK(z <= zoomCap((uint8_t)d) && z >= kZoomMin);
    }
  // No pack: everything stops at 7.
  CHECK(locateZoom(kClose, 0) == 7 && locateZoom(kMedium, 0) == 7 && locateZoom(kFar, 0) == 7);
}

static void testNeverEnlarged() {
  for (int z = 0; z <= 19; ++z)
    for (int s = 0; s < z; ++s) CHECK(!overzoomSourceOk((uint8_t)z, (uint8_t)s));
  CHECK(zoomCap(25) == kZoomMax);                       // a pack deeper than the UI: the UI's 19
}

// ---- crash reports (ApexReports.h) -------------------------------------------------------------
static void testReports() {
  using namespace apexrep;
  CHECK(!wanted({false, false, false, false}));
  CHECK(wanted({true, false, false, false}) && wanted({false, true, false, false}) && wanted({false, false, true, false}) && wanted({false, false, false, true}));
  char b[64];
  struct tm t = {}; t.tm_year = 126; t.tm_mon = 11; t.tm_mday = 18; t.tm_hour = 14; t.tm_min = 7;
  folderName(b, sizeof b, &t, 3, "0.4.8.3");
  CHECK(!strcmp(b, "2026-12-18-1407-0.4.8.3"));
  folderName(b, sizeof b, nullptr, 7, "0.4.8.3");
  CHECK(!strcmp(b, "boot-0007-0.4.8.3"));
  folderName(b, sizeof b, nullptr, 1, "a/b c:d");   // never a path or a bad name
  CHECK(!strcmp(b, "boot-0001-a-b-c-d"));
  folderName(b, 8, &t, 0, "0.4.8.3");               // cut, still terminated
  CHECK(strlen(b) == 7);
  // keep 10
  CHECK(toDrop(0) == 0 && toDrop(9) == 0 && toDrop(10) == 1 && toDrop(14) == 5);
  // the summary
  const uint32_t bt[3] = {0x42001234, 0x42005678, 0x40379abc};
  const char* log[2] = {"2h loop r-1 e116 ETIMEDOUT @0KB 0/0 #0 heap 32K/23K", "4h loop r-1 e116 ETIMEDOUT"};
  Info in = {};
  in.product = "APEX Mesh OS"; in.version = "0.4.8.3"; in.reset = "crash (panic/abort)";
  in.hang_phase = "contacts-save @mesh"; in.crash_count = 1;
  in.task = "loopTask"; in.pc = 0x42001234; in.bt = bt; in.bt_n = 3;
  in.prev_valid = true; in.prev_up_s = 7215; in.prev_heap_int = 40 * 1024; in.prev_largest_int = 20 * 1024; in.prev_psram = 6000 * 1024;
  in.prev_state = apexhang_like_state();
  in.heap_int = 90 * 1024; in.largest_int = 60 * 1024; in.heap_psram = 7000 * 1024;
  in.log = log; in.log_n = 2; in.core_saved = true; in.core_bytes = 65536;
  static char out[4096];
  const size_t n = summary(in, out, sizeof out);
  CHECK(n == strlen(out) && n > 300);
  CHECK(strstr(out, "version: 0.4.8.3\n"));
  CHECK(strstr(out, "hang: the loop was stuck in \"contacts-save @mesh\""));
  CHECK(strstr(out, "task: loopTask\nPC: 0x42001234\nbacktrace: 0x42001234 0x42005678 0x40379abc\n"));
  CHECK(strstr(out, "uptime before the restart: 2h 00m 15s\n"));
  CHECK(strstr(out, "internal 40 KB free (largest block 20 KB)"));
  CHECK(strstr(out, "GPS fix, Wi-Fi off, Bluetooth on (phone connected), SD card in, screen off"));
  CHECK(strstr(out, "core dump: core.elf (65536 bytes)"));
  CHECK(strstr(out, "  2h loop r-1 e116 ETIMEDOUT @0KB 0/0 #0 heap 32K/23K\n"));
  // No coredump, no previous run, a tiny buffer: never past the end.
  Info bare = {}; bare.version = "0.4.8.3";
  summary(bare, out, sizeof out);
  CHECK(strstr(out, "task: (no core dump)") && strstr(out, "uptime before the restart: unknown") && strstr(out, "(empty)"));
  char tiny[40]; memset(tiny, 'x', sizeof tiny);
  const size_t m = summary(in, tiny, 20);
  CHECK(m < 20 && tiny[m] == 0 && tiny[25] == 'x');
}

// ---- the map tile cache + worker queue (ApexTileCache.h) ---------------------------------------
static void testTileCache() {
  using namespace apextc;
  static uint8_t bufs[6][4];
  Cache<6> c;
  for (int i = 0; i < 6; ++i) c.e[i].buf = bufs[i];
  int idx = -1;
  // A visible miss is queued; the same ask again is still pending; the worker takes it.
  CHECK(c.request(14, 100, 200, kVisible, &idx) == 0 && c.e[idx].st == kQueued);
  CHECK(c.request(14, 100, 200, kVisible, &idx) == 0);
  CHECK(c.request(15, 1, 1, kPrefetch, nullptr) == 0);
  int j = c.take();
  CHECK(j == idx && c.e[j].st == kLoading);                     // visible before prefetch
  CHECK(c.request(14, 100, 200, kVisible, nullptr) == 0);       // loading: still pending
  CHECK(c.finish(j, c.gen, true, false));
  CHECK(c.request(14, 100, 200, kVisible, &idx) == 1 && idx == j);   // ready: copy it
  // A tile no pack has.
  c.request(14, 101, 200, kVisible, &idx);
  j = c.take();
  CHECK(c.e[j].x == 101);
  c.finish(j, c.gen, false, false);
  CHECK(c.request(14, 101, 200, kVisible, nullptr) == -1);
  // A new render pass drops visible requests of the old pass the worker did not start.
  c.request(13, 50, 100, kVisible, &idx);
  CHECK(c.e[idx].st == kQueued);
  c.beginRender();
  CHECK(c.e[idx].st == kEmpty);
  CHECK(c.count(kQueued) == 1);                                // the prefetch stays
  // The card changed while the worker loads: its result is thrown away.
  c.request(12, 7, 7, kVisible, &idx);
  j = c.take();
  CHECK(j >= 0 && c.e[j].z == 12);
  const uint32_t g = c.gen;
  c.invalidate();
  CHECK(c.e[j].st == kLoading);                                // the worker still owns it
  CHECK(!c.finish(j, g, true, false) && c.e[j].st == kEmpty);
  CHECK(c.request(14, 100, 200, kVisible, nullptr) == 0);      // ready before: stale now, queued again
  // Full of visible work of this pass: the caller falls back to the old way.
  Cache<3> f;
  static uint8_t fb[3][4];
  for (int i = 0; i < 3; ++i) f.e[i].buf = fb[i];
  f.beginRender();
  CHECK(f.request(5, 0, 0, kVisible, nullptr) == 0 && f.request(5, 1, 0, kVisible, nullptr) == 0 && f.request(5, 2, 0, kVisible, nullptr) == 0);
  CHECK(f.request(5, 3, 0, kVisible, nullptr) == -2);
  CHECK(f.pendingVisible() == 3);
  // A visible request may push out a queued prefetch, never the other way round.
  Cache<2> p;
  static uint8_t pb[2][4];
  p.e[0].buf = pb[0]; p.e[1].buf = pb[1];
  p.beginRender();
  CHECK(p.request(9, 0, 0, kPrefetch, nullptr) == 0 && p.request(9, 1, 0, kPrefetch, nullptr) == 0);
  CHECK(p.request(8, 0, 0, kVisible, nullptr) == 0);
  CHECK(p.request(9, 2, 0, kPrefetch, nullptr) == -2);         // a prefetch never pushes out queued work
  CHECK(p.request(8, 1, 0, kVisible, nullptr) == 0);           // evicts the remaining prefetch
  CHECK(p.request(9, 3, 0, kPrefetch, nullptr) == -2);         // no room: visible work wins
  // LRU: the least recently used ready entry goes first.
  Cache<2> l;
  static uint8_t lb[2][4];
  l.e[0].buf = lb[0]; l.e[1].buf = lb[1];
  int a = -1, b = -1;
  l.request(4, 0, 0, kVisible, &a); l.finish(l.take(), l.gen, true, false);
  l.request(4, 1, 0, kVisible, &b); l.finish(l.take(), l.gen, true, false);
  l.beginRender();
  l.request(4, 0, 0, kVisible, nullptr);                       // a used again
  l.beginRender();
  int k = -1;
  CHECK(l.request(4, 2, 0, kVisible, &k) == 0 && k == b);      // b was older
  // An entry without a buffer is never used (PSRAM ran out at start).
  Cache<1> nb;
  CHECK(nb.request(1, 0, 0, kVisible, nullptr) == -2 && nb.take() == -1);
  // Prefetch: z+1 first (4x the tiles, around the centre), then z-1; never past the levels.
  Key keys[64];
  const int n = prefetchKeys(14, 4500.0 * 256, 7000.0 * 256, 320, 240, 3, 14, keys, 64);
  CHECK(n > 0 && n <= 64);
  for (int i = 0; i < n; ++i) CHECK(keys[i].z == 13);          // 15 is past the limit 14
  const int m = prefetchKeys(13, 4500.0 * 256, 7000.0 * 256, 320, 240, 3, 14, keys, 64);
  CHECK(m > n && keys[0].z == 14 && keys[m - 1].z == 12);
  for (int i = 0; i < m; ++i)
    if (keys[i].z == 14) CHECK(keys[i].x >= 8999 && keys[i].x <= 9001 && keys[i].y >= 13999 && keys[i].y <= 14001);
  CHECK(prefetchKeys(3, 100, 100, 320, 240, 3, 3, keys, 64) == 0);
}

int main() {
  testReports();
  testTileCache();
  testStateOnly();
  testStateAndCounty();
  testNoPack();
  testPanAcrossEdge();
  testLocateZoomCapped();
  testNeverEnlarged();
  printf("test_apex_v0483: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
