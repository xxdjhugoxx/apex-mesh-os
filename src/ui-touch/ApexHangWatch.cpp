// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8: the hang watchdog. See ApexHangWatch.h.
#include "ApexHangWatch.h"
#if defined(ESP_PLATFORM) && !defined(WADA_WEB) && defined(APEX_EXTRAS) && APEX_EXTRAS
#include <Arduino.h>
#include <esp_attr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>

static volatile uint32_t s_beat = 0, s_paused_until = 0;
static volatile bool s_started = false;
static const char* volatile s_phase = nullptr;
static const uint32_t kMagic = 0xA9E4A7C8u;
RTC_NOINIT_ATTR static uint32_t s_rep_magic;
RTC_NOINIT_ATTR static char s_rep_phase[32];
static char s_last[32];

void apexHangBeat() { s_beat = millis(); s_started = true; }
void apexHangPhase(const char* phase) { s_phase = phase; }
void apexHangPause(uint32_t ms) { s_paused_until = millis() + ms; }

static void watchTask(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (!apexhang::hung(s_started, millis(), s_beat, s_paused_until)) continue;
    const char* ph = s_phase ? s_phase : "loop";
    strncpy(s_rep_phase, ph, sizeof s_rep_phase - 1);
    s_rep_phase[sizeof s_rep_phase - 1] = 0;
    s_rep_magic = kMagic;
    Serial.printf("[apex-hang] the UI/radio loop is stuck (%s) for %lu s: restarting with a crash report\n",
                  ph, (unsigned long)((millis() - s_beat) / 1000));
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
  }
  s_rep_magic = 0;
  // Core 0, above idle: it only sleeps and compares two numbers.
  xTaskCreatePinnedToCore(watchTask, "apex_hang", 2560, nullptr, 2, nullptr, 0);
}
const char* apexHangRtcPhase() {
  if (s_rep_magic != kMagic) return nullptr;
  s_rep_phase[sizeof s_rep_phase - 1] = 0;
  return s_rep_phase;
}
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
void apexHangPause(uint32_t) {}
void apexHangStart() {}
const char* apexHangLastReport() { return nullptr; }
const char* apexHangRtcPhase() { return nullptr; }
#endif
