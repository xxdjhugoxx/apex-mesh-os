// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8: the hang watchdog for the UI + radio loop task.
// The ESP-IDF task watchdog here only watches the idle task: a loop task blocked on a lock or
// a bus (0.4.7: frozen screen after USB drive mode with no card) was never caught, so the
// T-Deck stayed frozen until the owner pressed reset. A small task now checks that the loop
// keeps beating. After kHangMs without a beat it notes what the loop was doing (the phase) in
// memory that survives a restart, and aborts: the crash report (coredump) then holds the stuck
// task's backtrace, and the next boot puts "hang: <phase>" in the SD error log and on screen.
#pragma once
#include <stdint.h>
namespace apexhang {
enum : uint8_t { kStGpsHadFix = 1, kStGpsFix = 2, kStWifiOn = 4, kStWifiUp = 8, kStBleOn = 16, kStBleLink = 32, kStSd = 64, kStScreenOff = 128 };
static const uint32_t kHangMs = 45000;   // longer than any legitimate loop stall (SD format, flash bursts)
// Pure rule (host-tested): is the loop hung? started: the loop has beaten at least once.
inline bool hung(bool started, uint32_t now, uint32_t last_beat, uint32_t paused_until) {
  if (!started) return false;
  if ((int32_t)(now - paused_until) < 0) return false;
  return (uint32_t)(now - last_beat) >= kHangMs;
}
}  // namespace apexhang
// The loop task, every pass.
void apexHangBeat();
// What the loop is doing now (a string literal): shown after a hang. nullptr = "loop".
void apexHangPhase(const char* phase);
// 0.4.8.3: the loop section running now (a string literal: "ui:timers", "mesh", "wifi-sm"...).
// Set at every checkpoint of the loop, so a hang always names where it was, even with no phase.
void apexHangSection(const char* section);
// 0.4.8.3: the device state of the last second before a crash, kept in RTC memory across the
// restart, for the crash report (/APEX/reports). bits: see apexhang::kSt*.
void apexHangNoteState(uint8_t bits);
struct ApexPrevRun {
  bool valid;               // false: the last restart was a power-on (nothing kept)
  uint32_t uptime_s;        // up this long, last second before the restart
  uint32_t heap_int, largest_int, heap_psram;   // free internal / largest internal block / free PSRAM
  uint8_t state;            // apexhang::kSt* bits
};
ApexPrevRun apexHangPrevRun();
// The hang phase of the last restart, without clearing it (for the crash report), else nullptr.
const char* apexHangLastPhase();
// Known long work on the loop task (a card format): no hang verdict for ms.
void apexHangPause(uint32_t ms);
// Start the watcher task (once, at the end of setup()).
void apexHangStart();
// After a restart caused by a hang: the phase it was stuck in (and clears it), else nullptr.
const char* apexHangLastReport();
// 0.4.8.1: the phase saved before the last restart, without clearing it (for the boot summary), else nullptr.
const char* apexHangRtcPhase();
