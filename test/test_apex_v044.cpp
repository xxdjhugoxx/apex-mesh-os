// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.4 host tests: SD error log ring (wraparound, NVS blob), the download's
// recovery state machine (truncate math, counts, when the user sees it), the Download
// card's countdown / "Retry now", and the "Around me" message without a position.
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "ApexSdLog.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexsdlog;

static Event ev(uint32_t i) { Event e{}; e.ms = i; snprintf(e.call, sizeof e.call, "c%u", (unsigned)i); e.err = 5; e.off_kb = i; return e; }

static void testRing() {
  Ring r;
  CHECK(r.size() == 0);
  r.push(ev(1)); r.push(ev(2));
  CHECK(r.size() == 2 && r.newest(0).ms == 2 && r.newest(1).ms == 1);
  for (uint32_t i = 3; i <= 25; ++i) r.push(ev(i));
  CHECK(r.size() == kMax);
  CHECK(r.newest(0).ms == 25);
  CHECK(r.newest(kMax - 1).ms == 6);          // 25 pushed, the oldest 5 dropped
  uint8_t blob[kBlobBytes + 8];
  CHECK(r.save(blob, sizeof blob) == kBlobBytes);
  CHECK(r.save(blob, kBlobBytes - 1) == 0);
  Ring q;
  CHECK(q.load(blob, kBlobBytes));
  CHECK(q.size() == kMax && q.newest(0).ms == 25 && q.newest(kMax - 1).ms == 6);
  CHECK(strcmp(q.newest(0).call, "c25") == 0);
  q.push(ev(26));
  CHECK(q.newest(0).ms == 26 && q.newest(kMax - 1).ms == 7);
  CHECK(!q.load(blob, kBlobBytes - 1));       // wrong length
  blob[0] = 9; CHECK(!q.load(blob, kBlobBytes));   // wrong version
  blob[0] = kBlobVersion; blob[1] = kMax + 1; CHECK(!q.load(blob, kBlobBytes));
  q.clear(); CHECK(q.size() == 0);
  char b[120];
  Event e = ev(1); e.ret = 0; e.put = 0; e.req = 8192; e.off_kb = 126976;
  line(e, 30, b, sizeof b);
  CHECK(strstr(b, "EIO") && strstr(b, "@126976KB") && strncmp(b, "30s ", 4) == 0);
  Event d{}; snprintf(d.call, sizeof d.call, "disk_write"); d.lba = 266240; d.req = 16; d.busy_ms = 740; d.status = 0;
  line(d, 7200, b, sizeof b);
  CHECK(strstr(b, "lba 266240") && strstr(b, "busy 740ms") && strncmp(b, "2h ", 3) == 0);
  line(d, UINT32_MAX, b, sizeof b);
  CHECK(strncmp(b, "-- ", 3) == 0);
  CHECK(strcmp(errnoName(5), "EIO") == 0);
}

static void testRecovery() {
  CHECK(truncateTo(0) == 0);
  CHECK(truncateTo(8191) == 0);
  CHECK(truncateTo(8192) == 8192);
  CHECK(truncateTo(129000000ull) == 129000000ull / 8192 * 8192);
  CHECK(truncateTo(129000000ull) % 8192 == 0);
  // Hugo's case: the same offset fails every time.
  Recovery r;
  const uint64_t off = 129000000ull;
  CHECK(r.onFail(off) == kResume);
  CHECK(r.onFail(off + 100) == kRemountResume);     // 2nd at the same 8 KB: remount first
  CHECK(r.onFail(off) == kQuarantineRestart);       // still there after a remount: bad spot
  CHECK(!r.userVisible());
  CHECK(r.onFail(5000000) == kResume);               // the fresh file fails elsewhere: plain resume
  CHECK(r.onFail(9000000) == kResume);               // 5th silent recovery
  CHECK(r.used() == 5 && !r.userVisible());
  CHECK(r.onFail(9100000) == kShowError);            // 6th: the user sees it
  CHECK(r.userVisible());
  r.reset();
  CHECK(r.used() == 0 && !r.userVisible());
  // Different offsets never remount.
  CHECK(r.onFail(1 << 20) == kResume);
  CHECK(r.onFail(3 << 20) == kResume);
  CHECK(r.onFail(5 << 20) == kResume);
  // Progress past the spot clears the "same place" count.
  r.reset();
  CHECK(r.onFail(off) == kResume);
  r.onProgress(off + 5 * kChunk);
  CHECK(r.onFail(off + 6 * kChunk) == kResume);
}

static void testUi() {
  DlUi u = dlUi(false, false, 0, 1000);
  CHECK(!u.retry_now && u.countdown_s == 0);
  u = dlUi(true, false, 13000, 1000);                 // error, retry due in 12 s
  CHECK(u.retry_now && u.countdown_s == 12);
  u = dlUi(true, false, 1500, 1000);
  CHECK(u.retry_now && u.countdown_s == 1);
  u = dlUi(true, false, 500, 1000);                   // due now: button, no countdown
  CHECK(u.retry_now && u.countdown_s == 0);
  u = dlUi(true, true, 13000, 1000);                  // paused after the error: still a button
  CHECK(u.retry_now && u.countdown_s == 0);
  u = dlUi(true, false, 0, 1000);                     // no retry scheduled: never error-without-action
  CHECK(u.retry_now);
  u = dlUi(true, false, 0xFFFFF000u, 0xFFFFE000u);     // millis wrap
  CHECK(u.countdown_s == 5);
  CHECK(strstr(aroundMeNoPosText(), "GPS fix") && strstr(aroundMeNoPosText(), "long-press"));
}

int main() {
  testRing();
  testRecovery();
  testUi();
  printf("%s: %d passed, %d failed\n", __FILE__, g_pass, g_fail);
  return g_fail ? 1 : 0;
}
