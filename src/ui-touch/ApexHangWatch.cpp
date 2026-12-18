// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8: the hang watchdog. See ApexHangWatch.h.
#include "ApexHangWatch.h"
#if defined(ESP_PLATFORM) && !defined(WADA_WEB) && defined(APEX_EXTRAS) && APEX_EXTRAS
#include <Arduino.h>
#include <esp_attr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <stdio.h>

static volatile uint32_t s_beat = 0, s_paused_until = 0;
static volatile bool s_started = false;
static const char* volatile s_phase = nullptr;
static const char* volatile s_section = nullptr;
static const uint32_t kMagic = 0xA9E4A7C8u;
RTC_NOINIT_ATTR static uint32_t s_rep_magic;
RTC_NOINIT_ATTR static char s_rep_phase[32];
static char s_last[32];
static char s_last_keep[32];

// 0.4.8.3: the last second before a restart (see ApexPrevRun).
struct PrevRec { uint32_t magic, up_s, heap_int, largest_int, heap_psram; uint8_t state; };
static const uint32_t kPrevMagic = 0xA9E4A7D1u;
RTC_NOINIT_ATTR static PrevRec s_prev_rtc;
static PrevRec s_prev_boot;            // what the last run left, read once at start
static volatile uint8_t s_state = 0;
static uint32_t s_prev_next = 0;
void apexHangNoteState(uint8_t bits) { s_state = bits; }
ApexPrevRun apexHangPrevRun() {
  ApexPrevRun r = {};
  if (s_prev_boot.magic != kPrevMagic) return r;
  r.valid = true; r.uptime_s = s_prev_boot.up_s; r.heap_int = s_prev_boot.heap_int;
  r.largest_int = s_prev_boot.largest_int; r.heap_psram = s_prev_boot.heap_psram; r.state = s_prev_boot.state;
  return r;
}
void apexHangBeat() {
  const uint32_t now = millis();
  s_beat = now; s_started = true;
  if ((int32_t)(now - s_prev_next) >= 0) {   // once a second: cheap reads into RTC memory
    s_prev_next = now + 1000;
    s_prev_rtc.up_s = now / 1000;
    s_prev_rtc.heap_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s_prev_rtc.largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    s_prev_rtc.heap_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    s_prev_rtc.state = s_state;
    s_prev_rtc.magic = kPrevMagic;
  }
}
void apexHangPhase(const char* phase) { s_phase = phase; }
void apexHangSection(const char* section) { s_section = section; }
void apexHangPause(uint32_t ms) { s_paused_until = millis() + ms; }

static void watchTask(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (!apexhang::hung(s_started, millis(), s_beat, s_paused_until)) continue;
    // 0.4.8.3: the phase (a named job) and the loop section it ran in, e.g. "ctpurge @ui:timers".
    const char* ph = s_phase;
    const char* sec = s_section;
    if (ph && sec) snprintf(s_rep_phase, sizeof s_rep_phase, "%s @%s", ph, sec);
    else snprintf(s_rep_phase, sizeof s_rep_phase, "%s", ph ? ph : sec ? sec : "loop");
    const char* ph_shown = s_rep_phase;
    s_rep_magic = kMagic;
    Serial.printf("[apex-hang] the UI/radio loop is stuck (%s) for %lu s: restarting with a crash report\n",
                  ph_shown, (unsigned long)((millis() - s_beat) / 1000));
    Serial.flush();
    abort();   // panic: the coredump holds every task's backtrace (Settings > Diagnostics > Export crash report)
  }
}

void apexHangStart() {
  static bool on = false;
  if (on) return;
  on = true;
  if (s_rep_magic == kMagic) {
    strncpy(s_last, s_rep_phase, sizeof s_last - 1);
    s_last[sizeof s_last - 1] = 0;
    memcpy(s_last_keep, s_last, sizeof s_last_keep);
  }
  s_rep_magic = 0;
  s_prev_boot = s_prev_rtc;            // 0.4.8.3: what the last run left (power-on: garbage, no magic)
  s_prev_rtc.magic = 0;
  // Core 0, above idle: it only sleeps and compares two numbers.
  xTaskCreatePinnedToCore(watchTask, "apex_hang", 2560, nullptr, 2, nullptr, 0);
}
const char* apexHangRtcPhase() {
  if (s_rep_magic != kMagic) return nullptr;
  s_rep_phase[sizeof s_rep_phase - 1] = 0;
  return s_rep_phase;
}
const char* apexHangLastPhase() { return s_last_keep[0] ? s_last_keep : nullptr; }
const char* apexHangLastReport() {
  if (!s_last[0]) return nullptr;
  static char out[32];
  memcpy(out, s_last, sizeof out);
  s_last[0] = 0;
  return out;
}
#else
void apexHangBeat() {}
void apexHangPhase(const char*) {}
void apexHangSection(const char*) {}
void apexHangNoteState(uint8_t) {}
ApexPrevRun apexHangPrevRun() { ApexPrevRun r = {}; return r; }
const char* apexHangLastPhase() { return nullptr; }
void apexHangPause(uint32_t) {}
void apexHangStart() {}
const char* apexHangLastReport() { return nullptr; }
const char* apexHangRtcPhase() { return nullptr; }
#endif
