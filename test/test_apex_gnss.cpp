// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.7 host tests: receiver identification (MON-VER, $GPTXT), the commands APEX
// may send per chip (and that nothing forbidden is ever built), DMS / MGRS, L1 frequencies.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>

#include "ApexGnss.h"
#include "ApexGnssRx.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexgnss;

static size_t monver(uint8_t* p, const char* sw, const char* hw, const char* const* ext, int n) {
  memset(p, 0, 40 + 30 * n);
  memcpy(p, sw, strlen(sw));
  memcpy(p + 30, hw, strlen(hw));
  for (int i = 0; i < n; ++i) memcpy(p + 40 + 30 * i, ext[i], strlen(ext[i]));
  return 40 + 30 * n;
}

static void testIdent() {
  uint8_t p[40 + 30 * 6];
  Ident id;
  // GT-U7 / NEO-7M: "1.00 (59842)", hw 00070000, no MOD= extension.
  const char* e7[] = { "PROTVER 14.00", "GPS;SBAS;GLO;QZSS" };
  CHECK(parseMonVer(p, monver(p, "1.00 (59842)", "00070000", e7, 2), id));
  CHECK(id.chip == kUblox7 && !strcmp(chipName(id.chip), "u-blox 7") && !strcmp(id.fw, "1.00 (59842)") && !id.model[0]);
  id = Ident{};
  const char* e6[] = { "7.03 (45969)" };
  CHECK(parseMonVer(p, monver(p, "7.03 (45969)", "00040007", e6, 1), id) && id.chip == kUblox6);
  id = Ident{};
  const char* e8[] = { "ROM BASE 3.01 (107888)", "FWVER=SPG 3.01", "PROTVER=18.00", "MOD=NEO-M8N" };
  CHECK(parseMonVer(p, monver(p, "ROM CORE 3.01 (107888)", "00080000", e8, 4), id));
  CHECK(id.chip == kUblox8 && !strcmp(id.model, "NEO-M8N") && !strcmp(id.fw, "SPG 3.01"));
  id = Ident{};
  const char* e10[] = { "ROM BASE 0x118B2060", "FWVER=SPG 5.10", "PROTVER=34.10", "MOD=MAX-M10S", "GPS;GLO;GAL;BDS", "SBAS;QZSS" };
  CHECK(parseMonVer(p, monver(p, "ROM SPG 5.10 (7b202e)", "000A0000", e10, 6), id));
  CHECK(id.chip == kUbloxM10 && !strcmp(id.model, "MAX-M10S") && mayStandby(id.chip));
  id = Ident{};
  CHECK(!parseMonVer(p, monver(p, "x", "12345678", e7, 0), id) && id.chip == kUnknown);
  CHECK(!parseMonVer(p, 20, id));
  // L76K (CASIC): $GPTXT with SW=URANUS.
  id = Ident{};
  CHECK(parseTxt("$GPTXT,01,01,02,SW=URANUS5,V5.3.0.0*1D", id) && id.chip == kQuectelL76K && !strcmp(id.fw, "URANUS5,V5.3.0.0"));
  id = Ident{};
  CHECK(!parseTxt("$GPTXT,01,01,02,ANTSTATUS=OK*3B", id) && id.chip == kUnknown);
  CHECK(!parseTxt("$GPGGA,1", id));
  // Talker IDs, PRNs, L1.
  CHECK(talkerSys("$GPGSV,3") == kGps && talkerSys("$GLGSV") == kGlonass && talkerSys("$GAGSV") == kGalileo);
  CHECK(talkerSys("$GBGSV") == kBeidou && talkerSys("$BDGSV") == kBeidou && talkerSys("$GNGGA") == -1);
  CHECK(prnSys(7) == kGps && prnSys(46) == kSbas && prnSys(70) == kGlonass && prnSys(305) == kGalileo);
  CHECK(l1MHz(kGps) == 1575.42 && l1MHz(kGalileo) == 1575.42 && l1MHz(kBeidou) == 1561.098 && l1MHz(kGlonass) == 1602.0);
}

