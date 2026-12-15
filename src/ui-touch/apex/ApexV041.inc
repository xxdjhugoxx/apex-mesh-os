// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors.
//
// APEX Mesh OS 0.4.1 (MIT; the combined firmware is GPL-3.0). Included once from
// UITask.cpp right after apex/ApexV04.inc. From Hugo's field test of 0.4.0:
//
//   - Time zone: until a zone is chosen, a banner on Home and on the lock screen
//     ("Time zone not set - tap to choose") opens Settings > Clock > Time zone. With a
//     GPS fix and no zone chosen, it asks once: "Set time zone to <zone>?". No online
//     lookup of any kind.
//   - GPS: one state (off / searching / fix / failed, plus resting for the battery
//     saver) from ../ApexGpsState.h, shown by the status-bar icon (the Quick Settings
//     satellite glyph with a slash, a moving magnifying glass, 1-4 bars or a red X),
//     the clock alternating with "GPS 3/9" while searching, a GPS page (satellites,
//     signal per satellite, HDOP, times, tips, Restart GPS search), the map and the
//     Home map tile.
//   - Lock screen: the APEX "A" mark (UITask.cpp's lock mark draws it under
//     APEX_EXTRAS), the zone after the date, a status row and the 3 newest
//     notifications (../ApexLockNotes.h); a tapped one opens after unlocking.
//
// It never touches MeshCore's crypto, packet format, ACK or routing logic.

#include "../ApexLockNotes.h"
#include "../ApexGpsState.h"

// ======================================================================
// GPS state
// ======================================================================
#if CAP_GPS
#if CAP_GPS_BAUD_FIND
extern WadaNmeaLocationProvider gps;
#endif

struct ApexGpsNow {
  apexgps::State st = apexgps::kOff;
  int used = -1;          // satellites used in the fix (-1: not known)
  int view = 0;           // satellites in view (0: not known)
  int heard = 0;          // in view with a signal
  int hdop10 = 255;       // tenths; 255: not reported
  int bars = 0;           // 1..4 with a fix
  uint32_t searching_ms = 0;
  bool sky = false;       // the receiver reports satellites in view (GSV)
  bool held = false;      // Fix shown from the hold, not from the parser this second
  bool resting = false;   // Fix shown while the battery saver rests the receiver
};

static uint32_t s_ax_gps_awake_since = 0;    // millis() the receiver was last switched on / woken
static uint32_t s_ax_gps_search_since = 0;   // millis() this search began (0: not searching)
static uint32_t s_ax_gps_fix_ms = 0;         // millis() of the last fix seen (0: none since power-on)
static uint32_t s_ax_gps_fix_epoch = 0;      // and its clock time
static double   s_ax_gps_fix_lat = 0, s_ax_gps_fix_lon = 0;
static uint32_t s_ax_gps_ttff_ms = 0;        // how long the first fix took (0: none yet)
static int8_t   s_ax_gps_state_seen = -1;
static apexgps::FixHold s_ax_fix_hold;       // the shown fix, with its 30 s hysteresis
static bool     s_ax_gps_woke_from_rest = false;   // this awake spell is a battery-saver wake
static bool     s_ax_gps_was_resting = false;
static int      s_ax_gps_last_bars = 1;      // bars of the last real fix (shown while it rests)
static int      s_ax_gps_last_used = -1;
static bool     s_ax_gps_lock_toasted = false;   // "GPS locked" said since the GPS was switched on
static constexpr uint32_t kAxWakeGraceMs = 60000u;   // a saver wake re-finds its fix within this

#if defined(WADA_WEB)
// Simulator screenshots: APEX_SIM_GPS = off | search | fix | fail | rest
static bool apexGpsSim(ApexGpsNow& g) {
  const char* s = getenv("APEX_SIM_GPS");
  if (!s) return false;
  g = ApexGpsNow{};
  g.sky = true;
  if (!strcmp(s, "off")) g.st = apexgps::kOff;
  else if (!strcmp(s, "search")) { g.st = apexgps::kSearching; g.used = 3; g.view = 9; g.heard = 5; g.searching_ms = 536000; }
  else if (!strcmp(s, "fix")) { g.st = apexgps::kFix; g.used = 9; g.view = 14; g.heard = 11; g.hdop10 = 12; g.bars = apexgps::fixBars(12, 9); }
  else if (!strcmp(s, "fail")) { g.st = apexgps::kFailed; g.used = 0; g.view = 0; g.searching_ms = 31000; g.sky = false; }
  else if (!strcmp(s, "rest")) g.st = apexgps::kResting;
  return true;
}
#endif

static ApexGpsNow apexGpsNow() {
  ApexGpsNow g;
#if defined(WADA_WEB)
  // APEX_SIM_GPS=flap: the parser's fix flag 3 s on, 3 s off (the field bug), through the hold.
  const char* sim_g = getenv("APEX_SIM_GPS");
  const bool sim_flap = sim_g && !strcmp(sim_g, "flap");
  if (!sim_flap && apexGpsSim(g)) return g;
#else
  const bool sim_flap = false;
#endif
  if (!g_lv.task) return g;
  const uint32_t now = millis();
  apexgps::Inputs in;
  in.enabled = sim_flap || g_lv.task->getGPSState();
  in.resting = !sim_flap && in.enabled && !s_gps_hw_on && s_gps_wake_at;
  const bool raw_fix = sim_flap ? ((now / 3000u) & 1u) == 0
                                : in.enabled && !in.resting && g_lv.task->getGpsFix();
#if CAP_GPS_BAUD_FIND
  in.can_tell_silence = true;
  in.ms_since_sentence = gps.msSinceValidSentence();
  if (in.ms_since_sentence == UINT32_MAX) in.ms_since_sentence = apexgps::kUnknown;
  g.hdop10 = gps.apexHdop10();
  g.view = apexGpsSky().inView(now);
  g.heard = apexGpsSky().heard(now);
  g.sky = apexGpsSky().any();
#else
  in.can_tell_silence = false;
#endif
  const bool awake = in.enabled && !in.resting;
  if (!in.enabled) { s_ax_fix_hold.reset(); s_ax_gps_lock_toasted = false; s_ax_gps_woke_from_rest = false; }
  if (!awake) s_ax_gps_awake_since = 0;
  else if (!s_ax_gps_awake_since) {
    s_ax_gps_awake_since = now ? now : 1;
    s_ax_gps_woke_from_rest = s_ax_gps_was_resting;
  }
  s_ax_gps_was_resting = in.resting;
  in.on_ms = s_ax_gps_awake_since ? now - s_ax_gps_awake_since : 0;
  // Hysteresis: Fix stays until there has been no valid fix for 30 s; after a battery-saver
  // wake the last fix also stays for the minute a hot start needs (no flip to Searching).
  in.fix = awake && s_ax_fix_hold.update(raw_fix, now);
  if (awake && !in.fix && s_ax_fix_hold.ever() && s_ax_gps_woke_from_rest && in.on_ms < kAxWakeGraceMs) in.fix = true;
  g.held = in.fix && !raw_fix;
  if (!awake || in.fix) s_ax_gps_search_since = 0;
  else if (!s_ax_gps_search_since) s_ax_gps_search_since = now ? now : 1;
  in.searching_ms = s_ax_gps_search_since ? now - s_ax_gps_search_since : 0;
  if (raw_fix) {
    if (!s_ax_gps_fix_ms && !s_ax_gps_ttff_ms && s_ax_gps_awake_since) s_ax_gps_ttff_ms = LV_MAX(1u, now - s_ax_gps_awake_since);
    s_ax_gps_fix_ms = now ? now : 1;
    s_ax_gps_fix_lat = g_lv.task->getNodeLat();
    s_ax_gps_fix_lon = g_lv.task->getNodeLon();
    mesh::RTCClock* rtc = the_mesh.getRTCClock();
    s_ax_gps_fix_epoch = rtc ? rtc->getCurrentTime() : 0;
  }
  g.st = apexgps::classify(in);
  g.used = sim_flap ? (raw_fix ? 9 : 0) : g_lv.task->getGpsSats();
  if (sim_flap) { g.view = 12; g.sky = true; g.hdop10 = 12; }
  g.searching_ms = in.searching_ms;
  if (g.st == apexgps::kFix) {
    if (raw_fix) {
      g.bars = apexgps::fixBars(g.hdop10, g.used);
      s_ax_gps_last_bars = g.bars;
      s_ax_gps_last_used = g.used;
    } else {
      g.bars = s_ax_gps_last_bars;
      if (g.used <= 0) g.used = s_ax_gps_last_used;
    }
  } else if (g.st == apexgps::kResting && s_ax_fix_hold.ever()) {
    // Resting between checks after a fix: the position is still good, say so (the icon
    // used to look like Searching every time the saver rested the receiver).
    g.st = apexgps::kFix;
    g.resting = true;
    g.held = true;
    g.bars = s_ax_gps_last_bars;
    g.used = s_ax_gps_last_used;
  }
  return g;
}

