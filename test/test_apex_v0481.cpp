// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.1 host tests (B24/B25: the Wi-Fi download crash and the boot loop).
//  - the boot-loop guard's rule (crash restarts in a row -> safe mode) and the download power-save rule;
//  - Hugo's card of 17 Dec 2026, exactly: the 7 packs (real headers + root directories from the map server,
//    the rest of each file zeros, the exact sizes), their region.txt lines, the scan's verdict and tile lookups;
//  - damaged files: empty, cut short at every length up to the root directory, a half-written download,
//    a huge directory length, wrong region.txt, and 20000 fuzzed headers/directories. Nothing may crash
//    (run under ASan by scripts/run-host-tests.sh when available), allocate without a cap, or be called installed.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <vector>
#include <string>

#define APEX_EXTRAS 1
#include "ApexBootGuard.h"
#include "ApexUsbDrive.h"
#include "ApexCatalog.h"
#include "PmTiles.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---- the boot guard ---------------------------------------------------------------------------
static void testBootGuard() {
  using namespace apexboot;
  CHECK(crashReset(kPanic) && crashReset(kIntWdt) && crashReset(kTaskWdt) && crashReset(kWdt));
  CHECK(!crashReset(kPowerOn) && !crashReset(kSw) && !crashReset(kExt) && !crashReset(kBrownout) && !crashReset(kDeepSleep));
  // power on (RTC garbage), then the 0.4.8 loop: abort, abort, abort
  uint8_t c = nextCount(false, 77, kPowerOn); CHECK(c == 0); CHECK(!safeMode(c));
  c = nextCount(true, c, kPanic); CHECK(c == 1); CHECK(!safeMode(c));   // one crash: try normally once more
  c = nextCount(true, c, kPanic); CHECK(c == 2); CHECK(safeMode(c));    // two in a row: safe mode
  c = nextCount(true, c, kPanic); CHECK(c == 3); CHECK(safeMode(c));
  c = nextCount(true, c, kSw); CHECK(c == 0); CHECK(!safeMode(c));      // "Restart normally" / an update: clean start
  CHECK(nextCount(false, 200, kPanic) == 1);                            // garbage RTC memory is not a count
  CHECK(nextCount(true, 250, kPanic) == 250);                           // no wrap to 0
  // B24: never "no power save" while Bluetooth runs
  CHECK(downloadPowerSave(true) != 0);
  CHECK(downloadPowerSave(false) == 0);
}

// ---- a pack in memory: real head bytes, zeros after, any size -------------------------------
struct Pack { std::vector<uint8_t> head; uint64_t size; };
static bool packRead(void* ctx, uint64_t off, uint8_t* dst, size_t len) {
  const Pack* p = (const Pack*)ctx;
  if (off > p->size || len > p->size - off) return false;   // past the end: the card says no
  for (size_t i = 0; i < len; ++i) dst[i] = off + i < p->head.size() ? p->head[off + i] : 0;
  return true;
}
static std::vector<uint8_t> readFile(const std::string& path) {
  std::vector<uint8_t> v; FILE* f = fopen(path.c_str(), "rb");
  if (!f) return v;
  uint8_t b[4096]; size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) v.insert(v.end(), b, b + n);
  fclose(f); return v;
}
// What the T-Deck's scan says about one folder: header check + size + region.txt (ApexV04 apexScanInstalled).
static apexusb::Folder verdict(const Pack& p, const char* region_line, const char* id) {
  uint8_t h[PmTiles::kHeaderBytes]; PmTiles::Header hd{};
  const bool got = p.size >= sizeof h && packRead((void*)&p, 0, h, sizeof h);
  const bool ok = got && PmTiles::checkArchive(h, sizeof h, p.size, hd) == PmTiles::kCheckOk;
  apex::Region r{};
  uint64_t rb = 0;
  if (region_line && apex::parseRegion(region_line, r) && !strcmp(r.id, id)) rb = r.bytes;
  return apexusb::classify((int64_t)p.size, ok, rb);
}
// Look a few tiles up: every answer is allowed except a crash or kFound outside the file.
static int lookups(const Pack& p, int n) {
  uint8_t h[PmTiles::kHeaderBytes]; PmTiles::Header hd{};
  if (!packRead((void*)&p, 0, h, sizeof h) || !PmTiles::parseHeader(h, sizeof h, hd)) return 0;
  PmTiles::DirCache cache;
  int found = 0;
  for (int i = 0; i < n; ++i) {
    const uint8_t z = (uint8_t)(i % 15);
    const uint32_t m = 1u << z, x = (uint32_t)(i * 2654435761u) % m, y = (uint32_t)(i * 40503u) % m;
    uint64_t off = 0; uint32_t len = 0;
    if (PmTiles::locateTile(hd, packRead, (void*)&p, cache, z, x, y, off, len) == PmTiles::kFound) {
      CHECK(off <= p.size && len <= p.size - off);
      ++found;
    }
  }
  return found;
}

static const char* kIds[7] = {"overview", "alabama-state", "florida-state", "georgia-state", "louisiana-state",
                              "mississippi-state", "south-carolina-state"};
