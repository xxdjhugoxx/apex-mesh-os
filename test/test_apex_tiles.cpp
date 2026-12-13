// SPDX-License-Identifier: MIT
//
// APEX Mesh OS: host test for the offline-map tile math (src/ui-touch/ApexTileMath.h):
// tile coordinates, pack tile counts (overlaps counted once), size estimates and the
// resumable walk the auto-sync uses.
//
//   c++ -std=c++17 -Wall -Wextra -I src test/test_apex_tiles.cpp -o /tmp/apextiles && /tmp/apextiles

#include <assert.h>
#include <stdio.h>
#include <set>
#include <tuple>

#include "ui-touch/ApexTileMath.h"

using namespace apex;

int main() {
  // Known tiles (OSM wiki examples): z0 is one tile; Miami at z10.
  assert(lonToTileX(0, 0) == 0 && latToTileY(0, 0) == 0);
  assert(lonToTileX(-180, 1) == 0 && lonToTileX(179.99, 1) == 1);
  assert(latToTileY(85.0, 1) == 0 && latToTileY(-85.0, 1) == 1);
  assert(lonToTileX(-80.19, 10) == 283);   // floor((-80.19+180)/360*1024) = 283
  assert(latToTileY(25.77, 10) == 436);    // Miami (checked against the Python formula)
  // clamping
  assert(latToTileY(89.9, 4) == 0 && latToTileY(-89.9, 4) == 15);
  assert(lonToTileX(200, 3) == 7);

  // One box: count = product of the ranges, zoom by zoom.
  const PackPart one[] = {{-81.0, 25.0, -80.0, 26.0, 8, 10}};
  uint64_t sum = 0;
  for (uint8_t z = 8; z <= 10; ++z) {
    const TileRange r = tileRange(one[0], z);
    assert(r.x1 >= r.x0 && r.y1 >= r.y0);
    assert(packCountZoom(one, 1, z) == rangeCount(r));
    sum += rangeCount(r);
  }
  assert(packCount(one, 1) == sum);
  assert(packCountZoom(one, 1, 7) == 0 && packCountZoom(one, 1, 11) == 0);

  // Two parts that overlap: the walk visits each tile exactly once, and packCount agrees.
  const PackPart two[] = {
      {-87.7, 24.4, -79.9, 31.0, 5, 9},    // "Florida" low zooms
      {-80.9, 25.1, -80.0, 27.0, 8, 11},   // "South Florida" overlaps at z8-9
  };
  std::set<std::tuple<int, uint32_t, uint32_t>> seen;
  PackCursor c;
  uint8_t z; uint32_t x, y;
  uint64_t walked = 0;
  while (packNext(two, 2, c, z, x, y)) {
    assert(seen.insert({z, x, y}).second);   // never twice
    ++walked;
  }
  assert(walked == packCount(two, 2));
  assert(!packNext(two, 2, c, z, x, y));      // stays finished

  // Resume: stop half way, copy the cursor (what prefs keep), continue: same total.
  {
    PackCursor a; uint64_t n = 0;
    std::set<std::tuple<int, uint32_t, uint32_t>> s2;
    while (n < walked / 2 && packNext(two, 2, a, z, x, y)) { s2.insert({z, x, y}); ++n; }
    PackCursor b = a;   // "reboot"
    while (packNext(two, 2, b, z, x, y)) { assert(s2.insert({z, x, y}).second); ++n; }
    assert(n == walked && s2 == seen);
  }

  // Size estimate: cluster slack rounds every tile up to a whole cluster.
  assert(onCardBytes(10, 9000, 0) == 90000);
  assert(onCardBytes(10, 9000, 32768) == 327680);
  assert(onCardBytes(3, 4096, 4096) == 12288);
  assert(onCardBytes(3, 4097, 4096) == 24576);
  assert(defaultTileBytes(16) > 0 && defaultTileBytes(25) == defaultTileBytes(20));

  // The default APEX pack (MAPS.md): South Florida z8-16 + Florida z5-11. Print the table.
  const PackPart sfl[] = {
      {-87.64, 24.39, -79.97, 31.00, 5, 11},   // Florida
      {-80.89, 25.13, -80.03, 26.97, 8, 16},   // Miami-Dade + Broward + Palm Beach
  };
  uint64_t tot = 0;
  for (uint8_t zz = 5; zz <= 16; ++zz) {
    const uint64_t n = packCountZoom(sfl, 2, zz);
    tot += n;
    printf("  z%-2u %9llu tiles\n", zz, (unsigned long long)n);
  }
  printf("  total %llu tiles\n", (unsigned long long)tot);
  assert(tot == packCount(sfl, 2));
  assert(tot > 50000 && tot < 150000);
  printf("test_apex_tiles: ok\n");
  return 0;
}