static const char* apexGpsStateName(apexgps::State s) {
  switch (s) {
    case apexgps::kOff: return "GPS off";
    case apexgps::kSearching: return "Searching";
    case apexgps::kFix: return "Position found";
    case apexgps::kFailed: return "GPS not answering";
    case apexgps::kResting: return "Resting (battery saver)";
  }
  return "";
}

// " 3/9" style counts: used / in view (in view only when the receiver reports it).
static void apexGpsCounts(const ApexGpsNow& g, char* b, size_t cap) {
  const int used = LV_MAX(0, g.used);
  if (g.sky) snprintf(b, cap, "%d/%d", used, g.view);
  else snprintf(b, cap, "%d", used);
}

// Short state for the map and the Home map tile.
static bool apexGpsNoFixText(char* b, size_t cap, bool long_form) {
  const ApexGpsNow g = apexGpsNow();
  char c[16]; apexGpsCounts(g, c, sizeof c);
  switch (g.st) {
    case apexgps::kSearching:
      if (long_form) snprintf(b, cap, "GPS searching (%s sats) - go outside for a fix", c);
      else snprintf(b, cap, "GPS %s - go outside", c);
      return true;
    case apexgps::kFailed:
      snprintf(b, cap, long_form ? "GPS not answering - see Settings > GPS" : "GPS not answering");
      return true;
    case apexgps::kOff:
      snprintf(b, cap, long_form ? "GPS is off - turn it on in Quick Settings" : "GPS off");
      return true;
    case apexgps::kResting:
      snprintf(b, cap, "GPS resting (battery saver)");
      return true;
    default: return false;
  }
}

// Quick Settings / GPS page line: " · 3/9 sats" while searching.
static void apexGpsStatusSuffix(char* s, size_t cap, int n) {
  if (n < 0 || n >= (int)cap) return;
  const ApexGpsNow g = apexGpsNow();
  char c[16]; apexGpsCounts(g, c, sizeof c);
  snprintf(s + n, cap - n, " \xC2\xB7 %s sats", c);
}

// ---- the glyph: the Quick Settings satellite with its state drawn over it -------
static void apexGpsBadgeDraw(lv_draw_ctx_t* dc, const lv_area_t& a, const ApexGpsNow& g, uint32_t dim) {
  lv_draw_line_dsc_t ld;
  lv_draw_line_dsc_init(&ld);
  ld.round_start = ld.round_end = 1;
  const lv_coord_t bx2 = a.x2, by2 = (lv_coord_t)(a.y2 - 1);
  switch (g.st) {
    case apexgps::kOff: {   // a slash across the glyph
      ld.width = 2;
      ld.color = lv_color_hex(dim);
      const lv_point_t p1 = { (lv_coord_t)(a.x1 + 1), (lv_coord_t)(a.y2 - 2) };
      const lv_point_t p2 = { (lv_coord_t)(a.x2 - 7), (lv_coord_t)(a.y1 + 2) };
      lv_draw_line(dc, &ld, &p1, &p2);
      break;
    }
    case apexgps::kSearching: {   // a small magnifying glass going round
      static const int8_t kOrbit[8][2] = { {0,0}, {1,0}, {1,1}, {0,1}, {-1,1}, {-1,0}, {-1,-1}, {0,-1} };
      const int ph = (int)((millis() / 140u) % 8u);
      const lv_coord_t cx = (lv_coord_t)(bx2 - 4 + kOrbit[ph][0]), cy = (lv_coord_t)(by2 - 5 + kOrbit[ph][1]);
      lv_draw_rect_dsc_t rd;
      lv_draw_rect_dsc_init(&rd);
      rd.radius = LV_RADIUS_CIRCLE;
      rd.bg_opa = LV_OPA_COVER;
      rd.bg_color = lv_color_hex(COLOR_BG);
      rd.border_color = lv_color_hex(AX_AMBER);
      rd.border_width = 1;
      const lv_area_t ca = { (lv_coord_t)(cx - 3), (lv_coord_t)(cy - 3), (lv_coord_t)(cx + 3), (lv_coord_t)(cy + 3) };
      lv_draw_rect(dc, &rd, &ca);
      ld.width = 2;
      ld.color = lv_color_hex(AX_AMBER);
      const lv_point_t h1 = { (lv_coord_t)(cx + 3), (lv_coord_t)(cy + 3) }, h2 = { (lv_coord_t)(cx + 5), (lv_coord_t)(cy + 5) };
      lv_draw_line(dc, &ld, &h1, &h2);
      break;
    }
    case apexgps::kFix: {   // 1..4 bars
      lv_draw_rect_dsc_t rd;
      lv_draw_rect_dsc_init(&rd);
      rd.bg_opa = LV_OPA_COVER;
      for (int i = 0; i < 4; ++i) {
        const lv_coord_t x = (lv_coord_t)(bx2 - 7 + i * 2);
        const lv_coord_t h = (lv_coord_t)(3 + i * 2);
        rd.bg_color = lv_color_hex(i < g.bars ? AX_GREEN : dim);
        const lv_area_t ba = { x, (lv_coord_t)(by2 - h + 1), x, by2 };
        lv_draw_rect(dc, &rd, &ba);
      }
      break;
    }
    case apexgps::kFailed: {   // a red X
      ld.width = 2;
      ld.color = lv_color_hex(AX_RED);
      const lv_point_t p1 = { (lv_coord_t)(bx2 - 6), (lv_coord_t)(by2 - 6) }, p2 = { bx2, by2 };
      const lv_point_t p3 = { bx2, (lv_coord_t)(by2 - 6) }, p4 = { (lv_coord_t)(bx2 - 6), by2 };
      lv_draw_line(dc, &ld, &p1, &p2);
      lv_draw_line(dc, &ld, &p3, &p4);
      break;
    }
    default: break;
  }
}
static uint32_t apexGpsGlyphColor(apexgps::State s) {
  switch (s) {
    case apexgps::kFix: return AX_GREEN;
    case apexgps::kSearching: return COLOR_TEXT;
    case apexgps::kFailed: return COLOR_SUB;
    default: return COLOR_TERTIARY;
  }
}
static void apexGpsGlyphDrawCb(lv_event_t* e) {
  lv_draw_ctx_t* dc = lv_event_get_draw_ctx(e);
  if (!dc) return;
  lv_area_t a;
  lv_obj_get_coords(lv_event_get_target(e), &a);
  const ApexGpsNow g = apexGpsNow();
  apexGpsBadgeDraw(dc, a, g, COLOR_TERTIARY);
}
static void apexGpsGlyphExtCb(lv_event_t* e) { lv_event_set_ext_draw_size(e, 3); }
// Makes a label into the GPS glyph: room on its right for the badge, the overlay drawn after it.
static void apexGpsGlyphAttach(lv_obj_t* lbl) {
  if (!lbl) return;
  lv_label_set_text(lbl, UI_ICON_SATELLITE);
  lv_obj_set_style_pad_right(lbl, 7, LV_PART_MAIN);
  lv_obj_add_event_cb(lbl, apexGpsGlyphDrawCb, LV_EVENT_DRAW_POST_END, nullptr);
  lv_obj_add_event_cb(lbl, apexGpsGlyphExtCb, LV_EVENT_REFR_EXT_DRAW_SIZE, nullptr);
  lv_obj_refresh_ext_draw_size(lbl);
}

