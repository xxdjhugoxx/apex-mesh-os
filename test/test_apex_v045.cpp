// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5 host tests: where the map opens with or without GPS (never 0,0),
// the hand-set mark, pins, and the catalog line of the overview map.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include "ApexMapView.h"
#include "ApexCatalog.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexmap;

static const Box kFlorida{-87.64, 24.39, -79.97, 31.0, 5, 13, false};
static const Box kBroward{-80.88, 25.957, -80.031, 26.335, 8, 16, false};
static const Pt kNone{false, 0, 0};

static void testPriority() {
  const Pt fix{true, 28.5383, -81.3792}, mark{true, 28.55, -81.37}, last{true, 28.6, -81.4};   // Orlando, a public spot
  Box both[2] = {kFlorida, kBroward};
  View v = choose(fix, mark, last, both, 2, 320, 240);
  CHECK(v.src == kFix && v.lat == fix.lat && v.zoom == 0);
  v = choose(kNone, mark, last, both, 2, 320, 240);
  CHECK(v.src == kMark && v.lat == mark.lat);
  v = choose(kNone, kNone, last, both, 2, 320, 240);
  CHECK(v.src == kLast && v.lon == last.lon);
  // No position at all, Florida installed: Florida, all of it, at its first level (z5).
  v = choose(kNone, kNone, kNone, both, 1, 320, 240);
  CHECK(v.src == kRegion && v.region == 0);
  CHECK(v.lat > 24.39 && v.lat < 31.0 && v.lon > -87.64 && v.lon < -79.97);
  CHECK(v.zoom == 5);
  // Two regions, none used last: the most detailed one.
  v = choose(kNone, kNone, kNone, both, 2, 320, 240);
  CHECK(v.src == kRegion && v.region == 1 && v.zoom == 9);   // Broward fits at z9, deeper than its z8 start
  // The one used last wins.
  both[0].last = true;
  v = choose(kNone, kNone, kNone, both, 2, 320, 240);
  CHECK(v.region == 0);
  // Nothing installed: the United States, never 0,0.
  v = choose(kNone, kNone, kNone, nullptr, 0, 320, 240);
  CHECK(v.src == kUsa && v.lat == kUsaLat && v.lon == kUsaLon && v.zoom == kUsaZoom);
  // A "fix" or mark at 0,0 is no position.
  const Pt zero{true, 0.0, 0.0};
  v = choose(zero, zero, zero, nullptr, 0, 320, 240);
  CHECK(v.src == kUsa);
  // Garbage in a region box is skipped.
  Box bad{10, 10, 5, 5, 3, 9, true};
  v = choose(kNone, kNone, kNone, &bad, 1, 320, 240);
  CHECK(v.src == kUsa);
  // Never 0,0, whatever comes in.
  const Pt nanp{true, NAN, 1.0};
  for (int a = 0; a < 2; ++a) {
    v = choose(a ? nanp : zero, nanp, zero, &bad, 1, 320, 240);
    CHECK(valid(v.lat, v.lon));
  }
}

static void testFit() {
  // The US at zoom 3 on a 320 x 240 screen? 58 degrees = 330 px: no. Zoom 2: yes.
  Box usa{-124.85, 24.4, -66.88, 49.4, 3, 10, false};
  CHECK(fitZoom(usa, 320, 240) == 2);
  CHECK(regionZoom(usa, 320, 240) == 3);   // never above the region's first level
  CHECK(fitZoom(kFlorida, 320, 240) == 5);
  CHECK(fitZoom(kFlorida, 640, 480) == 6);
  Box tiny{-81.4, 28.5, -81.39, 28.51, 8, 16, false};
  CHECK(regionZoom(tiny, 320, 240) == 14);   // 0.01 deg of latitude is 260 px at z15: fits at z14
  Box tiny2{-81.4, 28.5, -81.3999, 28.5001, 8, 16, false};
  CHECK(regionZoom(tiny2, 320, 240) == 16);  // capped at its last level
  double la, lo;
  centre(kFlorida, &la, &lo);
  CHECK(fabs(lo - (-83.805)) < 1e-9 && la > 27.6 && la < 27.8);   // Mercator middle, a bit north of 27.695
}

static void testMark() {
  Mark m;
  CHECK(!m.set && !valid(m.pt()));
  CHECK(!m.put(0, 0) && !m.set);
  CHECK(!m.put(91, 0) && !m.put(NAN, 2));
  CHECK(m.put(28.5421, -81.3723) && m.set && m.lat_e6 == 28542100 && m.lon_e6 == -81372300);
  CHECK(valid(m.pt()) && fabs(m.pt().lat - 28.5421) < 1e-9);
  CHECK(!m.put(0, 0) && m.lat_e6 == 28542100);   // a bad value keeps the old mark
  m.clear();
  CHECK(!m.set && !valid(m.pt()));
}

static void testPins() {
  Pins p;
  CHECK(p.add(0, 0) == -1 && p.n == 0);
  CHECK(p.add(28.1, -81.1) == 0 && !strcmp(p.p[0].name, "Pin 1"));
  CHECK(p.add(28.2, -81.2) == 1 && !strcmp(p.p[1].name, "Pin 2"));
  for (int i = 0; i < 10; ++i) p.add(27 + i * 0.01, -81);
  CHECK(p.n == kPinMax);
  CHECK(!strcmp(p.p[kPinMax - 1].name, "Pin 12") && !strcmp(p.p[0].name, "Pin 5"));   // oldest dropped
  p.clear();
  CHECK(p.n == 0 && p.add(1, 1) == 0 && !strcmp(p.p[0].name, "Pin 1"));
}

static void testOverviewLine() {
  apex::Region r;
  CHECK(apex::parseRegion("overview|overview|World and USA overview|-180.000,-85.000,180.000,85.000|0|7|2118|7431234|2026-12-16", r));
  CHECK(r.level == apex::kLevelOther && !strcmp(r.id, "overview") && r.zmin == 0 && r.zmax == 7);
}

int main() {
  testPriority();
  testFit();
  testMark();
  testPins();
  testOverviewLine();
  printf("test_apex_v045: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