static void testCommands() {
  uint8_t f[64];
  // MON-VER poll: the textbook bytes.
  size_t n = monVerPoll(f, sizeof f);
  const uint8_t kPoll[] = { 0xB5, 0x62, 0x0A, 0x04, 0x00, 0x00, 0x0E, 0x34 };
  CHECK(n == 8 && !memcmp(f, kPoll, 8) && ubxChecksumOk(f, n) && !isForbiddenUbx(f, n));
  // Cold restart = CFG-RST navBbrMask FFFF, resetMode 02 (GNSS only): B5 62 06 04 04 00 FF FF 02 00 0E 61.
  n = ubxRestart(kCold, f, sizeof f);
  const uint8_t kColdBytes[] = { 0xB5, 0x62, 0x06, 0x04, 0x04, 0x00, 0xFF, 0xFF, 0x02, 0x00, 0x0E, 0x61 };
  CHECK(n == 12 && !memcmp(f, kColdBytes, 12) && ubxChecksumOk(f, n) && !isForbiddenUbx(f, n));
  n = ubxRestart(kHot, f, sizeof f);
  CHECK(n == 12 && f[6] == 0 && f[7] == 0 && f[8] == 0x02 && ubxChecksumOk(f, n));
  n = ubxRestart(kWarm, f, sizeof f);
  CHECK(n == 12 && f[6] == 1 && f[7] == 0 && ubxChecksumOk(f, n));
  // The forbidden kinds are recognised.
  const uint8_t save[] = { 0xB5, 0x62, 0x06, 0x09, 0x0D, 0x00, 0,0,0,0, 0xFF,0xFF,0,0, 0,0,0,0, 0x17, 0x31, 0xBF };
  CHECK(isForbiddenUbx(save, sizeof save));
  uint8_t hw[12];
  const uint8_t hwpl[4] = { 0xFF, 0xFF, 0x00, 0x00 };   // hardware reset (watchdog)
  ubxFrame(0x06, 0x04, hwpl, 4, hw, sizeof hw);
  CHECK(isForbiddenUbx(hw, 12));
  const uint8_t valset_flash[] = { 0xB5, 0x62, 0x06, 0x8A, 0x09, 0x00, 0x00, 0x04, 0, 0, 0x01, 0x00, 0x21, 0x30, 0x01 };
  CHECK(isForbiddenUbx(valset_flash, sizeof valset_flash));
  CHECK(!ubxFrame(0x06, 0x04, hwpl, 4, f, 8));   // does not fit: nothing built
  // CASIC: checksums as the L76K expects them.
  char s[32];
  CHECK(casicVersionQuery(s, sizeof s) && !strcmp(s, "$PCAS06,0*1B\r\n"));
  CHECK(casicRestart(kCold, s, sizeof s) && !strcmp(s, "$PCAS10,2*1E\r\n"));
  CHECK(casicRestart(kHot, s, sizeof s) && !strcmp(s, "$PCAS10,0*1C\r\n"));
  // Who may get what.
  CHECK(canRestart(kUblox7) && canRestart(kUbloxM10) && canRestart(kQuectelL76K));
  CHECK(!canRestart(kUnknown) && !canRestart(kNmeaOnly) && !canRestart(kUbloxF9));
  CHECK(!mayStandby(kUblox7) && !mayStandby(kUblox6) && !mayStandby(kUblox8) && !mayStandby(kQuectelL76K));
}

static void testFormats() {
  char b[64];
  fmtDecimal(28.5383, -81.3792, b, sizeof b);
  CHECK(!strcmp(b, "28.538300, -81.379200"));
  fmtDms(28.5383, -81.3792, b, sizeof b);
  CHECK(!strcmp(b, "28\xC2\xB0" "32'17.9\"N 81\xC2\xB0" "22'45.1\"W"));
  fmtDms(-33.8688, 151.2093, b, sizeof b);
  CHECK(strstr(b, "S ") && strstr(b, "E"));
  // MGRS: Washington Monument (38.8895 N, 77.0353 W) = 18S UJ 23483 06479 (published: 18S UJ 2348 0647).
  CHECK(fmtMgrs(38.8895, -77.0353, b, sizeof b));
  CHECK(!strncmp(b, "18S UJ ", 7));
  CHECK(labs(atol(b + 7) - 23483) < 15 && labs(atol(b + 13) - 6479) < 15);
  // Downtown Orlando: zone 17, band R.
  CHECK(fmtMgrs(28.5383, -81.3792, b, sizeof b) && !strncmp(b, "17R ", 4));
  // Sydney Opera House (33.8568 S, 151.2153 E) = 56H LH 34868 51163 (approx).
  CHECK(fmtMgrs(-33.8568, 151.2153, b, sizeof b) && !strncmp(b, "56H LH ", 7));
  CHECK(!fmtMgrs(85.0, 10.0, b, sizeof b) && !b[0]);
  CHECK(startKind(0, false) == kStartCold && startKind(600, true) == kStartHot && startKind(7200, true) == kStartWarm);
  CHECK(startKind(90000, true) == kStartCold && !strcmp(startName(kStartWarm), "warm"));
}

