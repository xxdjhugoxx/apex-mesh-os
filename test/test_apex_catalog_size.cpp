// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8 (B22): the live catalog.txt (142 regions + 142 #sha256 lines, 27.7 KB on
// 2026-12-17) and a synthetic one 3x bigger, read in every block size the network can deliver.
// 0.4.7 kept 128 regions at most and stalled on "Asking the map server...".
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#define APEX_EXTRAS 1
#include "ApexCatalog.h"
#include "ApexCatalogLimits.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::string slurp(const char* path) {
  FILE* f = fopen(path, "rb"); if (!f) return "";
  std::string s; char b[4096]; size_t k;
  while ((k = fread(b, 1, sizeof b, f)) > 0) s.append(b, k);
  fclose(f); return s;
}
static int countRegions(const std::string& s) {
  int n = 0; size_t a = 0;
  while (a < s.size()) {
    size_t e = s.find('\n', a); if (e == std::string::npos) e = s.size();
    if (e > a && s[a] != '#') ++n;
    a = e + 1;
  }
  return n;
}
static void readIn(const std::string& s, size_t block, apex::CatalogReader& r, std::vector<apex::Region>& v) {
  v.assign(apex::kCatalogMax, apex::Region{});
  r.begin(v.data(), apex::kCatalogMax);
  for (size_t o = 0; o < s.size(); o += block) r.feed(s.data() + o, std::min(block, s.size() - o));
  r.finish();
}

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "test/fixtures/apex/catalog-2026-12-17.txt";
  const std::string live = slurp(path);
  CHECK(live.size() > 20000);
  const int want = countRegions(live);
  CHECK(want == 142);
  std::vector<apex::Region> v;
  apex::CatalogReader r;
  const size_t blocks[] = {1, 7, 64, 512, 1460, 4096, 100000};
  for (size_t b : blocks) {
    readIn(live, b, r, v);
    CHECK(r.n == want);
    CHECK(r.dropped == 0);
    CHECK(r.bad == 0);
    CHECK(r.bytes == live.size());
  }
  int lv[5] = {};
  for (int i = 0; i < r.n; ++i) ++lv[v[i].level];
  CHECK(lv[apex::kLevelCity] == 23 && lv[apex::kLevelCounty] == 67 && lv[apex::kLevelState] == 51);
  bool fl = false; for (int i = 0; i < r.n; ++i) if (!strcmp(v[i].id, "florida-state")) fl = true;
  CHECK(fl);
  // CRLF line ends, a long junk line, a line with no newline at the end.
  std::string crlf; for (char c : live) { if (c == '\n') crlf += "\r\n"; else crlf += c; }
  readIn(crlf + std::string(400, 'x') + "\nwyoming-x|state|W|-111,41,-104,45|5|13|1|2|2026-12-17", 512, r, v);
  CHECK(r.n == want + 1 && r.bad == 1);
  // 3x headroom: 426 regions (ids made unique) still fit the device limit.
  std::string big;
  for (int k = 0; k < 3; ++k) {
    size_t a = 0;
    while (a < live.size()) {
      size_t e = live.find('\n', a); if (e == std::string::npos) e = live.size();
      std::string l = live.substr(a, e - a);
      if (!l.empty() && l[0] != '#') l = "x" + std::to_string(k) + l;
      big += l + "\n"; a = e + 1;
    }
  }
  CHECK(big.size() > 80000);
  readIn(big, 1460, r, v);
  CHECK(r.n == 3 * want && r.dropped == 0 && r.bad == 0);
  CHECK(3 * want <= apex::kCatalogMax);
  // Past the limit: counted, never written past the array.
  std::vector<apex::Region> small(10);
  apex::CatalogReader r2; r2.begin(small.data(), 10);
  r2.feed(live.data(), live.size()); r2.finish();
  CHECK(r2.n == 10 && r2.dropped == want - 10);
  printf("test_apex_catalog_size: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
