// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.3 host tests: SD write error classification (full vs write error),
// resume offsets, retry backoff, aligned chunking, the format confirmation gate, and
// the last-fix / manual position rules (never shared as a GPS fix).
#include <stdio.h>
#include <string.h>

#include "ApexSdWrite.h"
#include "ApexGpsState.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static void testClassify() {
  using namespace apexsd;
  const uint64_t GB = 1000ull * 1000 * 1000;
  // Hugo's case: 15 GB free, 85 MB still to come, the write failed with EIO -> NOT "full".
  CHECK(classify(EIO, 15 * GB, 85ull * 1000 * 1000, true) == kWriteErr);
  CHECK(strcmp(message(kWriteErr), "SD card write error - tap Retry") == 0);
  // ENOSPC from vfs_fat on a card with room is still a write error (the free count decides).
  CHECK(classify(ENOSPC, 15 * GB, 1000, true) == kWriteErr);
  // Really full: free < need.
  CHECK(classify(EIO, 10ull * 1000 * 1000, 85ull * 1000 * 1000, true) == kFull);
  CHECK(classify(ENOSPC, 1000, 1000, true) == kFull);           // slack: needs one more cluster
  CHECK(classify(ENOSPC, kUnknown, 1000, true) == kFull);       // free unknown: trust ENOSPC
  CHECK(classify(EIO, kUnknown, 1000, true) == kWriteErr);
  CHECK(classify(ETIMEDOUT, 15 * GB, 1000, true) == kBusy);
  CHECK(classify(EIO, 15 * GB, 1000, false) == kCardGone);
  CHECK(classify(ENODEV, 15 * GB, 1000, true) == kCardGone);
  CHECK(strstr(message(kFull), "full") != nullptr);
  CHECK(strstr(message(kWriteErr), "full") == nullptr);
  CHECK(strstr(message(kBusy), "full") == nullptr);
  CHECK(strstr(message(kCardGone), "full") == nullptr);
}

static void testRetry() {
  using namespace apexsd;
  CHECK(retryDelayMs(0) == 0);
  CHECK(retryDelayMs(1) == 5000);
  CHECK(retryDelayMs(2) == 15000);
  CHECK(retryDelayMs(3) == 45000);
  CHECK(retryDelayMs(4) == 0);              // after 3: the user taps Retry
  CHECK(autoRetry(kWriteErr, 1));
  CHECK(autoRetry(kWriteErr, 3));
  CHECK(!autoRetry(kWriteErr, 4));
  CHECK(!autoRetry(kFull, 1));              // a full card is not retried
}

static void testResume() {
  using namespace apexsd;
  Resume r = planResume(0, 85000000);
  CHECK(r.offset == 0 && !r.discard);
  r = planResume(223 * 1024, 85000000);       // resume from the last good byte
  CHECK(r.offset == 223 * 1024 && !r.discard);
  r = planResume(85000000, 85000000);         // complete: nothing to fetch
  CHECK(r.offset == 85000000 && !r.discard);
  r = planResume(90000000, 85000000);         // bigger than the pack: start over
  CHECK(r.offset == 0 && r.discard);
  CHECK(rangeIgnored(200, 1000));
  CHECK(!rangeIgnored(206, 1000));
  CHECK(!rangeIgnored(200, 0));
  CHECK(lengthOk(85000000 - 228352, 85000000, 228352));
  CHECK(!lengthOk(85000000, 85000000, 228352));   // a 206 that is the whole file: catalog mismatch
  CHECK(lengthOk(-1, 85000000, 5));
  // Aligned chunks: from an odd resume offset the first write ends on the boundary.
  CHECK(alignedTake(0, 8192) == 8192);
  CHECK(alignedTake(228352, 8192) == 8192 - (228352 % 8192));
  CHECK((228352 + alignedTake(228352, 8192)) % 8192 == 0);
  CHECK(alignedTake(5000, 8192) == 3192);
  CHECK(kbPerSec(1024 * 1024, 1000) == 1024);
  CHECK(kbPerSec(1024, 0) == 1000);
}

static void testFormatGate() {
  using namespace apexsd;
  const uint64_t GB = 1000ull * 1000 * 1000;
  FormatGate g;
  CHECK(g.step() == FormatGate::kIdle);
  CHECK(!g.take());                          // nothing confirmed: no format
  CHECK(g.start(15 * GB));
  CHECK(g.step() == FormatGate::kAsk1);
  CHECK(!g.confirm());                       // one confirmation is not enough
  CHECK(g.step() == FormatGate::kAsk2);
  CHECK(!g.take());
  CHECK(g.confirm());                        // the second one is
  CHECK(g.take());
  CHECK(!g.take());                          // one format per two confirmations
  CHECK(g.step() == FormatGate::kIdle);
  g.start(15 * GB); g.confirm(); g.cancel();
  CHECK(!g.confirm() && !g.take());          // cancelled at step 2: back to nothing
  CHECK(!g.start(64 * GB));                  // > 32 GB refused
  CHECK(g.step() == FormatGate::kIdle);
  CHECK(!g.start(0));
  CHECK(formatAllowed(31914983424ull));      // a "32 GB" card
  CHECK(formatClusterBytes(16 * GB) == 32768);
  CHECK(formatClusterBytes(128 * GB) == 0);
}

static void testPositions() {
  using namespace apexgps;
  CHECK(pickPosition(true, true, true) == kPosGps);
  CHECK(pickPosition(false, true, true) == kPosManual);
  CHECK(pickPosition(false, true, false) == kPosLast);
  CHECK(pickPosition(false, false, false) == kPosNone);
  CHECK(shareable(kPosGps));
  CHECK(!shareable(kPosLast));
  CHECK(!shareable(kPosManual));
  CHECK(!shareable(kPosNone));
  const uint32_t t = 1800000000u;
  CHECK(!lastFixUsable(0, t));
  CHECK(lastFixUsable(t - 7200, t));
  CHECK(lastFixUsable(t - kLastFixMaxAge, t));
  CHECK(!lastFixUsable(t - kLastFixMaxAge - 1, t));
  CHECK(lastFixUsable(t + 100, t));          // clock slightly behind the saved fix
  CHECK(!lastFixUsable(t + 4000, t));
  CHECK(lastFixSaveDue(0, t));
  CHECK(!lastFixSaveDue(t - 60, t));
  CHECK(lastFixSaveDue(t - kLastFixSaveS, t));
  char b[24];
  ageText(b, sizeof b, 7200); CHECK(strcmp(b, "2 h ago") == 0);
  ageText(b, sizeof b, 30); CHECK(strcmp(b, "just now") == 0);
  ageText(b, sizeof b, 600); CHECK(strcmp(b, "10 min ago") == 0);
  ageText(b, sizeof b, 3 * 86400); CHECK(strcmp(b, "3 d ago") == 0);
}

int main() {
  testClassify();
  testRetry();
  testResume();
  testFormatGate();
  testPositions();
  printf("%s: %d passed, %d failed\n", __FILE__, g_pass, g_fail);
  return g_fail ? 1 : 0;
}
