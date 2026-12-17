// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.1: the boot-loop guard, and the Wi-Fi power-save rule for downloads.
//
// B24/B25 (0.4.8 on the T-Deck): a map download over Wi-Fi with Bluetooth on asked for no Wi-Fi power save
// (WIFI_PS_NONE); the Wi-Fi library aborts on that while the Bluetooth controller runs. The download stayed queued in
// the prefs on the SD card (/meshcomod/apex.kv), resumed at the next boot and aborted again: a boot loop that followed
// the card. The guard counts crash restarts in memory that survives a restart (not a power-off). After kSafeAfter
// crash boots in a row the T-Deck starts in SAFE MODE: no map scan, no download, no Wi-Fi auto-join, and a screen that
// says what happened. A boot that stays up kStableMs clears the count.
#pragma once
#include <stdint.h>

namespace apexboot {

static const uint8_t kSafeAfter = 2;          // crash boots in a row before safe mode
static const uint32_t kStableMs = 90000;      // up this long without a crash: the count starts again
static const uint32_t kMagic = 0xB0071E55u;

// ESP-IDF esp_reset_reason_t values, copied so the rule builds on a host.
enum Reason : int { kUnknown = 0, kPowerOn = 1, kExt = 2, kSw = 3, kPanic = 4, kIntWdt = 5, kTaskWdt = 6, kWdt = 7,
                    kDeepSleep = 8, kBrownout = 9, kSdio = 10 };

// A restart the firmware did not ask for: a panic (abort, exception, the APEX hang watchdog) or a watchdog.
inline bool crashReset(int reason) { return reason == kPanic || reason == kIntWdt || reason == kTaskWdt || reason == kWdt; }

// The count after this boot. magic_ok: the RTC memory held our magic (it is garbage after a power-off).
inline uint8_t nextCount(bool magic_ok, uint8_t count, int reason) {
  if (!crashReset(reason)) return 0;
  if (!magic_ok) return 1;
  return count >= 250 ? 250 : (uint8_t)(count + 1);
}
inline bool safeMode(uint8_t count) { return count >= kSafeAfter; }

// Wi-Fi power save during a map download (wifi_ps_type_t: 0 none, 1 min modem, 2 max modem).
// Never 0 (none) while the Bluetooth controller runs: the Wi-Fi library aborts (B24).
inline int downloadPowerSave(bool bt_controller_on) { return bt_controller_on ? 1 : 0; }

}  // namespace apexboot

// Firmware side (ApexBootGuard.cpp). Host and simulator builds get no-ops.
void apexBootGuardInit();          // first thing in setup(): read the reset reason, update the count, print the crash summary
bool apexBootSafeMode();           // this boot is in safe mode
uint8_t apexBootCrashCount();      // crash boots in a row (0 after a clean boot)
void apexBootGuardTick();          // from the loop: after kStableMs up, the count is cleared
void apexBootSafeModeLeave();      // "Restart normally": clears the count, then the caller restarts
const char* apexBootLastSummary(); // one line for the screen/report: "wifi: abort at 0x42210d47" (or "")