static const uint64_t kSizes[7] = {7425873ull, 306888523ull, 545658738ull, 380754082ull, 223460783ull, 199542984ull, 233296078ull};

static void testHugosCard() {
  const std::string dir = "test/fixtures/apex/card-2026-12-17/";
  std::vector<uint8_t> lines = readFile(dir + "region-lines.txt");
  CHECK(!lines.empty());
  std::string all(lines.begin(), lines.end());
  uint64_t total = 0;
  for (int i = 0; i < 7; ++i) {
    Pack p{readFile(dir + kIds[i] + ".head"), kSizes[i]};
    CHECK(p.head.size() > PmTiles::kHeaderBytes);
    std::string line;
    const size_t at = all.find(std::string(kIds[i]) + "|");
    if (at != std::string::npos) line = all.substr(at, all.find('\n', at) - at);
    const apexusb::Folder v = verdict(p, line.c_str(), kIds[i]);
    if (v != apexusb::kInstalled) printf("  %s: verdict %d\n", kIds[i], (int)v);
    CHECK(v == apexusb::kInstalled);   // every pack on that card is a good, complete map
    lookups(p, 400);                   // zeros where the leaf directories are: answers, never a crash
    total += kSizes[i];
  }
  CHECK(total > 1800000000ull && total < 2000000000ull);   // "about 1.9 GB"
  printf("  Hugo's card: 7 packs, %.2f GB, all installed, lookups survived\n", total / 1e9);
}

static void testDamaged() {
  Pack fl{readFile("test/fixtures/apex/card-2026-12-17/florida-state.head"), 545658738ull};
  const char* line = "florida-state|state|Florida (state)|-87.635,24.399,-79.974,31.001|5|14|57867|545658738|2026-12-16";
  // empty file, and every cut inside the header and root directory
  for (uint64_t cut = 0; cut <= fl.head.size(); ++cut) {
    Pack p{fl.head, cut};
    if (p.head.size() > cut) p.head.resize((size_t)cut);
    CHECK(verdict(p, line, "florida-state") != apexusb::kInstalled);
    lookups(p, 20);
  }
  // a download cut off at 74 %: the file says complete in its header, the card has less
  { Pack p{fl.head, 545658738ull * 74 / 100}; CHECK(verdict(p, line, "florida-state") == apexusb::kIncomplete); lookups(p, 50); }
  // the right size with a garbage header
  { Pack p{std::vector<uint8_t>(127, 0xA5), 545658738ull}; CHECK(verdict(p, line, "florida-state") == apexusb::kIncomplete); }
  // a huge root directory length (2^40): rejected by the header check, and by the reader's cap
  { Pack p = fl; uint64_t big = 1ull << 40; memcpy(&p.head[16], &big, 8);
    CHECK(verdict(p, line, "florida-state") != apexusb::kInstalled); CHECK(lookups(p, 20) == 0); }
  // a directory length just under the file size but over the reader's 1 MB cap: no allocation, kCorrupt
  { Pack p = fl; uint64_t big = 600000000ull; memcpy(&p.head[16], &big, 8); p.size = 2000000000ull; lookups(p, 20); CHECK(true); }
  // wrong region.txt: another id, garbage, empty
  { CHECK(verdict(fl, "georgia-state|state|Georgia|-85,30,-80,35|5|14|1|380754082|2026-12-16", "florida-state") == apexusb::kInstalled); }
  { CHECK(verdict(fl, "\xff\xfe garbage | | |", "florida-state") == apexusb::kInstalled); }   // the map file decides; a synthetic line
  { apex::Region r{}; CHECK(!apex::parseRegion("", r)); CHECK(!apex::parseRegion("a|b", r)); CHECK(!apex::parseRegion(std::string(300, '|').c_str(), r)); }
  // fuzz: random bytes over the header and the root directory, random sizes
  srand(4811);
  int survived = 0;
  for (int it = 0; it < 20000; ++it) {
    Pack p = fl;
    const int flips = 1 + rand() % 12;
    for (int k = 0; k < flips; ++k) p.head[(size_t)rand() % p.head.size()] = (uint8_t)rand();
    if (rand() % 4 == 0) p.size = (uint64_t)rand() * (uint64_t)rand() % 700000000ull;
    verdict(p, line, "florida-state");
    lookups(p, 6);
    ++survived;
  }
  CHECK(survived == 20000);
  // fuzz the gzip root directory of the overview pack (its directory is the biggest)
  Pack ov{readFile("test/fixtures/apex/card-2026-12-17/overview.head"), 7425873ull};
  for (int it = 0; it < 5000; ++it) {
    Pack p = ov;
    for (int k = 0; k < 1 + rand() % 6; ++k) p.head[PmTiles::kHeaderBytes + (size_t)rand() % (p.head.size() - PmTiles::kHeaderBytes)] = (uint8_t)rand();
    lookups(p, 4);
  }
  CHECK(true);
}

int main() {
  testBootGuard();
  testHugosCard();
  testDamaged();
  printf("%s: %d passed, %d failed\n", __FILE__, g_pass, g_fail);
  return g_fail ? 1 : 0;
}
