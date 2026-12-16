// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.6 host tests: zoom cap + overzoom tile choice, the gray overview order,
// Locate zoom, the Locate / Follow / Re-center state machine, the brightness owner (dim, wake,
// restore), the chat privacy chip, and the map's centre priority again (never 0,0).
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define APEX_EXTRAS 1
#include "MapOverzoom.h"
#include "ApexUx.h"
#include "ApexMapView.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexux;

static void testZoomCap() {
  CHECK(zoomCap(13) == 19);          // inside Florida (z13 pack): to 19, enlarged
  CHECK(zoomCap(16) == 19);          // a county pack
  CHECK(zoomCap(7) == 7);            // only the overview here: stop at 7
  CHECK(zoomCap(0) == 19);           // nothing installed: no limit (the pattern shows)
  const uint32_t l13 = zoomLevels(13), l7 = zoomLevels(7);
  CHECK((l13 >> 19) & 1u);
  CHECK(!((l13 >> 20) & 1u));
  CHECK(!((l13 >> 2) & 1u));         // never below the UI's minimum (3)
  CHECK((l13 >> 3) & 1u);
  CHECK((l7 >> 7) & 1u);
  CHECK(!((l7 >> 8) & 1u));
  CHECK(pastDetail(14, 13) && pastDetail(19, 13));
  CHECK(!pastDetail(13, 13) && !pastDetail(6, 7) && !pastDetail(12, 0));
}

static void testOverzoom() {
  CHECK(MapOverzoom::kMaxDepth == 6);   // APEX: z13 -> z19
  // Florida z13 under z19: the ancestor six levels up is a z13 tile, allowed.
  MapOverzoom::Source s;
  CHECK(MapOverzoom::ancestor(19, 141000, 220000, 6, s));
  CHECK(s.z == 13 && s.side == 4);
  CHECK(overzoomSourceOk(19, 13));
  CHECK(overzoomSourceOk(14, 13));
  CHECK(overzoomSourceOk(7, 5));       // inside the overview's own levels: fine
  CHECK(!overzoomSourceOk(8, 7));      // past z7 never from the overview: the light pattern
  CHECK(!overzoomSourceOk(12, 7));
  CHECK(!overzoomSourceOk(13, 13));    // not itself
  CHECK(overzoomFirstDepth(19, 13) == 6);
  CHECK(overzoomFirstDepth(15, 13) == 2);
  CHECK(overzoomFirstDepth(10, 7) == 1);
  // A z13 tile cut into 4x4 squares and blown up 64x: 256 / 4 squares per side, each one pixel.
  static uint16_t tile[256 * 256], sq[16];
  for (int y = 0; y < 256; ++y) for (int x = 0; x < 256; ++x) tile[y * 256 + x] = (uint16_t)(x << 8 | y);
  CHECK(MapOverzoom::ancestor(19, (5 << 6) + 63, (9 << 6) + 1, 6, s));
  MapOverzoom::crop(tile, s, sq);
  MapOverzoom::upscale(sq, s.side, tile);
  CHECK(tile[0] == (uint16_t)(252 << 8 | 4));                    // (63*4, 1*4)
  CHECK(tile[255 * 256 + 255] == (uint16_t)(255 << 8 | 7));
}

static void testOverviewOrder() {
  CHECK(overviewFirst(5, false));       // a state's z5 tile spills over other states: the overview
  CHECK(!overviewFirst(6, true));       // entirely inside Florida: Florida's colour
  CHECK(!overviewFirst(8, false));      // past the overview's levels: the region (or the pattern)
  // Gray: no colour, light, and water/land still apart.
  const uint8_t land = overviewGray(0xF2, 0xEF, 0xE9), water = overviewGray(0xAA, 0xD3, 0xDF), road = overviewGray(0xE8, 0x92, 0xA2);
  CHECK(land > water && water > road);
  CHECK(overviewGray(0, 0, 0) == 92 && overviewGray(255, 255, 255) == 232);
}

static void testLocateZoom() {
  CHECK(locateZoom(kClose, 13) == 15);   // Florida z13: street level, 4x enlarged at most
  CHECK(locateZoom(kClose, 16) == 18);   // a county pack
  CHECK(locateZoom(kClose, 18) == 19);   // never past 19
  CHECK(locateZoom(kMedium, 13) == 14);
  CHECK(locateZoom(kMedium, 14) == 14);
  CHECK(locateZoom(kMedium, 16) == 15);
  CHECK(locateZoom(kFar, 13) == 11);
  CHECK(locateZoom(kFar, 16) == 11);
  CHECK(locateZoom(kClose, 7) == 7);     // only the overview there: never past it
  CHECK(locateZoom(kFar, 7) == 7);
  CHECK(locateZoom(kClose, 0) == 16);    // nothing installed: street level (the pattern shows)
  CHECK(!strcmp(locateZoomName(kClose), "Close") && !strcmp(locateZoomName(kFar), "Far"));
}

