// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.1: the boot-loop guard (see ApexBootGuard.h) and the crash summary on USB serial.
#include "ApexBootGuard.h"
#include "ApexHangWatch.h"
#if defined(ESP_PLATFORM) && !defined(WADA_WEB) && defined(APEX_EXTRAS) && APEX_EXTRAS
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <esp_core_dump.h>
#include <stdio.h>
#include <string.h>

RTC_NOINIT_ATTR static uint32_t s_bg_magic;
RTC_NOINIT_ATTR static uint8_t s_bg_count;
static bool s_safe = false;
static uint8_t s_count = 0;
static bool s_cleared = false;
static char s_summary[96];

static const char* reasonName(int r) {
  switch (r) {
    case ESP_RST_POWERON: return "power on";      case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "restart";            case ESP_RST_PANIC: return "crash (panic/abort)";
    case ESP_RST_INT_WDT: return "interrupt watchdog"; case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";          case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT: return "brownout (battery)"; default: return "unknown";
  }
}

void apexBootGuardInit() {
  static bool done = false;
  if (done) return;
  done = true;
  const int r = (int)esp_reset_reason();
  const bool ok = s_bg_magic == apexboot::kMagic;
  s_count = apexboot::nextCount(ok, ok ? s_bg_count : 0, r);
  s_bg_count = s_count;
  s_bg_magic = apexboot::kMagic;
  s_safe = apexboot::safeMode(s_count);
  // 0.4.8.1: the crash, readable in the installer's Logs & Console (USB serial) without decoding anything.
  Serial.printf("[apex-boot] APEX Mesh OS %s, reset: %s (%d), crash boots in a row: %u%s\n", APEX_VERSION, reasonName(r), r,
                (unsigned)s_count, s_safe ? " -> SAFE MODE" : "");
  if (const char* ph = apexHangRtcPhase()) Serial.printf("[apex-boot] the loop was stuck in: %s (hang watchdog)\n", ph);
  s_summary[0] = 0;
  if (apexboot::crashReset(r) && esp_core_dump_image_check() == ESP_OK) {
    static esp_core_dump_summary_t sm;   // ~200 bytes: not on the setup stack
    if (esp_core_dump_get_summary(&sm) == ESP_OK) {
      sm.exc_task[sizeof sm.exc_task - 1] = 0;
      snprintf(s_summary, sizeof s_summary, "%s: stopped at 0x%08lx", sm.exc_task, (unsigned long)sm.exc_pc);
      Serial.printf("[apex-boot] crash in task \"%s\" at PC 0x%08lx, cause %lu, vaddr 0x%08lx\n", sm.exc_task,
                    (unsigned long)sm.exc_pc, (unsigned long)sm.ex_info.exc_cause, (unsigned long)sm.ex_info.exc_vaddr);
      Serial.print("[apex-boot] backtrace:");
      for (uint32_t i = 0; i < sm.exc_bt_info.depth && i < 16; ++i) Serial.printf(" 0x%08lx", (unsigned long)sm.exc_bt_info.bt[i]);
      Serial.printf("%s\n", sm.exc_bt_info.corrupted ? " (corrupted)" : "");
      Serial.printf("[apex-boot] firmware ELF sha256 %.16s (decode: scripts/apex/coredump-bt.py)\n", (const char*)sm.app_elf_sha256);
    }
  }
}
bool apexBootSafeMode() { return s_safe; }
uint8_t apexBootCrashCount() { return s_count; }
void apexBootGuardTick() {
  if (s_cleared || millis() < apexboot::kStableMs) return;
  s_cleared = true;
  s_bg_count = 0;   // up long enough: the next crash starts the count again
}
void apexBootSafeModeLeave() { s_bg_count = 0; s_bg_magic = apexboot::kMagic; }
const char* apexBootLastSummary() { return s_summary; }
#else
#include <stdlib.h>
#include <string.h>
// Host / simulator: APEX_SIM_SAFE=1 shows the safe-mode screen.
void apexBootGuardInit() {}
bool apexBootSafeMode() { const char* e = getenv("APEX_SIM_SAFE"); return e && *e == '1'; }
uint8_t apexBootCrashCount() { return apexBootSafeMode() ? 2 : 0; }
void apexBootGuardTick() {}
void apexBootSafeModeLeave() {}
const char* apexBootLastSummary() { return apexBootSafeMode() ? "wifi: stopped at 0x42210d47" : ""; }
#endif
