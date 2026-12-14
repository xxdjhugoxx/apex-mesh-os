// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4 host tests: SD card layouts (ApexSdLayout.h), time zone rules and the
// GPS zone suggestion (ApexTime.h), the map catalog and size math (ApexCatalog.h), and a
// PMTiles file written by scripts/apex/maps/pmtiles_writer.py read back with the firmware's
// PMTiles reader.
// Build + run from the repo root (scripts/run-host-tests.sh does this):
//   g++ -std=c++17 -I src -I src/ui-touch -I web/third_party/miniz test/test_apex_v04.cpp \
//       src/ui-touch/PmTiles.cpp web/third_party/miniz/miniz_tinfl.c -o /tmp/t && /tmp/t
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <map>
#include <vector>

#include "ApexSdLayout.h"
#include "helpers/ApexTime.h"
#include "helpers/TimeZones.h"
#include "ApexCatalog.h"
#include "PmTiles.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---------------------------------------------------------------- SD layouts
using Disk = std::map<uint64_t, std::vector<uint8_t>>;
static std::vector<uint8_t>& sec(Disk& d, uint64_t lba) { auto& v = d[lba]; v.resize(512, 0); return v; }
static void put16(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put64(uint8_t* p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

// A FAT32 boot sector as mkfs.vfat / SD Card Formatter writes it.
static void fat32Vbr(Disk& d, uint64_t lba, uint32_t sectors, uint8_t spc) {
  auto& s = sec(d, lba);
  s[0] = 0xEB; s[1] = 0x58; s[2] = 0x90; memcpy(&s[3], "MSDOS5.0", 8);
  put16(&s[0x0B], 512); s[0x0D] = spc; put16(&s[0x0E], 32); s[0x10] = 2;
  put32(&s[0x20], sectors);
  const uint32_t clusters = sectors / spc;
  put32(&s[0x24], (clusters * 4 + 511) / 512);   // FAT size
  memcpy(&s[0x52], "FAT32   ", 8);
  s[510] = 0x55; s[511] = 0xAA;
}
static void fat16Vbr(Disk& d, uint64_t lba, uint32_t sectors, uint8_t spc) {
  auto& s = sec(d, lba);
  s[0] = 0xEB; s[1] = 0x3C; s[2] = 0x90;
  put16(&s[0x0B], 512); s[0x0D] = spc; put16(&s[0x0E], 1); s[0x10] = 2; put16(&s[0x11], 512);
  if (sectors < 65536) put16(&s[0x13], sectors); else put32(&s[0x20], sectors);
  put16(&s[0x16], (uint16_t)((sectors / spc * 2 + 511) / 512));
  memcpy(&s[0x36], "FAT16   ", 8);
  s[510] = 0x55; s[511] = 0xAA;
}
static void exfatVbr(Disk& d, uint64_t lba, uint64_t sectors, uint8_t spc_shift) {
  auto& s = sec(d, lba);
  s[0] = 0xEB; s[1] = 0x76; s[2] = 0x90; memcpy(&s[3], "EXFAT   ", 8);
  put64(&s[0x48], sectors);
  s[0x6C] = 9; s[0x6D] = spc_shift;
  s[510] = 0x55; s[511] = 0xAA;
}
static void mbrEntry(Disk& d, int i, uint8_t type, uint32_t lba, uint32_t n) {
  auto& s = sec(d, 0);
  uint8_t* e = &s[0x1BE + i * 16];
  e[4] = type; put32(e + 8, lba); put32(e + 12, n);
  s[510] = 0x55; s[511] = 0xAA;
}
static apex::sdlayout::Layout parseDisk(Disk& d) {
  return apex::sdlayout::parse([&](uint64_t lba, uint8_t* out) {
    auto it = d.find(lba);
    if (it == d.end()) { memset(out, 0, 512); return true; }
    memcpy(out, it->second.data(), 512);
    return true;
  });
}

static void testSdLayouts() {
  using namespace apex::sdlayout;
  const uint64_t GB16 = 31116288ull;   // sectors on a "16 GB" card (15.9 GB)
  {  // 1. superfloppy FAT32, 32 KB clusters (SD Card Formatter on a 16 GB card... with no MBR)
    Disk d; fat32Vbr(d, 0, (uint32_t)GB16, 64);
    Layout L = parseDisk(d);
    CHECK(L.scheme == kSuperfloppy); CHECK(L.readable()); CHECK(L.vol()->fs == kFat32);
    CHECK(L.vol()->cluster == 32768);
  }
  {  // 2. MBR, one FAT32 partition at 8192 (the usual factory layout), 32 KB clusters
    Disk d; mbrEntry(d, 0, 0x0C, 8192, (uint32_t)GB16 - 8192); fat32Vbr(d, 8192, (uint32_t)GB16 - 8192, 64);
    Layout L = parseDisk(d);
    CHECK(L.scheme == kMbr); CHECK(L.nparts == 1); CHECK(L.mounted == 0);
    CHECK(L.vol()->fs == kFat32); CHECK(L.vol()->cluster == 32768);
  }
  {  // 3. field report: Raspberry Pi layout, 512 MB FAT32 boot (4 KB clusters) + 15 GB Linux
    Disk d; mbrEntry(d, 0, 0x0C, 8192, 1048576); mbrEntry(d, 1, 0x83, 1056768, (uint32_t)GB16 - 1056768);
    fat32Vbr(d, 8192, 1048576, 8);
    Layout L = parseDisk(d);
    CHECK(L.scheme == kMbr); CHECK(L.nparts == 2); CHECK(L.mounted == 0);
    CHECK(L.vol()->cluster == 4096); CHECK(L.vol()->fs == kFat32);
    CHECK(L.parts[1].type == 0x83); CHECK(L.parts[1].fs == kFsNone);
    CHECK(wastesSpace(GB16 * 512, 1048576ull * 512));    // the "old partitions" warning shows
    CHECK(!wastesSpace(GB16 * 512, (GB16 - 8192) * 512)); // a whole-card volume does not warn
  }
  {  // 4. Linux FIRST, FAT second: FatFs mounts the first FAT partition, i.e. index 1
    Disk d; mbrEntry(d, 0, 0x83, 2048, 400000); mbrEntry(d, 1, 0x0B, 402048, 2000000);
    fat32Vbr(d, 402048, 2000000, 16);
    Layout L = parseDisk(d);
    CHECK(L.mounted == 1); CHECK(L.vol()->cluster == 8192);
  }
  {  // 5. exFAT partition (64 GB SDXC as shipped): mounted (this FatFs has exFAT), 128 KB clusters
    Disk d; mbrEntry(d, 0, 0x07, 32768, 124702720); exfatVbr(d, 32768, 124702720, 8);
    Layout L = parseDisk(d);
    CHECK(L.readable()); CHECK(L.vol()->fs == kExFat); CHECK(L.vol()->cluster == 131072);
  }
  {  // 6. exFAT superfloppy
    Disk d; exfatVbr(d, 0, 62333952, 6);
    Layout L = parseDisk(d);
    CHECK(L.scheme == kSuperfloppy); CHECK(L.vol()->fs == kExFat); CHECK(L.vol()->cluster == 32768);
  }
  {  // 7. GPT with one Basic Data FAT32 partition: found, never "mounted" (no GPT in FatFs)
    Disk d; mbrEntry(d, 0, 0xEE, 1, 0xFFFFFFFF);
    auto& h = sec(d, 1); memcpy(&h[0], "EFI PART", 8); put64(&h[72], 2); put32(&h[80], 128); put32(&h[84], 128);
    auto& e = sec(d, 2); e[0] = 0xA2; e[1] = 0xA0; put64(&e[32], 2048); put64(&e[40], GB16 - 34);
    fat32Vbr(d, 2048, (uint32_t)(GB16 - 2082), 64);
    Layout L = parseDisk(d);
    CHECK(L.scheme == kGpt); CHECK(L.nparts == 1); CHECK(!L.readable());
    CHECK(L.parts[0].fs == kFat32); CHECK(L.parts[0].cluster == 32768);
  }
  {  // 8. small FAT16 card (2 GB, 32 KB clusters)
    Disk d; mbrEntry(d, 0, 0x06, 249, 3858183); fat16Vbr(d, 249, 3858183, 64);
    Layout L = parseDisk(d);
    CHECK(L.readable()); CHECK(L.vol()->fs == kFat16); CHECK(L.vol()->cluster == 32768);
  }
  {  // 9. blank / unreadable card
    Disk d;
    Layout L = parseDisk(d);
    CHECK(L.scheme == kUnknown); CHECK(!L.readable());
  }
}

// ---------------------------------------------------------------- time zones
static int offsetMin(const char* tz, time_t t) {
  setenv("TZ", tz, 1); tzset();
  struct tm l, u; localtime_r(&t, &l); gmtime_r(&t, &u);
  int d = (l.tm_hour - u.tm_hour) * 60 + (l.tm_min - u.tm_min);
  const int dd = l.tm_yday - u.tm_yday;
  if (dd == 1 || dd < -1) d += 1440;
  if (dd == -1 || dd > 1) d -= 1440;
  return d;
}
static time_t utc(int Y, int M, int D, int h, int m) {
  struct tm t = {}; t.tm_year = Y - 1900; t.tm_mon = M - 1; t.tm_mday = D; t.tm_hour = h; t.tm_min = m;
  return timegm(&t);
}
static void localStr(const char* tz, time_t t, char* out, size_t cap) {
  setenv("TZ", tz, 1); tzset();
  struct tm l; localtime_r(&t, &l); strftime(out, cap, "%a %d %b %H:%M", &l);
}

static void testTime() {
  using namespace ApexTime;
  const char* ny = TimeZones::ZONES[3].posix;   // US Eastern
  CHECK(!strcmp(ny, "EST5EDT,M3.2.0,M11.1.0"));
  char tz[64];
  CHECK(compose(ny, kDstAuto, 0, tz, sizeof tz));
  CHECK(!strcmp(tz, "<EST>5<EDT>4,M3.2.0,M11.1.0"));
  // DST 2026: starts Sun 8 Mar 02:00 EST (07:00 UTC), ends Sun 1 Nov 02:00 EDT (06:00 UTC)
  CHECK(offsetMin(tz, utc(2026, 3, 8, 6, 59)) == -300);
  CHECK(offsetMin(tz, utc(2026, 3, 8, 7, 0)) == -240);
  CHECK(offsetMin(tz, utc(2026, 11, 1, 5, 59)) == -240);
  CHECK(offsetMin(tz, utc(2026, 11, 1, 6, 0)) == -300);
  // DST 2027: Sun 14 Mar and Sun 7 Nov
  CHECK(offsetMin(tz, utc(2027, 3, 14, 6, 59)) == -300);
  CHECK(offsetMin(tz, utc(2027, 3, 14, 7, 0)) == -240);
  CHECK(offsetMin(tz, utc(2027, 11, 7, 5, 59)) == -240);
  CHECK(offsetMin(tz, utc(2027, 11, 7, 6, 0)) == -300);
  // field report: 04:25 UTC Mon 14 Dec 2026 is 23:25 Sun 13 Dec in New York
  char s[32];
  localStr(tz, utc(2026, 12, 14, 4, 25), s, sizeof s);
  CHECK(!strcmp(s, "Sun 13 Dec 23:25"));
  localStr(TimeZones::ZONES[0].posix, utc(2026, 12, 14, 4, 25), s, sizeof s);   // the old CET default
  CHECK(!strcmp(s, "Mon 14 Dec 05:25"));
  // Phoenix: no DST, -7 all year, also in "Auto"
  const char* phx = TimeZones::ZONES[6].posix;
  CHECK(compose(phx, kDstAuto, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == -420);
  CHECK(offsetMin(tz, utc(2026, 7, 15, 12, 0)) == -420);
  // DST Off: New York stays on EST in July
  CHECK(compose(ny, kDstOff, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 7, 15, 12, 0)) == -300);
  // DST On: New York on EDT in January
  CHECK(compose(ny, kDstOn, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == -240);
  // +1 / -1 hour quick fix keeps the automatic switch
  CHECK(compose(ny, kDstAuto, 1, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == -240);
  CHECK(offsetMin(tz, utc(2026, 7, 15, 12, 0)) == -180);
  CHECK(compose(ny, kDstAuto, -1, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == -360);
  // Half-hour zones and quoted names survive
  CHECK(compose("IST-5:30", kDstAuto, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == 330);
  CHECK(compose("<-03>3", kDstAuto, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 1, 15, 12, 0)) == -180);
  CHECK(compose("NST3:30NDT,M3.2.0,M11.1.0", kDstAuto, 0, tz, sizeof tz));
  CHECK(offsetMin(tz, utc(2026, 7, 15, 12, 0)) == -150);
  // Every zone in the list composes in every mode
  for (int i = 0; i < TimeZones::ID_N; ++i) {
    if (!TimeZones::ZONES[i].posix) continue;
    for (int m = 0; m < 3; ++m) CHECK(compose(TimeZones::ZONES[i].posix, (DstMode)m, 0, tz, sizeof tz));
  }

  // GPS -> zone suggestion
  struct P { double lat, lon; uint8_t zone; const char* what; } pts[] = {
    {26.12, -80.14, kUSEastern, "Fort Lauderdale"}, {25.77, -80.19, kUSEastern, "Miami"},
    {40.71, -74.01, kUSEastern, "New York"}, {30.44, -84.28, kUSEastern, "Tallahassee"},
    {30.42, -87.22, kUSCentral, "Pensacola"}, {41.88, -87.63, kUSCentral, "Chicago"},
    {29.76, -95.37, kUSCentral, "Houston"}, {39.77, -86.16, kUSEastern, "Indianapolis"},
    {38.25, -85.76, kUSEastern, "Louisville"}, {36.16, -86.78, kUSCentral, "Nashville"},
    {35.05, -85.31, kUSEastern, "Chattanooga"}, {39.74, -104.99, kUSMountain, "Denver"},
    {33.45, -112.07, kUSArizona, "Phoenix"}, {34.05, -118.24, kUSPacific, "Los Angeles"},
    {36.17, -115.14, kUSPacific, "Las Vegas"}, {43.62, -116.2, kUSMountain, "Boise"},
    {47.61, -122.33, kUSPacific, "Seattle"}, {61.22, -149.9, kUSAlaska, "Anchorage"},
    {21.31, -157.86, kUSHawaii, "Honolulu"}, {43.65, -79.38, kUSEastern, "Toronto"},
    {19.43, -99.13, kMexicoCity, "Mexico City"}, {-23.55, -46.63, kBrazil, "Sao Paulo"},
    {51.51, -0.13, kUK, "London"}, {38.72, -9.14, kWET, "Lisbon"}, {52.52, 13.40, kCET, "Berlin"},
    {48.86, 2.35, kCET, "Paris"}, {37.98, 23.73, kEET, "Athens"}, {35.68, 139.69, kJapan, "Tokyo"},
    {-33.87, 151.21, kSydney, "Sydney"}, {28.61, 77.21, kIndia, "Delhi"},
  };
  for (const P& p : pts) {
    bool exact = false;
    const uint8_t z = suggest(p.lat, p.lon, &exact);
    if (z != p.zone) printf("  zone for %s: got %u (%s) want %u\n", p.what, z, TimeZones::label(z), p.zone);
    CHECK(z == p.zone); CHECK(exact);
  }
  bool exact = true;
  CHECK(suggest(-60.0, -150.0, &exact) == kUTC || !exact);   // open ocean: longitude fallback
  CHECK(!exact);
}

// ---------------------------------------------------------------- catalog
static void testCatalog() {
  using namespace apex;
  Region r;
  CHECK(parseRegion("fl-broward-county|county|Broward County, FL|-80.88,25.957,-80.031,26.335|8|16|16256|68570112|2026-12-14", r));
  CHECK(!strcmp(r.id, "fl-broward-county")); CHECK(r.level == kLevelCounty); CHECK(r.zmin == 8); CHECK(r.zmax == 16);
  CHECK(r.tiles == 16256); CHECK(r.bytes == 68570112ull); CHECK(!strcmp(r.built, "2026-12-14"));
  CHECK(contains(r, 26.12, -80.14)); CHECK(!contains(r, 25.77, -80.19));
  char line[256]; formatRegion(r, line, sizeof line);
  Region r2; CHECK(parseRegion(line, r2)); CHECK(!strcmp(r2.name, r.name)); CHECK(r2.bytes == r.bytes);
  CHECK(!parseRegion("../etc|county|x|-1,-1,1,1|8|16|1|1|d", r));        // unsafe id
  CHECK(!parseRegion("a|county|x|1,1,-1,-1|8|16|1|1|d", r));             // bad box
  CHECK(!parseRegion("a|county|x|-1,-1,1,1|16|8|1|1|d", r));             // zmin > zmax
  CHECK(!parseRegion("a|county|x|-1,-1,1,1|8|16|1|0|d", r));             // no bytes
  CHECK(!parseRegion("a|county|x|-1,-1,1,1|8|16|1|5", r));               // missing field
  CHECK(!parseRegion("", r));
  // size on the card: whole clusters, one file
  CHECK(regionOnCard(68570112ull, 32768) == (68570112ull + 32767) / 32768 * 32768 + 65536);
  CHECK(regionOnCard(100, 0) == 100);
  // the same region as 16256 loose tiles on 32 KB clusters: ~533 MB instead of ~69 MB
  CHECK(tilesOnCard(16256, 68570112ull, 32768) == 16256ull * 32768);
  // fits(): keeps max(64 MB, 2%) free
  const uint64_t GB = 1024ull * 1024 * 1024;
  CHECK(fits(1 * GB, 14 * GB, 15 * GB));
  CHECK(!fits(14 * GB, 14 * GB, 15 * GB));
  CHECK(!fits(200ull << 20, 250ull << 20, 504ull << 20));   // the field report's 504 MB volume, 250 MB free
  CHECK(fits(100ull << 20, 280ull << 20, 504ull << 20));
  CHECK(secondsLeft(50, 100, 60) == 60); CHECK(secondsLeft(0, 100, 60) == 0);
  // around me + zoom cap
  Region regs[4];
  CHECK(parseRegion("florida-state|state|Florida (state)|-87.64,24.39,-79.97,31.0|5|13|15740|100300000|2026-12-14", regs[0]));
  CHECK(parseRegion("fl-broward-county|county|Broward County, FL|-80.88,25.957,-80.031,26.335|8|16|16256|68570112|2026-12-14", regs[1]));
  CHECK(parseRegion("fl-fort-lauderdale-city|city|Fort Lauderdale, FL (15 mi)|-80.39,25.9,-79.9,26.34|8|17|40000|120000000|2026-12-14", regs[2]));
  CHECK(parseRegion("usa-country|country|USA (country overview)|-124.85,24.4,-66.88,49.4|3|10|20591|182900000|2026-12-14", regs[3]));
  int idx[4];
  const int k = aroundMe(regs, 4, 26.12, -80.14, idx, 4);
  CHECK(k == 4); CHECK(idx[0] == 2); CHECK(idx[1] == 1); CHECK(idx[2] == 0); CHECK(idx[3] == 3);
  CHECK(maxZoomAt(regs, 4, 26.12, -80.14) == 17);   // the city
  CHECK(maxZoomAt(regs, 4, 26.30, -80.80) == 16);   // Broward, outside the city
  CHECK(maxZoomAt(regs, 4, 28.54, -81.38) == 13);   // Orlando: only the state
  CHECK(maxZoomAt(regs, 4, 40.71, -74.01) == 10);   // New York: only the country overview
  CHECK(maxZoomAt(regs, 4, 51.5, -0.1) == 0);       // nothing installed there
}

// ---------------------------------------------------------------- PMTiles from the writer
static std::vector<uint8_t> g_file;
static bool fileRead(void*, uint64_t off, uint8_t* dst, size_t n) {
  if (off + n > g_file.size()) return false;
  memcpy(dst, g_file.data() + off, n);
  return true;
}
static void testPmTiles() {
  FILE* f = fopen("test/fixtures/apex_sample.pmtiles", "rb");
  CHECK(f != nullptr);
  if (!f) return;
  uint8_t b[4096]; size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) g_file.insert(g_file.end(), b, b + n);
  fclose(f);
  PmTiles::Header h{};
  CHECK(PmTiles::checkArchive(g_file.data(), g_file.size(), g_file.size(), h) == PmTiles::kCheckOk);
  CHECK(h.min_zoom == 10); CHECK(h.max_zoom == 12);
  CHECK(h.min_lon_e7 == -816000000); CHECK(h.max_lat_e7 == 265000000);
  CHECK(h.leaf_dirs_bytes > 0);   // the fixture forces leaf directories
  PmTiles::DirCache cache;
  int found = 0, right = 0;
  for (int z = 10; z <= 12; ++z) {
    const int s = 1 << (z - 10);
    for (int x = 280 * s; x < 280 * s + 4 * s; ++x)
      for (int y = 440 * s; y < 440 * s + 3 * s; ++y) {
        uint64_t off = 0; uint32_t len = 0;
        if (PmTiles::locateTile(h, fileRead, nullptr, cache, z, x, y, off, len) != PmTiles::kFound) continue;
        ++found;
        char want[32];
        const bool sea = z == 12 && y == 440 * s;
        snprintf(want, sizeof want, sea ? "SEA" : "T%d/%d/%d", z, x, y);
        if (len == strlen(want) && !memcmp(g_file.data() + off, want, len)) ++right;
      }
  }
  CHECK(found == 252); CHECK(right == 252);
  uint64_t off; uint32_t len;
  CHECK(PmTiles::locateTile(h, fileRead, nullptr, cache, 12, 0, 0, off, len) == PmTiles::kAbsent);
  CHECK(PmTiles::locateTile(h, fileRead, nullptr, cache, 13, 2240, 3520, off, len) == PmTiles::kAbsent);
}

int main() {
  testSdLayouts();
  testTime();
  testCatalog();
  testPmTiles();
  printf("test_apex_v04: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
