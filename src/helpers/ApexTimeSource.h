// SPDX-License-Identifier: MIT
// APEX Mesh OS: which source last set the clock, for Settings > Clock ("Time source: GPS").
// Display only: written next to the existing clock setters, never read by the mesh.
#pragma once
#include <stdint.h>

enum ApexTimeSrc : uint8_t { APEX_TS_NONE = 0, APEX_TS_GPS, APEX_TS_WIFI, APEX_TS_MANUAL, APEX_TS_PHONE };

inline volatile uint8_t  g_apex_time_src = APEX_TS_NONE;
inline volatile uint32_t g_apex_time_src_ms = 0;   // millis() of that set

inline void apexNoteTimeSource(uint8_t src, uint32_t now_ms) {
  g_apex_time_src = src;
  g_apex_time_src_ms = now_ms ? now_ms : 1;
}