static void feedStr(Rx& r, const char* s, uint32_t now) { for (const char* q = s; *q; ++q) r.feedByte((uint8_t)*q); r.feedSentence(s, now); }
static void testRx() {
  static Rx r;
  r.clear();
  // A MON-VER answer from a GT-U7 inside the NMEA stream, byte by byte, with noise around it.
  uint8_t pl[40 + 60];
  const char* e7[] = { "PROTVER 14.00", "GPS;SBAS;GLO;QZSS" };
  const size_t pn = monver(pl, "1.00 (59842)", "00070000", e7, 2);
  uint8_t fr[128];
  const size_t fn = ubxFrame(0x0A, 0x04, pl, (uint16_t)pn, fr, sizeof fr);
  r.feedByte(0xB5); r.feedByte('$');   // a false start
  for (size_t i = 0; i < fn; ++i) r.feedByte(fr[i]);
  CHECK(r.ubx_answered && r.id.chip == kUblox7);
  char nm[64];
  r.name(nm, sizeof nm, true);
  CHECK(!strcmp(nm, "u-blox 7 (external GT-U7 / NEO-7M)"));
  // A frame with a bad checksum changes nothing.
  Rx r2; fr[fn - 1] ^= 0xFF; for (size_t i = 0; i < fn; ++i) r2.feedByte(fr[i]);
  CHECK(!r2.ubx_answered && r2.id.chip == kUnknown);
  // GSV + GSA: 4 GPS in view, 3 used, 3D, DOPs.
  feedStr(r, "$GPGSV,1,1,04,05,62,045,38,13,40,300,31,15,12,120,22,46,35,200,30*70", 1000);
  feedStr(r, "$GPGSA,A,3,05,13,15,,,,,,,,,,2.1,1.2,1.7*30", 1100);
  CHECK(r.fix_mode == 3 && r.pdop10 == 21 && r.hdop10 == 12 && r.vdop10 == 17);
  CHECK(r.inView(1200) == 4 && r.used(1200) == 3 && r.inView(1200, kSbas) == 1 && r.used(1200, kGps) == 3);
  int i05 = -1; for (int i = 0; i < r.nsat; ++i) if (r.sat[i].prn == 5) i05 = i;
  CHECK(i05 >= 0 && r.sat[i05].elev == 62 && r.sat[i05].az == 45 && r.sat[i05].cn0 == 38 && r.sat[i05].used);
  // GLONASS from the GL talker; then everything goes stale.
  feedStr(r, "$GLGSV,1,1,01,70,20,090,25*5A", 1300);
  CHECK(r.inView(1400, kGlonass) == 1 && (r.talkers & (1 << kGlonass)));
  CHECK(r.inView(1300 + Rx::kStaleMs + 1) == 0);
  // Last lines, oldest first; rate.
  for (int k = 0; k < 7; ++k) { char l[32]; snprintf(l, sizeof l, "$GPRMC,%d*00", k); r.feedSentence(l, 5000 + k * 100); }
  CHECK(r.lineCount() == 5 && !strcmp(r.line(0), "$GPRMC,2*00") && !strcmp(r.line(4), "$GPRMC,6*00"));
  r.feedSentence("$GPRMC,x*00", 6100);
  CHECK(r.rate == 7);
  // TTFF.
  r.noteStart(10000); r.noteFix(52000); r.noteFix(60000);
  CHECK(r.ttff_ms == 42000);
  // L76K by $GPTXT when no UBX answered.
  Rx r3; feedStr(r3, "$GPTXT,01,01,02,SW=URANUS5,V5.3.0.0*1D", 1);
  r3.name(nm, sizeof nm, false);
  CHECK(r3.id.chip == kQuectelL76K && !strcmp(nm, "Quectel L76K"));
  Rx r4; feedStr(r4, "$GPGGA,1*00", 1); r4.name(nm, sizeof nm, false);
  CHECK(!strcmp(nm, "NMEA receiver"));
}

int main() {
  testRx();
  testIdent();
  testCommands();
  testFormats();
  printf("test_apex_gnss: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
