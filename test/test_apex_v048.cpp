// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8 host tests (the stability release): the card after USB drive mode
// (Done, eject, unplug, a restart in drive mode), drive mode refusing a missing card, the
// unplug-without-eject path, and the hang watchdog's rule.
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#define APEX_EXTRAS 1
#include "ApexUsbDrive.h"
#include "ApexHangWatch.h"

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexusb;

// Drive mode -> restart without Done: drive mode is RAM state, so the new boot starts at kOff,
// and an unmounted card must be mounted (0.4.7: the boot only asked "is it mounted?").
static void testRebootInDriveMode() {
  State s = kOff;
  s = step(s, kStart); s = step(s, kSdIdle); s = step(s, kExposeOk); s = step(s, kHostMount);
  CHECK(s == kHostIn);
  CHECK(!shouldMount(false, s));            // the computer's: never mounted on the T-Deck
  State after_boot = State{};               // what a restart gives
  CHECK(after_boot == kOff);
  CHECK(shouldMount(false, after_boot));    // mount it
  CHECK(!shouldMount(true, after_boot));    // already mounted: nothing to do
}

static void testGiveBackPaths() {
  const Event ends[] = {kDone, kHostEject, kUnplug};
  for (Event e : ends) {
    State s = step(step(step(step(kOff, kStart), kSdIdle), kExposeOk), kHostMount);
    s = step(s, e);
    CHECK(s == kGiveBack);
    CHECK(!shouldMount(false, s));          // not while the driver is being released
    s = step(s, kRemounted);
    CHECK(s == kOff);
    CHECK(shouldMount(false, s));
  }
  // Unplugged before the computer ever saw it: drive mode waits (the owner taps Done).
  State s = step(step(step(kOff, kStart), kSdIdle), kExposeOk);
  CHECK(step(s, kUnplug) == kExposed);
  CHECK(step(s, kDone) == kGiveBack);
  // Could not start (no card): back to normal, mounts allowed.
  s = step(step(step(kOff, kStart), kSdIdle), kExposeFail);
  CHECK(s == kFailed);
  CHECK(step(s, kRemounted) == kOff);
}

static void testSecondStart() {
  State s = kOff;
  for (int round = 0; round < 3; ++round) {
    s = step(s, kStart); CHECK(s == kWaitIdle);
    s = step(s, kSdIdle); s = step(s, kExposeOk); s = step(s, kHostMount); CHECK(s == kHostIn);
    s = step(s, kHostEject); s = step(s, kRemounted); CHECK(s == kOff);
  }
}

static void testRemountRetries() {
  Remount r;
  CHECK(!r.due(0));
  r.start(1000);
  CHECK(r.due(1000));
  bool gave_up = true;
  CHECK(!r.result(false, 1000, &gave_up)); CHECK(!gave_up);
  CHECK(!r.due(1000 + Remount::kGapMs - 1));
  CHECK(r.due(1000 + Remount::kGapMs));
  CHECK(r.result(true, 4000, &gave_up)); CHECK(!gave_up);   // mounted on the 2nd try
  CHECK(!r.due(100000));
  r.start(0);
  int tries = 0; bool done = false; uint32_t t = 0;
  while (!done && tries < 10) { if (r.due(t)) { ++tries; done = r.result(false, t, &gave_up); } t += 500; }
  CHECK(done && gave_up && tries == Remount::kTries);
}

static void testHangRule() {
  using namespace apexhang;
  CHECK(!hung(false, 999999, 0, 0));                    // the loop never started: boot is not a hang
  CHECK(!hung(true, 10000, 9000, 0));
  CHECK(!hung(true, kHangMs - 1, 0, 0));
  CHECK(hung(true, kHangMs, 0, 0));
  CHECK(!hung(true, kHangMs + 5000, 0, kHangMs + 6000)); // paused (a card format)
  CHECK(hung(true, kHangMs + 7000, 0, kHangMs + 6000));
  CHECK(hung(true, 5000, 0xFFFFFFFFu - kHangMs + 4000, 0));   // millis() wrap
  CHECK(!hung(true, 5, 0xFFFFFFF0u, 0));
}

int main() {
  testRebootInDriveMode();
  testGiveBackPaths();
  testSecondStart();
  testRemountRetries();
  testHangRule();
  printf("test_apex_v048: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
