// APEX Mesh OS 0.4.6: the map + UX update from the 0.4.4 drive test (MIT).
//  - the overview map is drawn gray, the downloaded regions in full color (ApexUx.h rules)
//  - big [+] / [-] in the bottom-left corner, no slider; inside a region zoom goes to 19
//    (enlarged past the region's own depth, "Detail limit" hint), outside it stops at 7
//  - Locate (centre on me + Locate zoom + Follow on), Re-center after a drag or zoom by hand,
//    a blue dot with a heading arrow and an accuracy circle
//  - Settings > Offline maps: Locate zoom (Close / Medium / Far)
//  - one owner for the screen brightness: wake always restores the saved level; Auto-dim
//    (off by default) + Dim after, in Settings > Display and Quick Settings
//  - the chat privacy chip in the header (tap: what it means)
//  - GPS details (basic): the Home GPS tile and the status bar's GPS icon open it
//  - long-press on a gray state: "Download <State> (size)?"

// ======================================================================
// Preferences (NVS "apex")
// ======================================================================
static bool    s_ax6_loaded = false;
static uint8_t s_ax6_lzoom = apexux::kClose;
static bool    s_ax6_autodim = false;
static uint8_t s_ax6_dim_after = apexux::kDimNever;
static void apexV046Load() {
  if (s_ax6_loaded) return;
  s_ax6_loaded = true;
  Preferences p;
  if (p.begin("apex", true)) {
    s_ax6_lzoom = p.getUChar("lzoom", apexux::kClose);
    s_ax6_autodim = p.getUChar("adim", 0) != 0;
    s_ax6_dim_after = p.getUChar("dafter", apexux::kDimNever);
    p.end();
  }
  if (s_ax6_lzoom > apexux::kFar) s_ax6_lzoom = apexux::kClose;
  if (s_ax6_dim_after > apexux::kDimNever) s_ax6_dim_after = apexux::kDimNever;
}
static void apexV046Save() {
  Preferences p;
  if (!p.begin("apex", false)) return;
  p.putUChar("lzoom", s_ax6_lzoom);
  p.putUChar("adim", s_ax6_autodim ? 1 : 0);
  p.putUChar("dafter", s_ax6_dim_after);
  p.end();
}

// ======================================================================
// Gray overview
// ======================================================================
static bool apexTileGray(uint8_t z) {
#if defined(WADA_WEB)
  return z <= apexux::kOverviewMax;   // simulator: the folder tiles at z0..7 are the overview
#else
  (void)z;
  return s_ax_pm_gray;
#endif
}
static void apexGrayPixels(lv_color_t* px, int n) {
  if (!px) return;
  for (int i = 0; i < n; ++i) {
    const uint32_t c = lv_color_to32(px[i]);
    const uint8_t g = apexux::overviewGray((uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c);
    px[i] = lv_color_make(g, g, g);
  }
}

// ======================================================================
// Locate / Follow / Re-center
// ======================================================================
static apexux::Follow s_ax_follow;
static lv_obj_t* s_ax_recenter_btn = nullptr;
static void apexFollowSync() {
  s_map_follow = s_ax_follow.on;
  if (s_map_follow_btn) {
    if (s_map_follow) lv_obj_add_state(s_map_follow_btn, LV_STATE_CHECKED);
    else              lv_obj_clear_state(s_map_follow_btn, LV_STATE_CHECKED);
  }
  if (s_ax_recenter_btn && lv_obj_is_valid(s_ax_recenter_btn)) {
    if (s_ax_follow.recenter && !s_map_pick_active) { lv_obj_clear_flag(s_ax_recenter_btn, LV_OBJ_FLAG_HIDDEN); lv_obj_move_foreground(s_ax_recenter_btn); }
    else lv_obj_add_flag(s_ax_recenter_btn, LV_OBJ_FLAG_HIDDEN);
  }
}
// The user moved the map (drag, zoom step, pan key, Go to): Follow off, Re-center shows.
static void apexFollowManual() {
  double la, lo;
  s_ax_follow.manual(apexMyPosition(&la, &lo));
  apexFollowSync();
}
// Locate (the GPS button) and Re-center: centre on me at the Locate zoom, Follow on.
static void apexLocate(bool keep_zoom) {
  apexV046Load();
  double la, lo;
  const bool live = apexGpsLive();
  const bool have = apexMyPosition(&la, &lo) && apexmap::valid(la, lo);
  if (!s_ax_follow.locate(live && have, have)) {
    s_ax_follow.manual(false);
    apexFollowSync();
    if (g_lv.task) g_lv.task->showAlert("No position yet: no GPS fix, no mark. Use Mark me here.", 2600);
    return;
  }
  s_map_center_lat = la;
  s_map_center_lon = lo;
  if (!keep_zoom) s_map_zoom = apexux::locateZoom(s_ax6_lzoom, apexPmMaxZoomAt(la, lo));
#if defined(ESP32)
  touchPrefsSetMapZoom(s_map_zoom);
#endif
  s_map_view_inited = true;
  apexFollowSync();
  if (!live && g_lv.task)
    g_lv.task->showAlert(s_ax_man ? "No GPS fix: showing your mark (set by hand)" : "No GPS fix: showing your last GPS fix", 2200);
  renderMapTiles();
  renderMapMarkers();
  refreshMapInfoLabel();
}
static void apexRecenterCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexLocate(false);
}