// ---- status bar -------------------------------------------------------------------
static void apexSbGpsTapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (g_lv.task && g_lv.task->isManualLock()) return;
  openSettingsCategory(CAT_GPS);
}
// Called once the bar's GPS label exists.
static void apexSbGpsSetup(lv_obj_t* icon) {
  apexGpsGlyphAttach(icon);
  lv_obj_add_flag(icon, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_ext_click_area(icon, 6);
  lv_obj_add_event_cb(icon, apexSbGpsTapCb, LV_EVENT_CLICKED, nullptr);
}
// Replaces the bar's GPS block: always shown (off included), coloured by state.
static void apexSbGpsUpdate(lv_obj_t* icon) {
  if (!icon) return;
  const ApexGpsNow g = apexGpsNow();
  const int key = (int)g.st * 8 + g.bars;
  static int s_key = -1;
  if (key != s_key) {
    s_key = key;
    lv_obj_set_style_text_color(icon, lv_color_hex(apexGpsGlyphColor(g.st)), LV_PART_MAIN);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(icon);
  }
  if (s_ax_gps_state_seen != (int8_t)g.st) {
    s_ax_gps_state_seen = (int8_t)g.st;
    lv_obj_invalidate(icon);
  }
}
static bool apexTzNeedsChoice();
// While searching, every other 3 s the clock reads "GPS 3/9". With no time zone chosen the
// clock is amber and every other 3 s reads "Set zone" (on every screen, 0.4.1 field bug 3).
static void apexSbClockText(char* buf, size_t cap) {
  const bool tz = apexTzNeedsChoice();
  static bool s_tinted = false;
  if (g_statusbar.clock) {
    // Checked against the live colour: the bar re-colours the clock when it becomes current.
    const lv_color_t amber = lv_color_hex(AX_AMBER);
    if (tz && lv_obj_get_style_text_color(g_statusbar.clock, LV_PART_MAIN).full != amber.full) {
      lv_obj_set_style_text_color(g_statusbar.clock, amber, LV_PART_MAIN);
      s_tinted = true;
    } else if (!tz && s_tinted) {
      lv_obj_set_style_text_color(g_statusbar.clock, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
      s_tinted = false;
    }
  }
  const ApexGpsNow g = apexGpsNow();
  const bool odd = ((millis() / 3000u) & 1u) != 0;
  if (g.st != apexgps::kSearching) {
    if (tz && odd) snprintf(buf, cap, "Set zone");
    return;
  }
  if (!odd) return;
  char c[16]; apexGpsCounts(g, c, sizeof c);
  snprintf(buf, cap, "GPS %s", c);
}

// ---- the GPS page (Settings > GPS) ----------------------------------------------
static void apexGpsPageRefresh();
static lv_obj_t* s_ax_gp_state = nullptr;
static lv_obj_t* s_ax_gp_glyph = nullptr;
static lv_obj_t* s_ax_gp_sky = nullptr;
static lv_obj_t* s_ax_gp_info = nullptr;

static void apexGpsSkyDrawCb(lv_event_t* e) {
  lv_draw_ctx_t* dc = lv_event_get_draw_ctx(e);
  if (!dc) return;
  lv_area_t a;
  lv_obj_get_coords(lv_event_get_target(e), &a);
  apexgps::Sat s[16];
  int n = 0;
#if defined(WADA_WEB)
  if (getenv("APEX_SIM_GPS") && strcmp(getenv("APEX_SIM_GPS"), "fail") && strcmp(getenv("APEX_SIM_GPS"), "off")) {
    static const uint8_t demo[] = { 44, 41, 39, 36, 33, 30, 28, 24, 21, 17, 12, 0, 0, 0 };
    const bool fix = !strcmp(getenv("APEX_SIM_GPS"), "fix");
    n = fix ? 14 : 9;
    for (int i = 0; i < n; ++i) s[i] = { 'P', (uint8_t)(i + 1), (uint8_t)(fix ? demo[i] : (i < 5 ? demo[i + 4] - 6 : 0)), 0 };
  }
#elif CAP_GPS_BAUD_FIND
  n = apexGpsSky().strongest(s, 16, millis());
#endif
  lv_draw_rect_dsc_t rd;
  lv_draw_rect_dsc_init(&rd);
  rd.bg_opa = LV_OPA_COVER;
  lv_draw_line_dsc_t ld;
  lv_draw_line_dsc_init(&ld);
  ld.width = 1;
  ld.color = lv_color_hex(COLOR_BORDER);
  const lv_point_t b1 = { a.x1, a.y2 }, b2 = { a.x2, a.y2 };
  lv_draw_line(dc, &ld, &b1, &b2);
  if (n == 0) {
    lv_draw_label_dsc_t td;
    lv_draw_label_dsc_init(&td);
    td.font = &g_font_12;
    td.color = lv_color_hex(COLOR_SUB);
    const lv_area_t ta = { (lv_coord_t)(a.x1 + 4), (lv_coord_t)(a.y1 + 4), a.x2, a.y2 };
    lv_draw_label(dc, &td, &ta, "No satellites reported yet", nullptr);
    return;
  }
  const lv_coord_t w = lv_area_get_width(&a), h = (lv_coord_t)(lv_area_get_height(&a) - 2);
  const lv_coord_t step = (lv_coord_t)(w / 16), bw = (lv_coord_t)LV_MAX(3, step - 3);
  for (int i = 0; i < n; ++i) {
    const int snr = s[i].snr;
    const lv_coord_t bh = (lv_coord_t)LV_MAX(2, (int32_t)h * LV_MIN(snr, 50) / 50);
    rd.bg_color = lv_color_hex(snr >= 30 ? AX_GREEN : snr >= 20 ? AX_AMBER : snr > 0 ? AX_RED : COLOR_BORDER);
    const lv_coord_t x = (lv_coord_t)(a.x1 + i * step + 1);
    const lv_area_t ba = { x, (lv_coord_t)(a.y2 - 1 - bh), (lv_coord_t)(x + bw - 1), (lv_coord_t)(a.y2 - 1) };
    lv_draw_rect(dc, &rd, &ba);
  }
}

static void apexFmtDur(char* b, size_t cap, uint32_t ms) {
  const uint32_t s = ms / 1000u;
  if (s < 3600) snprintf(b, cap, "%lum %02lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
  else snprintf(b, cap, "%luh %02lum", (unsigned long)(s / 3600), (unsigned long)((s / 60) % 60));
}

static void apexGpsPageText(char* b, size_t cap, const ApexGpsNow& g) {
  size_t o = 0;
#define add(...) do { if (o < cap) o += (size_t)snprintf(b + o, cap - o, __VA_ARGS__); } while (0)
  if (g.sky) add("Satellites: %d used, %d in view (%d heard)\n", LV_MAX(0, g.used), g.view, g.heard);
  else add("Satellites used: %d\n", LV_MAX(0, g.used));
  if (g.hdop10 > 0 && g.hdop10 < 255) add("HDOP: %d.%d (lower is better; under 2 is good)\n", g.hdop10 / 10, g.hdop10 % 10);
  if (g.st == apexgps::kSearching || (g.st == apexgps::kFailed && g.searching_ms)) {
    char d[20]; apexFmtDur(d, sizeof d, g.searching_ms);
    add("Searching for: %s\n", d);
  }
  if (s_ax_gps_fix_ms) {
    char d[20]; apexFmtDur(d, sizeof d, millis() - s_ax_gps_fix_ms);
    char t[16] = "";
    if (s_ax_gps_fix_epoch > ClockFloorRTC::MIN_VALID_EPOCH) {
      const time_t tt = (time_t)s_ax_gps_fix_epoch; struct tm l; localtime_r(&tt, &l);
      strftime(t, sizeof t, "%H:%M ", &l);
    }
    add("Last fix: %s(%s ago) %.5f, %.5f\n", t, d, s_ax_gps_fix_lat, s_ax_gps_fix_lon);
  } else if (g_lv.task && (g_lv.task->getNodeLat() != 0.0 || g_lv.task->getNodeLon() != 0.0)) {
    add("Last known position (saved): %.5f, %.5f\n", g_lv.task->getNodeLat(), g_lv.task->getNodeLon());
  } else {
    add("Last fix: none yet\n");
  }
  if (s_ax_gps_ttff_ms) { char d[20]; apexFmtDur(d, sizeof d, s_ax_gps_ttff_ms); add("Start: warm (first fix took %s)\n", d); }
  else if (g.st != apexgps::kOff) add("Start: cold (no fix since power-on)\n");
  if (g.st == apexgps::kFailed) {
#if CAP_GPS_BAUD_FIND
    if (g.searching_ms >= apexgps::kSearchMaxMs) add("No fix after 20 minutes. Try outside, then Restart GPS search.\n");
    else add("No data from the GPS module for 30 s. A plain T-Deck (not Plus) has no GPS.\n");
#else
    add("No fix after 20 minutes.\n");
#endif
  }
  add("Go outside with a clear view of the sky. A cold start (after an erase or a long off time) takes 5-15 minutes.");
#undef add
}

static void apexGpsRestartCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED || !g_lv.task) return;
  if (!g_lv.task->getGPSState()) { g_lv.task->showAlert("Turn the GPS on first", 1400); return; }
  g_lv.task->setGpsPower(false);
  g_lv.task->setGpsPower(true);
  s_gps_hw_on = true;
  s_gps_wake_at = 0;
  s_gps_acq_since = 0;
  s_ax_gps_awake_since = 0;
  s_ax_gps_search_since = 0;
  s_ax_fix_hold.reset();
  s_ax_gps_lock_toasted = false;
  s_ax_gps_woke_from_rest = false;
#if CAP_GPS_BAUD_FIND
  apexGpsSky().clear();
#endif
  g_lv.task->showAlert("GPS search restarted", 1200);
}

// Built at the top of Settings > GPS (after the on/off switch).
static void apexGpsPageCard() {
  lv_obj_t* c = setCard("Satellites");
  lv_obj_t* row = lv_obj_create(c);
  lv_obj_remove_style_all(row);
  lv_obj_set_size(row, s_settings_content_w, LV_SIZE_CONTENT);
  lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(row, 6, LV_PART_MAIN);
  s_ax_gp_glyph = lv_label_create(row);
  lv_obj_set_style_text_font(s_ax_gp_glyph, &ui_icons_16, LV_PART_MAIN);
  apexGpsGlyphAttach(s_ax_gp_glyph);
  s_ax_gp_state = lv_label_create(row);
  lv_obj_set_style_text_font(s_ax_gp_state, &g_font_semi_14, LV_PART_MAIN);
  lv_label_set_text(s_ax_gp_state, "");
  s_ax_gp_sky = lv_obj_create(c);
  lv_obj_remove_style_all(s_ax_gp_sky);
  lv_obj_clear_flag(s_ax_gp_sky, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(s_ax_gp_sky, s_settings_content_w, 34);
  lv_obj_add_event_cb(s_ax_gp_sky, apexGpsSkyDrawCb, LV_EVENT_DRAW_MAIN_END, nullptr);
  s_ax_gp_info = lv_label_create(c);
  lv_label_set_long_mode(s_ax_gp_info, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(s_ax_gp_info, s_settings_content_w);
  lv_obj_set_style_text_font(s_ax_gp_info, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_ax_gp_info, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  setButton(c, UI_ICON_REFRESH_CW, "Restart GPS search", apexGpsRestartCb);
  apexGpsPageRefresh();
}
static void apexGpsPageRefresh() {
  if (!s_ax_gp_state || !lv_obj_is_valid(s_ax_gp_state)) { s_ax_gp_state = s_ax_gp_glyph = s_ax_gp_sky = s_ax_gp_info = nullptr; return; }
  const ApexGpsNow g = apexGpsNow();
  char st[64];
  if (g.st == apexgps::kFix && g.resting) snprintf(st, sizeof st, "Position kept \xC2\xB7 resting (battery saver)");
  else if (g.st == apexgps::kFix) snprintf(st, sizeof st, "%s \xC2\xB7 %d of 4 bars", apexGpsStateName(g.st), g.bars);
  else snprintf(st, sizeof st, "%s", apexGpsStateName(g.st));
  setLabelIfChanged(s_ax_gp_state, st);
  lv_obj_set_style_text_color(s_ax_gp_state, lv_color_hex(g.st == apexgps::kFix ? AX_GREEN : g.st == apexgps::kFailed ? AX_RED
                                                         : g.st == apexgps::kSearching ? AX_AMBER : COLOR_SUB), LV_PART_MAIN);
  lv_obj_set_style_text_color(s_ax_gp_glyph, lv_color_hex(apexGpsGlyphColor(g.st)), LV_PART_MAIN);
  lv_obj_invalidate(s_ax_gp_glyph);
  char b[600];
  apexGpsPageText(b, sizeof b, g);
  setLabelIfChanged(s_ax_gp_info, b);
  lv_obj_invalidate(s_ax_gp_sky);
}
#endif  // CAP_GPS

// ======================================================================
// Time zone: banner, GPS prompt
// ======================================================================
static bool apexTzNeedsChoice() {
#if defined(WADA_WEB)
  if (const char* s = getenv("APEX_SIM_TZ")) return !strcmp(s, "unset");
#endif
  return !apexTzConfirmed();
}
static void apexTzOpenPicker() {
  openSettingsCategory(CAT_CLOCK);
  openTimezonePicker();
}
static void apexTzBannerTapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexTzOpenPicker();
}
// An amber pill: "Time zone not set - tap to choose".
static lv_obj_t* apexTzBannerMake(lv_obj_t* parent, lv_coord_t w) {
  lv_obj_t* b = lv_btn_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_size(b, w, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(b, lv_color_hex(0x3A2A06), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_color(b, lv_color_hex(AX_AMBER), LV_PART_MAIN);
  lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
  lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_ver(b, 2, LV_PART_MAIN);
  lv_obj_set_style_pad_hor(b, 6, LV_PART_MAIN);
  lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, "Time zone not set - tap to choose");
  lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(0xFFE2A8), LV_PART_MAIN);
  lv_obj_center(l);
  return b;
}
static lv_obj_t* s_ax_home_tz = nullptr;
// Home (the APEX tile grid): the banner floats over the bottom of the grid.
static void apexTzBannerHome(lv_obj_t* root) {
  s_ax_home_tz = nullptr;
  if (!root || !apexTzNeedsChoice()) return;
  const lv_coord_t w = lv_obj_get_width(root) - 16;
  s_ax_home_tz = apexTzBannerMake(root, w);
  lv_obj_add_flag(s_ax_home_tz, LV_OBJ_FLAG_FLOATING);
  lv_obj_align(s_ax_home_tz, LV_ALIGN_BOTTOM_MID, 0, -4);
  lv_obj_add_event_cb(s_ax_home_tz, apexTzBannerTapCb, LV_EVENT_CLICKED, nullptr);
}
// The Map tab (0.4.1 field bug 3: the banner was on Home only). In the tab page, like the map's
// own buttons (the canvas behind the tabview gets no touch), just above the coordinates line.
static lv_obj_t* s_ax_map_tz = nullptr;
static void apexTzBannerMap() {
  if (s_ax_map_tz && !lv_obj_is_valid(s_ax_map_tz)) s_ax_map_tz = nullptr;
  lv_obj_t* tab = (s_map_info_lbl && lv_obj_is_valid(s_map_info_lbl)) ? lv_obj_get_parent(s_map_info_lbl) : nullptr;
  const bool want = tab && apexTzNeedsChoice();
  if (s_ax_map_tz && (!want || lv_obj_get_parent(s_ax_map_tz) != tab)) { lv_obj_del(s_ax_map_tz); s_ax_map_tz = nullptr; }
  if (!want || s_ax_map_tz) return;
  s_ax_map_tz = apexTzBannerMake(tab, LV_MIN((lv_coord_t)(lv_obj_get_width(tab) - 16), (lv_coord_t)260));
  lv_obj_add_flag(s_ax_map_tz, LV_OBJ_FLAG_FLOATING);
  lv_obj_align(s_ax_map_tz, LV_ALIGN_BOTTOM_MID, 0, -24);
  lv_obj_add_event_cb(s_ax_map_tz, apexTzBannerTapCb, LV_EVENT_CLICKED, nullptr);
}
static void apexTzBannerRefresh() {
  if (s_ax_home_tz && !lv_obj_is_valid(s_ax_home_tz)) s_ax_home_tz = nullptr;
  if (s_ax_home_tz && !apexTzNeedsChoice()) { lv_obj_del(s_ax_home_tz); s_ax_home_tz = nullptr; }
  apexTzBannerMap();
}

// "Set time zone to <zone>?" once per power-on, with a GPS fix and no zone chosen.
static lv_obj_t* s_ax_tzq = nullptr;
static uint8_t s_ax_tzq_zone = 0;
static void apexTzAskClose() { if (s_ax_tzq) { lv_obj_del(s_ax_tzq); s_ax_tzq = nullptr; } }
static void apexTzAskYesCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexTzAskClose();
  touchPrefsSetTimezone(s_ax_tzq_zone);
  apexTzSetConfirmed(true);
  applyTimeOffsetNow();
  apexTzBannerRefresh();
  if (g_lv.task) { char m[80]; snprintf(m, sizeof m, "Time zone: %s", TimeZones::label(s_ax_tzq_zone)); g_lv.task->showAlert(m, 1600); }
}
static void apexTzAskOtherCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexTzAskClose();
  apexTzOpenPicker();
}
static void apexTzAsk(uint8_t zone) {
  apexTzAskClose();
  s_ax_tzq_zone = zone;
  const lv_coord_t sw = lv_disp_get_hor_res(nullptr), sh = lv_disp_get_ver_res(nullptr);
  s_ax_tzq = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(s_ax_tzq);
  lv_obj_set_size(s_ax_tzq, sw, sh - STATUSBAR_H);
  lv_obj_set_pos(s_ax_tzq, 0, STATUSBAR_H);
  lv_obj_set_style_bg_color(s_ax_tzq, lv_color_black(), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s_ax_tzq, LV_OPA_50, LV_PART_MAIN);
  lv_obj_add_flag(s_ax_tzq, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* card = lv_obj_create(s_ax_tzq);
  lv_obj_remove_style_all(card);
  lv_obj_set_size(card, LV_MIN((lv_coord_t)(sw - 24), (lv_coord_t)280), LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(card, lv_color_hex(COLOR_PANEL), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_color(card, lv_color_hex(AX_CYAN), LV_PART_MAIN);
  lv_obj_set_style_border_width(card, 1, LV_PART_MAIN);
  lv_obj_set_style_radius(card, 10, LV_PART_MAIN);
  lv_obj_set_style_pad_all(card, 10, LV_PART_MAIN);
  lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(card, 8, LV_PART_MAIN);
  lv_obj_center(card);
  char m[120];
  snprintf(m, sizeof m, "GPS found your position.\nSet time zone to %s?", TimeZones::label(zone));
  lv_obj_t* l = lv_label_create(card);
  lv_label_set_text(l, m);
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(l, lv_pct(100));
  lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  lv_obj_t* br = lv_obj_create(card);
  lv_obj_remove_style_all(br);
  lv_obj_set_size(br, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(br, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(br, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  auto btn = [&](const char* t, lv_event_cb_t cb, bool primary) {
    lv_obj_t* b = lv_btn_create(br);
    if (primary) stylePrimary(b); else styleButton(b);
    lv_obj_set_size(b, primary ? 90 : 140, 32);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* bl = lv_label_create(b);
    lv_label_set_text(bl, t);
    lv_obj_center(bl);
  };
  btn("Choose another", apexTzAskOtherCb, false);
  btn("Yes", apexTzAskYesCb, true);
}

// Replaces 0.4.0's silent pick: ask, once per power-on.
static void apexTzGpsAskTick() {
  static bool asked = false;
  static uint32_t last = 0;
  if (asked || millis() - last < 5000) return;
  last = millis();
  // Home's tile grid counts as a popup: only something over it (or any other popup) waits.
  const bool covered = s_appdrawer_root ? appDrawerCovered() : anyPopupOpen();
  if (!apexTzNeedsChoice() || !g_lv.task || s_setup_root || covered || s_ax_tzq) return;
  if (g_lv.task->isManualLock() || g_lv.task->isScreenOff()) return;
  double la = 0, lo = 0;
#if defined(WADA_WEB)
  if (getenv("APEX_SIM_TZASK")) { la = 25.77; lo = -80.19; }
  else
#endif
  {
    if (!g_lv.task->getGpsFix()) return;
    la = g_lv.task->getNodeLat(); lo = g_lv.task->getNodeLon();
  }
  if (la == 0.0 && lo == 0.0) return;
  bool exact = false;
  const uint8_t z = ApexTime::suggest(la, lo, &exact);
  asked = true;
  if (!exact) return;   // no sure guess: the banner stays
  apexTzAsk(z);
}

// ======================================================================
// Lock screen (0.4.1): zone after the date, status row, notifications
// ======================================================================
static apexnotes::Feed s_ax_feed;

static uint32_t apexNowEpoch() {
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  const uint32_t t = rtc ? rtc->getCurrentTime() : 0;
  return t ? t : millis() / 1000u;
}
// Events for the lock screen list (DMs and channel posts come from the inbox).
static void apexNotePush(apexnotes::Kind k, const char* title, const char* text) {
  s_ax_feed.push(k, apexNowEpoch(), title, text);
}

// Low battery (own) and team members' low radio batteries, checked once a minute.
static void apexNotesTick() {
  static uint32_t last = 0;
  if (millis() - last < 60000u && last) return;
  last = millis();
#if CAP_BATTERY
  {
    static bool low = false;
    const uint16_t mv = batteryMvSmoothed();
    const int pct = mv ? batteryPercentFromMv(mv) : -1;
    const bool chg = mv && batteryIsCharging(mv);
    if (pct >= 0 && !chg && pct <= 15 && !low) {
      low = true;
      char t[32]; snprintf(t, sizeof t, "%d%% left - charge soon", pct);
      apexNotePush(apexnotes::kBattery, "Battery low", t);
    } else if (pct > 25 || chg) low = false;
  }
#endif
  {
    static uint32_t warned = 0;   // one bit per team slot
    apex::TeamTable& t = apex::teamTable();
    for (int i = 0; i < apex::TEAM_MAX && i < 32; ++i) {
      const apex::TeamMember& m = t.at(i);
      if (!m.used || !m.heard_ms) { warned &= ~(1u << i); continue; }
      const uint16_t mv = apex::mvFromBattByte(m.radio_batt);
      const int pct = mv ? apexBattPct(mv) : -1;
      if (pct >= 0 && pct <= 15) {
        if (!(warned & (1u << i))) {
          warned |= 1u << i;
          char title[28]; snprintf(title, sizeof title, "%s", m.alias[0] ? m.alias : m.name);
          char text[40]; snprintf(text, sizeof text, "team: radio battery %d%%", pct);
          apexNotePush(apexnotes::kTeam, title, text);
        }
      } else if (pct > 25) warned &= ~(1u << i);
    }
  }
}

#if CAP_LOCK_SCREEN
static lv_obj_t* s_ax_lk_tz = nullptr;       // "EST" after the date
static lv_obj_t* s_ax_lk_row = nullptr;      // the status row
static lv_obj_t* s_ax_lk_gps = nullptr;
static lv_obj_t* s_ax_lk_mail = nullptr;
static lv_obj_t* s_ax_lk_prev = nullptr;
static lv_obj_t* s_ax_lk_bt = nullptr;
static lv_obj_t* s_ax_lk_wifi = nullptr;
static lv_obj_t* s_ax_lk_batt = nullptr;
static lv_obj_t* s_ax_lk_notes = nullptr;
static lv_obj_t* s_ax_lk_banner = nullptr;
static uint32_t  s_ax_lk_sig = 0;
static bool      s_ax_lk_ok = false;
static apexnotes::Note s_ax_lk_shown[3];
static int       s_ax_lk_n = 0;
static int       s_ax_lk_pick = -1;          // the tapped notification (opens after unlock)
static bool      s_ax_lk_tz_pick = false;    // the banner was tapped
static apexnotes::Note s_ax_lk_pending;      // what to open after unlock
static bool      s_ax_lk_has_pending = false;
static lv_coord_t s_ax_lk_note_h = 18;
static lv_coord_t s_ax_lk_w = 280;

static void apexLockNoteTapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  if (i < 0 || i >= s_ax_lk_n) return;
  s_ax_lk_pick = (s_ax_lk_pick == i) ? -1 : i;
  s_ax_lk_tz_pick = false;
  s_ax_lk_ok = false;   // redraw with the highlight
  if (g_lv.task) { g_lv.task->lockscreenReveal(); if (s_ax_lk_pick >= 0) g_lv.task->showAlert("Unlock to open it", 1100); }
}
static void apexLockBannerTapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax_lk_tz_pick = true;
  s_ax_lk_pick = -1;
  s_ax_lk_ok = false;
  if (g_lv.task) { g_lv.task->lockscreenReveal(); g_lv.task->showAlert("Unlock to choose the time zone", 1300); }
}

static const char* apexNoteIcon(apexnotes::Kind k) {
  switch (k) {
    case apexnotes::kDm: return UI_ICON_MAIL;
    case apexnotes::kChannel: return UI_ICON_HASH;
    case apexnotes::kTeam: return UI_ICON_USERS;
    case apexnotes::kBattery: return UI_ICON_BATTERY_LOW;
    case apexnotes::kMapDone: return UI_ICON_MAP;
  }
  return UI_ICON_MAIL;
}
static uint32_t apexNoteColor(apexnotes::Kind k) {
  switch (k) {
    case apexnotes::kBattery: return AX_RED;
    case apexnotes::kTeam: return AX_AMBER;
    case apexnotes::kMapDone: return AX_GREEN;
    default: return AX_CYAN;
  }
}

// Unread conversations as notes (newest first), with or without the message text.
static int apexLockConvNotes(apexnotes::Note* out, int cap) {
  if (!g_lv.task || g_lv.task->getUnreadTotal() <= 0) return 0;
  int idx[UITask::MAX_UI_THREADS];
  const int n = g_lv.task->getCombinedInboxCount(idx, UITask::MAX_UI_THREADS);
  const bool prev = touchPrefsGetLockPreviews();
  int k = 0;
  for (int i = 0; i < n && k < cap; ++i) {
    bool ch = false; uint16_t un = 0; uint32_t ts = 0;
    char nm[UITask::MAX_THREAD_NAME + 1];
    if (!g_lv.task->getThreadInfo(idx[i], ch, un, ts, nm, sizeof nm) || !un) continue;
    char title[40];
    copyUtf8ReplacingMissingGlyphs(&g_font_semi_12, title, sizeof title, threadShownName(idx[i], nm));
    char text[96] = "";
    if (prev) {
      char sender[UITask::MAX_SENDER_NAME + 1] = "", body[80] = "";
      bool mine = false;
      if (g_lv.task->getThreadLastMessage(idx[i], sender, sizeof sender, body, sizeof body, &mine)) {
        char raw[112];
        if (mine) snprintf(raw, sizeof raw, "You: %s", body);
        else if (ch && sender[0]) snprintf(raw, sizeof raw, "%s: %s", senderShownName(sender), body);
        else snprintf(raw, sizeof raw, "%s", body);
        copyUtf8ReplacingMissingGlyphs(&g_font_12, text, sizeof text, raw);
      }
    } else {
      snprintf(text, sizeof text, un == 1 ? "1 new message" : "%u new messages", (unsigned)un);
    }
    apexnotes::set(out[k], ch ? apexnotes::kChannel : apexnotes::kDm, ts, title, text, idx[i]);
    ++k;
  }
  return k;
}

static void apexLockGpsDrawCb(lv_event_t* e) { apexGpsGlyphDrawCb(e); }

static lv_obj_t* apexLockIcon(lv_obj_t* parent, const char* icon, uint32_t col) {
  lv_obj_t* l = lv_label_create(parent);
  lv_label_set_text(l, icon);
  lv_obj_set_style_text_font(l, &ui_icons_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(col), LV_PART_MAIN);
  return l;
}

// Called at the end of lockscreenShow(): re-lay the view (smaller mark, a status row,
// notifications in place of the two unread cards) and add the 0.4.1 parts.
static void apexLockAugment() {
  if (!s_lock_body || !s_lock_clock || !s_lock_date) return;
  const LockInk& k = s_lock_ink;
  const lv_coord_t sw = lv_disp_get_hor_res(nullptr), sh = lv_disp_get_ver_res(nullptr);
  const lv_font_t* fclk = lockClockFont();
  const lv_coord_t clk_h = lv_font_get_line_height(fclk);
  const lv_coord_t date_h = lv_font_get_line_height(&g_font_semi_12);
  const lv_coord_t row_h = lv_font_get_line_height(&ui_icons_16);
  const lv_coord_t cap_h = lv_font_get_line_height(&g_font_12);
  s_ax_lk_note_h = (lv_coord_t)(LV_MAX(lv_font_get_line_height(&g_font_semi_12), row_h) + 2);
  s_ax_lk_w = LV_MIN((lv_coord_t)(sw - 2 * SC(14)), SC(292));
  const bool banner = apexTzNeedsChoice();
  const lv_coord_t banner_h = banner ? (lv_coord_t)(cap_h + 6) : 0;
  const lv_coord_t mark_h = SC(30), mark_w = (lv_coord_t)(mark_h * 174 / 110);
  const lv_coord_t spark_h = SC(14);
  const lv_coord_t notes_h = (lv_coord_t)(3 * s_ax_lk_note_h + 2 * 2);
  const lv_coord_t act_h = (lv_coord_t)(cap_h + 2 + spark_h);
  const lv_coord_t zone_h = LV_MAX(notes_h, act_h);
  const lv_coord_t hint_h = (lv_coord_t)(lv_font_get_line_height(&g_font_12) + 4);
  lv_coord_t y = 6;
  if (banner) {
    s_ax_lk_banner = apexTzBannerMake(s_lock_body, s_ax_lk_w);
    lv_obj_align(s_ax_lk_banner, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_add_event_cb(s_ax_lk_banner, apexLockBannerTapCb, LV_EVENT_CLICKED, nullptr);
    y += banner_h + 3;
  }
  const lv_coord_t content = mark_h + 3 + clk_h + 1 + date_h + 5 + row_h + 6 + zone_h;
  const lv_coord_t spare = (lv_coord_t)(sh - y - hint_h - 6 - content);
  if (spare > 0) y += spare / 3;
  lv_obj_set_size(s_lock_mark, mark_w, mark_h);
  lv_obj_align(s_lock_mark, LV_ALIGN_TOP_MID, 0, y);
  y += mark_h + 3;
  s_lock_clock_mid = (lv_coord_t)(y + clk_h / 2);
  y += clk_h + 1;
  lv_obj_align(s_lock_date, LV_ALIGN_TOP_MID, 0, y);
  s_lock_date_avail = 0;   // one line: the zone goes beside it
  s_ax_lk_tz = lv_label_create(s_lock_body);
  lv_label_set_text(s_ax_lk_tz, "");
  lv_obj_set_style_text_font(s_ax_lk_tz, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_ax_lk_tz, lv_color_hex(banner ? AX_AMBER : k.ter), LV_PART_MAIN);
  y += date_h + 5;

  // Status row: GPS, unread + last message, Bluetooth, Wi-Fi, battery.
  s_ax_lk_row = lv_obj_create(s_lock_body);
  lv_obj_remove_style_all(s_ax_lk_row);
  lv_obj_clear_flag(s_ax_lk_row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(s_ax_lk_row, s_ax_lk_w, row_h);
  lv_obj_set_flex_flow(s_ax_lk_row, LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(s_ax_lk_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(s_ax_lk_row, SC(6), LV_PART_MAIN);
  lv_obj_align(s_ax_lk_row, LV_ALIGN_TOP_MID, 0, y);
#if CAP_GPS
  s_ax_lk_gps = apexLockIcon(s_ax_lk_row, UI_ICON_SATELLITE, k.sub);
  lv_obj_set_style_pad_right(s_ax_lk_gps, 7, LV_PART_MAIN);
  lv_obj_add_event_cb(s_ax_lk_gps, apexLockGpsDrawCb, LV_EVENT_DRAW_POST_END, nullptr);
  lv_obj_add_event_cb(s_ax_lk_gps, apexGpsGlyphExtCb, LV_EVENT_REFR_EXT_DRAW_SIZE, nullptr);
  lv_obj_refresh_ext_draw_size(s_ax_lk_gps);
#endif
  s_ax_lk_mail = apexLockIcon(s_ax_lk_row, UI_ICON_MAIL, k.ter);   // envelope; the count + last message follow
  s_ax_lk_prev = lv_label_create(s_ax_lk_row);
  lv_label_set_long_mode(s_ax_lk_prev, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_font(s_ax_lk_prev, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_ax_lk_prev, lv_color_hex(k.sub), LV_PART_MAIN);
  lv_obj_set_style_max_width(s_ax_lk_prev, (lv_coord_t)(s_ax_lk_w / 2), LV_PART_MAIN);
  lv_obj_set_height(s_ax_lk_prev, cap_h);
  lv_label_set_text(s_ax_lk_prev, "");
  s_ax_lk_bt = apexLockIcon(s_ax_lk_row, UI_ICON_BLUETOOTH, k.sub);
  s_ax_lk_wifi = apexLockIcon(s_ax_lk_row, UI_ICON_WIFI, k.sub);
  s_ax_lk_batt = lv_label_create(s_ax_lk_row);
  lv_obj_set_style_text_font(s_ax_lk_batt, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_ax_lk_batt, lv_color_hex(k.sub), LV_PART_MAIN);
  lv_label_set_text(s_ax_lk_batt, "");
  y += row_h + 6;

  // The zone below: the activity line, or the notifications when there are any.
  const lv_coord_t act_w = s_ax_lk_w;
  const lv_coord_t act_x = (lv_coord_t)((sw - act_w) / 2);
  s_lock_act_w = act_w;
  s_lock_act_stack = false;
  lv_obj_align(s_lock_cap, LV_ALIGN_TOP_LEFT, act_x, y);
  lv_obj_align(s_lock_heard, LV_ALIGN_TOP_RIGHT, -act_x, y);
  lv_obj_set_size(s_lock_spark, act_w, spark_h);
  lv_obj_set_pos(s_lock_spark, act_x, (lv_coord_t)(y + cap_h + 2));
  s_ax_lk_notes = lv_obj_create(s_lock_body);
  lv_obj_remove_style_all(s_ax_lk_notes);
  lv_obj_clear_flag(s_ax_lk_notes, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(s_ax_lk_notes, s_ax_lk_w, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(s_ax_lk_notes, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(s_ax_lk_notes, 2, LV_PART_MAIN);
  lv_obj_align(s_ax_lk_notes, LV_ALIGN_TOP_MID, 0, y);
  if (s_lock_unread) lv_obj_add_flag(s_lock_unread, LV_OBJ_FLAG_HIDDEN);   // the notifications take their place
  if (s_lock_batt) lv_obj_add_flag(s_lock_batt, LV_OBJ_FLAG_HIDDEN);       // the % is in the status row
  if (s_lock_hint) lv_obj_align(s_lock_hint, LV_ALIGN_BOTTOM_MID, 0, -6);
  s_ax_lk_ok = false;
  s_ax_lk_pick = -1;
  s_ax_lk_tz_pick = false;
  lockscreenUpdateClock();
}

static void apexLockNotesBuild() {
  const LockInk& k = s_lock_ink;
  lv_obj_clean(s_ax_lk_notes);
  for (int i = 0; i < s_ax_lk_n; ++i) {
    const apexnotes::Note& n = s_ax_lk_shown[i];
    const bool sel = i == s_ax_lk_pick;
    lv_obj_t* r = lv_obj_create(s_ax_lk_notes);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, s_ax_lk_w, s_ax_lk_note_h);
    lv_obj_clear_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r, NAV_SKIP_FLAG);
    lv_obj_set_style_radius(r, 6, LV_PART_MAIN);
    lv_obj_set_style_bg_color(r, lv_color_hex(sel ? 0x0E3A48 : k.card), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(r, k.paper ? LV_OPA_TRANSP : (lv_opa_t)(sel ? LV_OPA_COVER : 200), LV_PART_MAIN);
    lv_obj_set_style_border_color(r, lv_color_hex(sel ? AX_CYAN : k.border), LV_PART_MAIN);
    lv_obj_set_style_border_width(r, 1, LV_PART_MAIN);
    lv_obj_add_event_cb(r, apexLockNoteTapCb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_t* ic = apexLockIcon(r, apexNoteIcon(n.kind), apexNoteColor(n.kind));
    lv_obj_align(ic, LV_ALIGN_LEFT_MID, 4, 0);
    char when[8] = "";
    if (n.ts > ClockFloorRTC::MIN_VALID_EPOCH) {
      const time_t tt = (time_t)n.ts; struct tm l; localtime_r(&tt, &l);
      fmtClockHM(when, sizeof when, &l);
    }
    lv_obj_t* tl = lv_label_create(r);
    lv_label_set_text(tl, when);
    lv_obj_set_style_text_font(tl, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(tl, lv_color_hex(k.ter), LV_PART_MAIN);
    lv_obj_align(tl, LV_ALIGN_RIGHT_MID, -5, 0);
    const lv_coord_t tw = lv_txt_get_width(when, strlen(when), &g_font_12, 0, LV_TEXT_FLAG_NONE);
    const lv_coord_t x = (lv_coord_t)(4 + lv_font_get_line_height(&ui_icons_16) + 4);
    const lv_coord_t room = (lv_coord_t)(s_ax_lk_w - x - tw - 12);
    const lv_coord_t nfull = lv_txt_get_width(n.title, strlen(n.title), &g_font_semi_12, 0, LV_TEXT_FLAG_NONE);
    const lv_coord_t nw = LV_MAX((lv_coord_t)24, LV_MIN(nfull, n.text[0] ? (lv_coord_t)(room * 2 / 5) : room));
    lv_obj_t* nl = lv_label_create(r);
    lv_label_set_text(nl, n.title);
    lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(nl, &g_font_semi_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(nl, lv_color_hex(k.text), LV_PART_MAIN);
    lv_obj_set_size(nl, nw, lv_font_get_line_height(&g_font_semi_12));
    lv_obj_align(nl, LV_ALIGN_LEFT_MID, x, 0);
    if (n.text[0] && room - nw - 6 > 20) {
      lv_obj_t* pl = lv_label_create(r);
      lv_label_set_text(pl, n.text);
      lv_label_set_long_mode(pl, LV_LABEL_LONG_DOT);
      lv_obj_set_style_text_font(pl, &g_font_12, LV_PART_MAIN);
      lv_obj_set_style_text_color(pl, lv_color_hex(k.sub), LV_PART_MAIN);
      lv_obj_set_size(pl, (lv_coord_t)(room - nw - 6), lv_font_get_line_height(&g_font_12));
      lv_obj_align(pl, LV_ALIGN_LEFT_MID, (lv_coord_t)(x + nw + 6), 0);
    }
  }
}

// 1 Hz while the lock screen is up (serviceLockscreen).
static void apexLockRefresh() {
  if (!s_ax_lk_row || !s_lock_root) return;
  const LockInk& k = s_lock_ink;
  // The zone after the date.
  if (s_ax_lk_tz && s_lock_date) {
    char z[16] = "";
    if (apexTzNeedsChoice()) snprintf(z, sizeof z, "UTC?");
    else {
      const time_t tt = time(nullptr); struct tm l; localtime_r(&tt, &l);
      strftime(z, sizeof z, "%Z", &l);
    }
    setLabelIfChanged(s_ax_lk_tz, z);
    lv_obj_align_to(s_ax_lk_tz, s_lock_date, LV_ALIGN_OUT_RIGHT_MID, 6, 0);
  }
  // Status row.
#if CAP_GPS
  if (s_ax_lk_gps) {
    const ApexGpsNow g = apexGpsNow();
    lv_obj_set_style_text_color(s_ax_lk_gps, lv_color_hex(apexGpsGlyphColor(g.st)), LV_PART_MAIN);
    lv_obj_invalidate(s_ax_lk_gps);
  }
#endif
  const int unread = g_lv.task ? g_lv.task->getUnreadTotal() : 0;
  {
    lv_obj_set_style_text_color(s_ax_lk_mail, lv_color_hex(unread ? AX_CYAN : k.ter), LV_PART_MAIN);
    char pv[120] = "";
    apexnotes::Note last;
    if (unread > 0 && apexLockConvNotes(&last, 1) == 1) {
      if (touchPrefsGetLockPreviews()) snprintf(pv, sizeof pv, "%d \xC2\xB7 %s: %s", unread, last.title, last.text);
      else snprintf(pv, sizeof pv, "%d \xC2\xB7 %s", unread, last.title);
    } else snprintf(pv, sizeof pv, "%d", unread);
    setLabelIfChanged(s_ax_lk_prev, pv);
    lv_obj_set_style_text_color(s_ax_lk_prev, lv_color_hex(unread ? k.text : k.ter), LV_PART_MAIN);
  }
  bool wifi = false, ble = false;
#if defined(ESP32) && defined(MULTI_TRANSPORT_COMPANION)
  wifi = WiFi.status() == WL_CONNECTED;
  ble = g_lv.task && g_lv.task->hasBleCapability() && g_lv.task->isBleEnabled();
#endif
#if defined(WADA_WEB)
  if (getenv("APEX_SIM_GPS")) { wifi = true; ble = true; }
#endif
  if (ble) lv_obj_clear_flag(s_ax_lk_bt, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_ax_lk_bt, LV_OBJ_FLAG_HIDDEN);
  if (wifi) lv_obj_clear_flag(s_ax_lk_wifi, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(s_ax_lk_wifi, LV_OBJ_FLAG_HIDDEN);
  {
    const uint16_t mv = batteryMvSmoothed();
    const bool chg = mv && batteryIsCharging(mv);
    int pct = mv ? batteryPercentFromMv(mv) : -1;
#if defined(WADA_WEB)
    if (getenv("APEX_SIM_GPS")) pct = 86;
#endif
    char b[24];
    if (chg) snprintf(b, sizeof b, LV_SYMBOL_CHARGE " charging");
    else if (pct >= 0) snprintf(b, sizeof b, "%d%%", pct);
    else b[0] = 0;
    setLabelIfChanged(s_ax_lk_batt, b);
    lv_obj_set_style_text_color(s_ax_lk_batt, lv_color_hex(!chg && pct >= 0 && pct <= 15 ? AX_RED : k.sub), LV_PART_MAIN);
  }
  // Notifications: the 3 newest of the events and the unread conversations.
  apexnotes::Note conv[3];
  const int nc = apexLockConvNotes(conv, 3);
  apexnotes::Note top[3];
  const int n = apexnotes::newest(s_ax_feed, conv, nc, top, 3);
  uint32_t sig = 2166136261u ^ (uint32_t)n ^ ((uint32_t)(s_ax_lk_pick + 1) << 8) ^ (touchPrefsGetLockPreviews() ? 0x10000u : 0u);
  for (int i = 0; i < n; ++i) {
    sig = (sig ^ top[i].ts) * 16777619u;
    sig = (sig ^ (uint32_t)top[i].kind ^ ((uint32_t)top[i].thread << 4)) * 16777619u;
    for (const char* p = top[i].text; *p; ++p) sig = (sig ^ (uint8_t)*p) * 16777619u;
  }
  if (!s_ax_lk_ok || sig != s_ax_lk_sig) {
    s_ax_lk_ok = true;
    s_ax_lk_sig = sig;
    s_ax_lk_n = n;
    for (int i = 0; i < n; ++i) s_ax_lk_shown[i] = top[i];
    if (s_ax_lk_pick >= n) s_ax_lk_pick = -1;
    apexLockNotesBuild();
    const bool notes = n > 0;
    for (lv_obj_t* o : { s_lock_cap, s_lock_heard, s_lock_spark }) {
      if (!o) continue;
      if (notes) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    }
  }
  if (s_ax_lk_banner && lv_obj_is_valid(s_ax_lk_banner))
    lv_obj_set_style_border_color(s_ax_lk_banner, lv_color_hex(s_ax_lk_tz_pick ? AX_CYAN : AX_AMBER), LV_PART_MAIN);
}

// lockscreenHide(): what was picked opens after the unlock; the children went with the root.
static void apexLockHidden() {
  s_ax_lk_has_pending = false;
  if (s_ax_lk_pick >= 0 && s_ax_lk_pick < s_ax_lk_n) { s_ax_lk_pending = s_ax_lk_shown[s_ax_lk_pick]; s_ax_lk_has_pending = true; }
  const bool tz = s_ax_lk_tz_pick;
  s_ax_lk_tz = s_ax_lk_row = s_ax_lk_gps = s_ax_lk_mail = s_ax_lk_prev = s_ax_lk_bt = s_ax_lk_wifi = s_ax_lk_batt = nullptr;
  s_ax_lk_notes = s_ax_lk_banner = nullptr;
  s_ax_lk_ok = false;
  s_ax_lk_pick = -1;
  s_ax_lk_tz_pick = false;
  s_ax_lk_n = 0;
  if (tz) { s_ax_lk_has_pending = false; lv_async_call([](void*) { apexTzOpenPicker(); }, nullptr); }
}
// UITask::unlockScreen(), after the overlay is gone: open what was tapped; the list is seen.
static void apexLockUnlocked() {
  s_ax_feed.clear();
  if (!s_ax_lk_has_pending) return;
  s_ax_lk_has_pending = false;
  const apexnotes::Note n = s_ax_lk_pending;
  switch (n.kind) {
    case apexnotes::kDm:
    case apexnotes::kChannel:
      if (n.thread >= 0) { goToTab(CHAT_INBOX_TAB_INDEX); openThreadDetailByIdx(n.thread, n.kind == apexnotes::kChannel); }
      break;
    case apexnotes::kTeam: openSettingsCategory(CAT_APEX_TEAM); break;
    case apexnotes::kMapDone: openSettingsCategory(CAT_APEX_MAPS); break;
    case apexnotes::kBattery: openSettingsCategory(CAT_BATTERY); break;
  }
}
#endif  // CAP_LOCK_SCREEN

// ======================================================================
// Map (tab and Home tile): the GPS state when there is no fix
// ======================================================================
// The map tab's bottom-left corner: "last known · GPS 3/9" while searching.
static bool apexMapInfoCorner(char* b, size_t cap, bool have_pos) {
#if CAP_GPS
  const ApexGpsNow g = apexGpsNow();
  if (g.st == apexgps::kFix || g.st == apexgps::kOff) return false;
  char c[16]; apexGpsCounts(g, c, sizeof c);
  if (g.st == apexgps::kSearching) {
    if (have_pos) snprintf(b, cap, "last known \xC2\xB7 GPS %s", c);
    else snprintf(b, cap, "GPS %s - go outside", c);
  } else if (g.st == apexgps::kFailed) snprintf(b, cap, have_pos ? "last known \xC2\xB7 no GPS" : "GPS not answering");
  else return false;
  return true;
#else
  (void)b; (void)cap; (void)have_pos;
  return false;
#endif
}
// The map's placeholder when there is no position at all.
static bool apexMapNoCenterText(char* b, size_t cap) {
#if CAP_GPS
  char s[80];
  if (!apexGpsNoFixText(s, sizeof s, true)) return false;
  snprintf(b, cap, "%s\n\nOr set your location by hand\nin Settings > Profile.", s);
  return true;
#else
  (void)b; (void)cap;
  return false;
#endif
}

// ======================================================================
// Tick (about 1 s, from apexV04Tick) and the fast animation timer
// ======================================================================
static lv_timer_t* s_ax41_anim = nullptr;
static void apexV041AnimCb(lv_timer_t*) {
#if CAP_GPS
  if (!g_lv.task || g_lv.task->isScreenOff()) return;
  const ApexGpsNow g = apexGpsNow();
  if (g.st != apexgps::kSearching) return;
  if (g_statusbar.gps_icon && !lv_obj_has_flag(g_statusbar.gps_icon, LV_OBJ_FLAG_HIDDEN)) lv_obj_invalidate(g_statusbar.gps_icon);
#if CAP_LOCK_SCREEN
  if (s_ax_lk_gps) lv_obj_invalidate(s_ax_lk_gps);
#endif
  if (s_ax_gp_glyph && lv_obj_is_valid(s_ax_gp_glyph)) lv_obj_invalidate(s_ax_gp_glyph);
#endif
}

// "GPS locked (n sats)": once, the first time a fix arrives after the GPS is switched on
// (or Restart GPS search); never again for the battery saver's wakes.
static void apexGpsLockToast() {
#if CAP_GPS
  if (s_ax_gps_lock_toasted || !g_lv.task) return;
  const ApexGpsNow g = apexGpsNow();
  if (g.st != apexgps::kFix || g.held) return;
  s_ax_gps_lock_toasted = true;
  char b[40];
  if (g.used > 0) snprintf(b, sizeof b, "GPS locked (%d sats)", g.used);
  else snprintf(b, sizeof b, "GPS locked");
  g_lv.task->showAlert(b, 1800);
#endif
}

// The clock's zone must stay the chosen one. 0.4.1 field bug 3: a fresh install with a zone set
// showed UTC. Anything that leaves the C library's TZ different from the saved zone (a library
// time call, an SNTP restart) is put right within 10 s, and logged once.
static void apexTzKeep() {
  static uint32_t last = 0;
  if (millis() - last < 10000u) return;
  last = millis();
  char want[64];
  touchPrefsBuildLocalTz(want, sizeof want);
  const char* have = getenv("TZ");
  if (have && !strcmp(have, want)) return;
  static bool logged = false;
#if !defined(WADA_WEB)
  if (!logged) { logged = true; Serial.printf("[apex] TZ was '%s', set back to '%s'\n", have ? have : "(unset)", want); }
#else
  (void)logged;
#endif
  setenv("TZ", want, 1);
  tzset();
}

static void apexV041Tick() {
  apexTzKeep();
  if (!s_ax41_anim) s_ax41_anim = lv_timer_create(apexV041AnimCb, 140, nullptr);
  apexTzGpsAskTick();
  apexTzBannerRefresh();
  apexNotesTick();
#if CAP_GPS
  apexGpsLockToast();
  apexGpsPageRefresh();
  // The map tab follows the search (the sat count moves).
  if (s_map_canvas && getActiveTab() == MAP_TAB_INDEX && g_lv.task && !g_lv.task->getGpsFix()) refreshMapInfoLabel();
#endif
}

#if defined(WADA_WEB)
// Simulator screenshots: APEX_SIM_PAGE = lock | gps | home | map-nofix (APEX_SIM_GPS sets the state).
static bool apexSim41Open(const char* pg) {
  if (!strcmp(pg, "gps")) { closeAppDrawer(); openSettingsCategory(CAT_GPS); return true; }
  if (!strcmp(pg, "home")) { return true; }
#if CAP_LOCK_SCREEN
  if (!strcmp(pg, "lock")) {
    apexNotePush(apexnotes::kMapDone, "Map ready", "Miami-Dade County, FL");
    apexNotePush(apexnotes::kTeam, "Bravo-2", "team: radio battery 12%");
    lockscreenShow();
    return true;
  }
#endif
  if (!strcmp(pg, "map-nofix")) {
    closeAppDrawer();
    goToTab(MAP_TAB_INDEX);
    return true;
  }
  return false;
}
#endif

static void apexNoteMapDone(const char* text) { apexNotePush(apexnotes::kMapDone, "Map ready", text); }