static void testFollow() {
  Follow f;
  CHECK(!f.on && !f.recenter);
  CHECK(!f.locate(false, false));        // nowhere to go
  CHECK(f.locate(true, true) && f.on && !f.recenter && !f.gray);
  CHECK(f.shouldMove(6.0) && !f.shouldMove(3.0));
  f.manual(true);                        // a drag
  CHECK(!f.on && f.recenter);
  CHECK(!f.shouldMove(500.0));           // follow off: the map never moves by itself
  CHECK(f.locate(true, true) && f.on && !f.recenter);   // Re-center
  f.manual(true);                        // a zoom by hand
  CHECK(!f.on && f.recenter);
  CHECK(f.locate(false, true) && !f.on && f.gray && !f.recenter);   // no fix: the mark, gray, no follow
  f.manual(false);
  CHECK(!f.recenter);                    // nothing to re-center on
  f.locate(true, true);
  f.fixLost();
  CHECK(!f.on && f.recenter);
}

static void testDim() {
  Dim d;                                  // Hugo: 100%, Auto-dim off
  CHECK(d.target(true, false, 0) == 100);
  CHECK(d.target(true, true, 0) == 100);          // the screensaver does not dim
  CHECK(d.target(true, false, 3600000u) == 100);  // an hour idle: still 100
  CHECK(d.target(false, false, 0) == 100);        // the wake comes back at 100
  d.autodim = true; d.after = kDim1m;
  CHECK(d.target(true, false, 59000u) == 100);
  CHECK(d.target(true, false, 60000u) == kIdleDimPct);
  CHECK(d.target(true, true, 0) == kSsaverDimPct);
  CHECK(d.target(false, true, 999999u) == 100);   // dark: the saved level, ready for the wake
  d.after = kDimNever;
  CHECK(d.target(true, false, 99999999u) == 100);
  d.user = 20; d.after = kDim30s;                 // already below the dim level: never brighter
  CHECK(d.target(true, false, 40000u) == 20 && d.target(true, true, 0) == 20);
  d.user = 0;
  CHECK(d.target(true, false, 0) == 5);           // a broken saved value never blacks the screen
  CHECK(dimAfterMs(kDim30s) == 30000u && dimAfterMs(kDim5m) == 300000u && dimAfterMs(kDimNever) == 0);
}

static void testChip() {
  CHECK(!strcmp(privacyChip(2).text, "Public") && privacyChip(2).warn);
  CHECK(strstr(privacyChip(2).help, "Anyone on the mesh can read this channel"));
  CHECK(!strcmp(privacyChip(1).text, "Private") && !privacyChip(1).warn);
  CHECK(!strcmp(privacyChip(0).text, "Private") && !privacyChip(0).warn);
  CHECK(!strcmp(privacyChip(3).text, "Hashtag") && privacyChip(3).warn);
  CHECK(!strcmp(privacyChip(99).text, "Public"));   // unknown: warn, never "Private"
  for (int s = 0; s < 4; ++s) CHECK(strlen(privacyChip(s).text) <= 8);   // a chip, not a banner
}

static void testGpsDetails() {
  CHECK(accuracyFt(10) == 8);       // HDOP 1.0 -> ~2.5 m -> 8 ft
  CHECK(accuracyFt(255) == 0 && accuracyFt(0) == 0);
  CHECK(!strcmp(compass8(0), "N") && !strcmp(compass8(90), "E") && !strcmp(compass8(359), "N") && !strcmp(compass8(225), "SW"));
}

// Centre priority again (0.4.5 rules, re-run with the 0.4.6 build): never 0,0.
static void testCentreNever00() {
  using namespace apexmap;
  const Box fl{-87.64, 24.39, -79.97, 31.0, 5, 13, false};
  const Pt none{false, 0, 0}, zero{true, 0, 0};
  View v = choose(zero, zero, zero, &fl, 1, 320, 240);
  CHECK(!(v.lat == 0 && v.lon == 0));
  CHECK(v.src == kRegion);
  v = choose(none, none, none, nullptr, 0, 320, 240);
  CHECK(v.src == kUsa && !(v.lat == 0 && v.lon == 0));
}

int main() {
  testZoomCap();
  testOverzoom();
  testOverviewOrder();
  testLocateZoom();
  testFollow();
  testDim();
  testChip();
  testGpsDetails();
  testCentreNever00();
  printf("test_apex_v046: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