// ======================================================================
// Map controls: [+] / [-] bottom-left, Re-center bottom-right
// ======================================================================
static constexpr lv_coord_t kAxZoomW = 40, kAxZoomH = 34;
static lv_coord_t apexMapBottomInset() { return 4; }   // the map tab already ends above the tab bar
static void apexZoomButtonsPlace() {
  if (!s_map_btn_zoomin || !s_map_btn_zoomout) return;
  const lv_coord_t bottom = apexMapBottomInset();
  for (lv_obj_t* b : {s_map_btn_zoomin, s_map_btn_zoomout}) {
    lv_obj_set_size(b, kAxZoomW, kAxZoomH);
    lv_obj_set_style_bg_opa(b, LV_OPA_80, LV_PART_MAIN);
    lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
    lv_obj_t* l = lv_obj_get_child(b, 0);
    if (l) { lv_obj_set_style_text_font(l, &g_font_16, LV_PART_MAIN); lv_obj_center(l); }
    lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
  }
  lv_obj_align(s_map_btn_zoomout, LV_ALIGN_BOTTOM_LEFT, 4, -bottom);
  lv_obj_align(s_map_btn_zoomin, LV_ALIGN_BOTTOM_LEFT, 4, -(bottom + kAxZoomH + 4));
  if (s_map_btn_zoomtoggle) lv_obj_add_flag(s_map_btn_zoomtoggle, LV_OBJ_FLAG_HIDDEN);
  if (s_map_zoom_slider) lv_obj_add_flag(s_map_zoom_slider, LV_OBJ_FLAG_HIDDEN);
  // The zoom readout shows beside the buttons for a moment on each step.
  if (s_map_zoom_val) lv_obj_align(s_map_zoom_val, LV_ALIGN_BOTTOM_LEFT, 4 + kAxZoomW + 6, -(bottom + kAxZoomH + 10));
  // The coordinates go right of the buttons, so they never sit under them.
  if (s_map_info_lbl) lv_obj_align(s_map_info_lbl, LV_ALIGN_BOTTOM_LEFT, 4 + kAxZoomW + 6, -bottom);
}
// The right-hand column: gear, Locate, contacts (the old Follow toggle is Locate now).
static void apexRightColumnPlace() {
  const int X = k_map_canvas_w - 32 - 4, H = 32;
  int y = 4 + H;
  for (lv_obj_t* b : {s_map_btn_recenter, s_map_btn_contacts}) {
    if (!b) continue;
    lv_obj_set_pos(b, X, y);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
    y += H;
  }
  if (s_map_follow_btn) lv_obj_add_flag(s_map_follow_btn, LV_OBJ_FLAG_HIDDEN);
  if (s_map_btn_recenter) navSetTip(s_map_btn_recenter, "Locate", "Centre on me and follow");
}
static void apexMapControls6(lv_obj_t* parent) {
  if (!parent) return;
  if (s_ax_recenter_btn && (!lv_obj_is_valid(s_ax_recenter_btn) || lv_obj_get_parent(s_ax_recenter_btn) != parent)) {
    if (lv_obj_is_valid(s_ax_recenter_btn)) lv_obj_del(s_ax_recenter_btn);
    s_ax_recenter_btn = nullptr;
  }
  if (!s_ax_recenter_btn) {
    lv_obj_t* b = lv_btn_create(parent);
    styleButton(b);
    lv_obj_set_style_bg_color(b, lv_color_hex(0x1A73E8), LV_PART_MAIN);   // Google-Maps blue
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(b, 16, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(b, 10, LV_PART_MAIN);
    lv_obj_set_size(b, LV_SIZE_CONTENT, 30);
    lv_obj_add_event_cb(b, apexRecenterCb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* l = lv_label_create(b);
    lv_label_set_text(l, LV_SYMBOL_GPS "  Re-center");
    lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_center(l);
    s_ax_recenter_btn = b;
    navMarkDirty();
  }
  // Bottom-right, above the "N on map" count.
  lv_obj_align(s_ax_recenter_btn, LV_ALIGN_BOTTOM_RIGHT, -4, -(apexMapBottomInset() + 18));
  apexZoomButtonsPlace();
  apexRightColumnPlace();
  for (lv_obj_t* b : {s_map_btn_zoomin, s_map_btn_zoomout}) if (b) lv_obj_move_foreground(b);
  apexFollowSync();
}

// ======================================================================
// The blue dot: live fix, heading arrow (GPS course), accuracy circle (from HDOP)
// ======================================================================
static lv_point_t s_ax_head_pts[4];
static lv_obj_t* apexBlueDot(lv_obj_t* parent, int sx, int sy) {
  double acc_m = 0;
#if CAP_GPS
  const ApexGpsNow g = apexGpsNow();
  if (g.hdop10 > 0 && g.hdop10 < 255) acc_m = g.hdop10 / 10.0 * 2.5;
#endif
  const double mpp = 156543.03392 * cos(s_map_center_lat * M_PI / 180.0) / (double)(1u << s_map_zoom);
  int r = mpp > 0 ? (int)(acc_m / mpp) : 0;
  if (r > 160) r = 160;
  const int half = LV_MAX(r, 14);
  lv_obj_t* box = lv_obj_create(parent);   // the container: deleting it frees the circle, arrow and dot
  lv_obj_remove_style_all(box);
  lv_obj_set_size(box, half * 2, half * 2);
  lv_obj_set_pos(box, sx - half, sy - half);
  lv_obj_clear_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_flag(box, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
  if (r > 10) {
    lv_obj_t* c = lv_obj_create(box);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, r * 2, r * 2);
    lv_obj_center(c);
    lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x1A73E8), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(c, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_border_color(c, lv_color_hex(0x1A73E8), LV_PART_MAIN);
    lv_obj_set_style_border_opa(c, LV_OPA_50, LV_PART_MAIN);
    lv_obj_set_style_border_width(c, 1, LV_PART_MAIN);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
  }
#if defined(HAS_GPS_MOTION)
  float kmh = NAN, course = NAN;
  if (wadaGpsMotion(&kmh, &course) && !isnan(course) && !isnan(kmh) && kmh >= 2.0f) {
    // A wedge pointing along the course, from the dot's rim outwards (north-up map).
    const double a = course * M_PI / 180.0;
    const double ux = sin(a), uy = -cos(a), px = -uy, py = ux;
    const double tip = 15, base = 7, w = 5;
    s_ax_head_pts[0] = { (lv_coord_t)(half + ux * tip), (lv_coord_t)(half + uy * tip) };
    s_ax_head_pts[1] = { (lv_coord_t)(half + ux * base + px * w), (lv_coord_t)(half + uy * base + py * w) };
    s_ax_head_pts[2] = { (lv_coord_t)(half + ux * base - px * w), (lv_coord_t)(half + uy * base - py * w) };
    s_ax_head_pts[3] = s_ax_head_pts[0];
    lv_obj_t* ln = lv_line_create(box);
    lv_line_set_points(ln, s_ax_head_pts, 4);
    lv_obj_set_style_line_color(ln, lv_color_hex(0x1A73E8), LV_PART_MAIN);
    lv_obj_set_style_line_width(ln, 3, LV_PART_MAIN);
    lv_obj_set_style_line_rounded(ln, true, LV_PART_MAIN);
    lv_obj_set_pos(ln, 0, 0);
    lv_obj_clear_flag(ln, LV_OBJ_FLAG_CLICKABLE);
  }
#endif
  lv_obj_t* d = lv_obj_create(box);
  lv_obj_remove_style_all(d);
  lv_obj_set_size(d, 14, 14);
  lv_obj_center(d);
  lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_bg_color(d, lv_color_hex(0x1A73E8), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(d, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_color(d, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_width(d, 2, LV_PART_MAIN);
  lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
  return box;
}

// ======================================================================
// Long-press on a gray area: download the state there
// ======================================================================
static const apex::Region* s_ax6_dl_pick = nullptr;
static const apex::Region* apexStateAt(double lat, double lon) {
  if (!s_ax_cat) return nullptr;
  const apex::Region* best = nullptr;
  double best_a = 1e18;
  for (int i = 0; i < s_ax_cat_n; ++i) {
    const apex::Region& r = s_ax_cat[i];
    if (r.level != apex::kLevelState) continue;
    if (lat < r.s || lat > r.n || lon < r.w || lon > r.e) continue;
    const double a = (double)(r.e - r.w) * (double)(r.n - r.s);
    if (a < best_a) { best_a = a; best = &r; }
  }
  return best;
}
static void apexDownloadHereDo() {
  const apex::Region* r = s_ax6_dl_pick;
  if (!r || !g_lv.task) return;
#if APEX_HW
  if (WiFi.status() == WL_CONNECTED && s_cfg_apex.map_srv[0]) {
    apexQueueRegion(*r);
    char b[96];
    snprintf(b, sizeof b, "%s queued: it downloads now (Settings > Offline maps)", r->name);
    g_lv.task->showAlert(b, 2600);
    return;
  }
#endif
  g_lv.task->showAlert("No Wi-Fi now. Connect Wi-Fi to download it here, or write it to the card from a computer with the web installer (card reader or USB).", 5000);
}
static void apexMapsPageDo() { openSettingsCategory(CAT_APEX_MAPS); }
// Called by the long-press menu: adds "Download <State> (size)" for an area not installed.
static int apexLongPressDownloadItem(ActItem* it, double lat, double lon) {
  static char label[72];
  if (apexPmMaxZoomAt(lat, lon) > apexux::kOverviewMax) return 0;   // already in color here
  s_ax6_dl_pick = apexStateAt(lat, lon);
  if (s_ax6_dl_pick) {
    char sz[16];
    apexFmtBytes(sz, sizeof sz, s_ax6_dl_pick->bytes);
    snprintf(label, sizeof label, "Download %s (%s)", s_ax6_dl_pick->name, sz);
    *it = {LV_SYMBOL_DOWNLOAD, label, apexDownloadHereDo, false};
  } else {
    *it = {LV_SYMBOL_DOWNLOAD, "Get the map for this area", apexMapsPageDo, false};
  }
  return 1;
}

// ======================================================================
// Screen brightness: one owner
// ======================================================================
// Root cause of "dim after the screensaver" (0.4.4 drive test): the Constellation screensaver
// dropped the backlight to 40% and put the old level back only on its own teardown paths; any
// way out of it that skipped them, and every wake after, kept the 40% (s_brightness_pct is
// both "what the user chose" and "what the panel shows"). Now the screensaver never dims unless
// Auto-dim is on, and every wake (screen off -> on, screensaver -> UI) re-applies the level
// saved in NVS (Settings > Display > Brightness / the Quick Settings slider).
static bool    s_ax_dim_active = false;   // this code lowered the backlight
static uint8_t s_ax_dim_user = 100;       // the level to go back to
static void apexBrightTick(uint32_t now, bool screen_off, bool ssaver_on, uint32_t last_input_ms) {
#if defined(HAS_CC_BRIGHTNESS)
  apexV046Load();
  static bool was_lit = false;
  const bool lit = !screen_off;   // the UI is showing (the screensaver counts as off)
  if (lit && !was_lit) {
    // Every wake: the saved level, whatever happened while it was dark.
    s_ax_dim_active = false;
    uint8_t u = (uint8_t)touchPrefsGetBrightness();
    if (u < 5 || u > 100) u = 100;
    if (s_brightness_pct != u) applyBrightness(u);
  }
  if (!lit && was_lit && s_ax_dim_active) {   // went dark while dimmed: remember the real level
    s_brightness_pct = s_ax_dim_user;
    s_ax_dim_active = false;
  }
  was_lit = lit;
  apexux::Dim d;
  d.user = s_ax_dim_active ? s_ax_dim_user : s_brightness_pct;
  d.autodim = s_ax6_autodim;
  d.after = s_ax6_dim_after;
  const bool shown = lit || ssaver_on;
  if (!shown) return;
  const uint8_t want = d.target(true, ssaver_on, (uint32_t)(now - last_input_ms));
  if (want < d.user) {
    if (!s_ax_dim_active) { s_ax_dim_user = d.user; s_ax_dim_active = true; }
    if (s_brightness_pct != want) applyBrightness(want);
  } else if (s_ax_dim_active) {
    s_ax_dim_active = false;
    applyBrightness(s_ax_dim_user);
  }
#else
  (void)now; (void)screen_off; (void)ssaver_on; (void)last_input_ms;
#endif
}
static void apexAutoDimCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  s_ax6_autodim = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  apexV046Save();
}
static void apexDimAfterCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax6_dim_after = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (s_ax6_dim_after > apexux::kDimNever) s_ax6_dim_after = apexux::kDimNever;
  apexV046Save();
}
static const char* const kAxDimAfter[5] = { "30 s", "1 min", "2 min", "5 min", "Never" };
// Settings > Display, under Brightness.
static void apexDimRows(lv_obj_t* card) {
  apexV046Load();
  setSwitchRow(card, "Auto-dim", "Lower the screen after a while without a touch (and under the screensaver). Off: always your brightness.",
               s_ax6_autodim, apexAutoDimCb);
  setChoiceRow(card, "Dim after", nullptr, kAxDimAfter, 5, s_ax6_dim_after, apexDimAfterCb);
}
// Quick Settings tile.
static void apexCcAutoDimCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexV046Load();
  s_ax6_autodim = !s_ax6_autodim;
  if (s_ax6_autodim && s_ax6_dim_after == apexux::kDimNever) s_ax6_dim_after = apexux::kDim1m;
  apexV046Save();
  lv_obj_t* b = lv_event_get_target(e);
  if (s_ax6_autodim) lv_obj_add_state(b, LV_STATE_CHECKED); else lv_obj_clear_state(b, LV_STATE_CHECKED);
  if (g_lv.task) g_lv.task->showAlert(s_ax6_autodim ? "Auto-dim on (Settings > Display: Dim after)" : "Auto-dim off: always your brightness", 1600);
}
static bool apexAutoDimOn() { apexV046Load(); return s_ax6_autodim; }

// ======================================================================
// Settings > Offline maps: Locate zoom
// ======================================================================
static const char* const kAxLocateZoom[3] = { "Close", "Medium", "Far" };
static void apexLocateZoomCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax6_lzoom = (uint8_t)(intptr_t)lv_event_get_user_data(e);
  if (s_ax6_lzoom > apexux::kFar) s_ax6_lzoom = apexux::kClose;
  apexV046Save();
}
static void apexLocateZoomRow(lv_obj_t* card) {
  apexV046Load();
  setChoiceRow(card, "Locate zoom", "How close the GPS button zooms in. Close: street level. Medium: the town. Far: the area.",
               kAxLocateZoom, 3, s_ax6_lzoom, apexLocateZoomCb);
}

// ======================================================================
// GPS details (basic; the full screen comes in 0.4.7)
// ======================================================================
static lv_obj_t* s_ax_gpsd = nullptr;
static lv_obj_t* s_ax_gpsd_lbl = nullptr;
static lv_timer_t* s_ax_gpsd_tmr = nullptr;
static void apexGpsDetailsText(char* b, size_t cap) {
  int n = 0;
#define add(...) do { if (n < (int)cap) n += snprintf(b + n, cap - n, __VA_ARGS__); } while (0)
#if CAP_GPS
  const ApexGpsNow g = apexGpsNow();
  const bool on = g.st != apexgps::kOff;
  const bool fix = on && g_lv.task && g_lv.task->getGpsFix();
  if (!on) add("GPS: off (Settings > GPS)\n");
  else if (fix) add("Fix: yes%s\n", g.held ? " (held)" : "");
  else add("Fix: searching\n");
  if (on) {
    if (g.used >= 0 && g.view > 0) add("Satellites: %d used / %d in view\n", g.used, g.view);
    else if (g.used >= 0) add("Satellites: %d used\n", g.used);
    else if (g.view > 0) add("Satellites: %d in view\n", g.view);
    else add("Satellites: none heard yet\n");
  }
  if (fix) {
    const double la = g_lv.task->getNodeLat(), lo = g_lv.task->getNodeLon();
    add("Position: %.5f, %.5f\n", la, lo);
    const uint32_t ft = apexux::accuracyFt(g.hdop10);
    if (ft) add("Accuracy: about %u ft (HDOP %.1f)\n", (unsigned)ft, g.hdop10 / 10.0);
    add("Altitude: %d ft\n", (int)lround(g_lv.task->getGpsAltitude() * 3.28084));
#if defined(HAS_GPS_MOTION)
    float kmh = NAN, course = NAN;
    if (wadaGpsMotion(&kmh, &course) && !isnan(kmh)) {
      if (!isnan(course)) add("Speed: %.0f mph, heading %.0f\xC2\xB0 %s\n", kmh * 0.621371, (double)course, apexux::compass8(course));
      else add("Speed: %.0f mph\n", kmh * 0.621371);
    }
#endif
  } else {
    double la, lo;
    if (apexMyPosition(&la, &lo)) add("%s: %.5f, %.5f\n", s_ax_man ? "Your mark (set by hand)" : "Last GPS fix", la, lo);
    if (on && g.searching_ms) add("Searching for %u min. Outdoors with open sky helps; a cold start can take a few minutes.\n", (unsigned)(g.searching_ms / 60000u));
  }
#else
  add("This device has no GPS.\n");
#endif
  if (n > (int)cap - 1) n = (int)cap - 1;
  if (n > 0 && b[n - 1] == '\n') b[n - 1] = 0;
#undef add
}
static void apexGpsDetailsTick(lv_timer_t*) {
  if (!s_ax_gpsd || !lv_obj_is_valid(s_ax_gpsd) || !s_ax_gpsd_lbl) return;
  static char b[420];
  apexGpsDetailsText(b, sizeof b);
  lv_label_set_text(s_ax_gpsd_lbl, b);
}
static void apexGpsDetailsClose() {
  if (s_ax_gpsd_tmr) { lv_timer_del(s_ax_gpsd_tmr); s_ax_gpsd_tmr = nullptr; }
  if (s_ax_gpsd && lv_obj_is_valid(s_ax_gpsd)) lv_obj_del(s_ax_gpsd);
  s_ax_gpsd = nullptr;
  s_ax_gpsd_lbl = nullptr;
}
static void apexGpsDetailsCloseCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexGpsDetailsClose();
}
static void apexGpsDetailsSettingsCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexGpsDetailsClose();
  openSettingsCategory(CAT_GPS);
}
static void apexGpsDetailsMapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexGpsDetailsClose();
  goToTab(MAP_TAB_INDEX);
  apexLocate(false);
}
static lv_obj_t* apexGpsdBtn(lv_obj_t* row, const char* t, lv_event_cb_t cb) {
  lv_obj_t* b = lv_btn_create(row);
  styleButton(b);
  lv_obj_set_size(b, LV_SIZE_CONTENT, 30);
  lv_obj_set_style_pad_hor(b, 10, LV_PART_MAIN);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, t);
  lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
  lv_obj_center(l);
  return b;
}
static void apexGpsDetailsOpen() {
  if (g_lv.task && g_lv.task->isManualLock()) return;
  apexGpsDetailsClose();
  const lv_coord_t W = lv_disp_get_hor_res(nullptr), H = lv_disp_get_ver_res(nullptr);
  lv_obj_t* root = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, W, H);
  lv_obj_set_style_bg_color(root, lv_color_hex(0x0B1118), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_img_src(root, nullptr, LV_PART_MAIN);
  lv_obj_set_style_pad_all(root, 8, LV_PART_MAIN);
  lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(root, 6, LV_PART_MAIN);
  lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);   // swallow taps meant for the UI under it
  lv_obj_t* title = lv_label_create(root);
  lv_label_set_text(title, "GPS details");
  lv_obj_set_style_text_font(title, &g_font_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(title, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  lv_obj_t* l = lv_label_create(root);
  lv_obj_set_width(l, lv_pct(100));
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  lv_obj_set_flex_grow(l, 1);
  lv_obj_t* row = lv_obj_create(root);
  lv_obj_remove_style_all(row);
  lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(row, 6, LV_PART_MAIN);
  apexGpsdBtn(row, LV_SYMBOL_GPS " Map", apexGpsDetailsMapCb);
  apexGpsdBtn(row, LV_SYMBOL_SETTINGS " GPS settings", apexGpsDetailsSettingsCb);
  apexGpsdBtn(row, LV_SYMBOL_CLOSE " Close", apexGpsDetailsCloseCb);
  s_ax_gpsd = root;
  s_ax_gpsd_lbl = l;
  apexGpsDetailsTick(nullptr);
  s_ax_gpsd_tmr = lv_timer_create(apexGpsDetailsTick, 1000, nullptr);
}

// ======================================================================
// Ticks
// ======================================================================
static void apexV046Tick() {
  if (s_ax_gpsd && !lv_obj_is_valid(s_ax_gpsd)) { s_ax_gpsd = nullptr; s_ax_gpsd_lbl = nullptr; }
  if (s_ax_gpsd && g_lv.task && g_lv.task->isScreenOff()) apexGpsDetailsClose();
}

#if defined(WADA_WEB)
void wadaHostLocationFix(double lat, double lon, double accuracy_m, double alt_m, double speed_mps, double heading_deg, double epoch_s);
// Simulator: APEX_SIM_PAGE = map-locate (live fix, blue dot, Follow on) | map-recenter (dragged:
// the Re-center button) | map-z16 (Florida enlarged past z13) | map-gray (the overview, gray, with
// Florida) | gps-details | chat-chip (the privacy chip) | settings-display (Auto-dim rows)
static bool apexV046SimOpen(const char* pg) {
  if (!strcmp(pg, "gps-details")) {
    if (getenv("WADA_GPS") && g_lv.task) { g_lv.task->setPosition(28.5383, -81.3792); wadaHostLocationFix(28.5383, -81.3792, 4.0, 30.0, 12.0, 60.0, 0); }
    apexGpsDetailsOpen();
    return true;
  }
  if (!strcmp(pg, "chat-public") && g_lv.task) {
    closeAppDrawer();
    goToTab(CHAT_INBOX_TAB_INDEX);
    for (int i = 0; i < 64; ++i) {
      bool ch = false; uint16_t un = 0; uint32_t ts = 0; char nm[UITask::MAX_THREAD_NAME + 1];
      if (!g_lv.task->getThreadInfo(i, ch, un, ts, nm, sizeof nm)) continue;
      if (ch && !strcmp(nm, "Public")) { openThreadDetailByIdx(i, true); break; }
    }
    return true;
  }
  if (!strcmp(pg, "settings-display")) { openSettingsCategory(CAT_DISPLAY); return true; }
  if (!strcmp(pg, "cc")) { openControlCenter(); return true; }
  if (strcmp(pg, "map-locate") && strcmp(pg, "map-recenter") && strcmp(pg, "map-z16") && strcmp(pg, "map-gray")) return false;
  s_ax_sim_maxz = 13;
  s_ax_pos_loaded = true; s_ax_man = false; s_ax_lf_t = 0; s_ax_lf_lat = s_ax_lf_lon = 0;
  if (getenv("WADA_GPS") && g_lv.task) {   // a live fix in downtown Orlando, moving north-east
    g_lv.task->setPosition(28.5383, -81.3792);
    wadaHostLocationFix(28.5383, -81.3792, 4.0, NAN, 12.0, 60.0, 0);
  } else if (g_lv.task) {
    g_lv.task->setPosition(0.0, 0.0);
  }
  s_map_view_inited = false;
  goToTab(MAP_TAB_INDEX);
  if (!strcmp(pg, "map-gray")) { apexMapGoTo(30.0, -84.0, 5); return true; }
  if (!strcmp(pg, "map-z16")) { apexMapGoTo(28.5383, -81.3792, 16); return true; }
  apexLocate(false);
  if (!strcmp(pg, "map-recenter")) apexMapGoTo(s_map_center_lat + 0.01, s_map_center_lon + 0.01, 0);
  return true;
}
#endif
