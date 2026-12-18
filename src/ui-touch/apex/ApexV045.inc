// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: the offline map works with no GPS, ever.
//
//  - Where the map opens (ApexMapView.h): live fix > the spot marked by hand > last fix >
//    the installed region used last (all of it on screen) > the United States. Never 0,0.
//  - The overview map (/MAPS/overview/overview.pmtiles, world z0-5 + USA z6-7) lies under every
//    region: the archive lookup already falls back from region to region, most detailed first,
//    so zooming out or panning off a region shows the overview, never an empty grid. It comes
//    with the first region download (queued automatically) and from the web installer.
//  - On the map: a small GPS chip ("No GPS - map works, tap to mark your spot"), "Mark me here"
//    (crosshair, pan, Set), "Go to" (my mark, last fix, every installed region, pins), long-press
//    > I'm here / Drop a pin.
//  - One position store: the hand-set mark (NVS "apex" man*). Settings > Profile shows and edits
//    the same position (its "Share location in advert" switch still decides what adverts carry).
#include "../ApexMapView.h"
static int apexLongPressDownloadItem(ActItem* it, double lat, double lon);   // 0.4.6 (ApexV046.inc)

static constexpr const char* kAxOverviewId = "overview";

// ---- the hand-set mark (one source of truth) ----
static bool apexGpsLive() { return g_lv.task && g_lv.task->getGpsFix(); }
static void apexMarkSet(double lat, double lon, bool from_profile) {
  apexmap::Mark m;
  if (!m.put(lat, lon)) return;
  apexPosLoad();
  s_ax_man = true; s_ax_man_lat = m.lat_e6; s_ax_man_lon = m.lon_e6;
  apexPosSaveManual();
  // Profile shows the same position. A live GPS fix owns the node position, so then only the mark.
  if (!from_profile && g_lv.task && !apexGpsLive()) { g_lv.task->setPosition(lat, lon); refreshStatusLabels(); }
}
static void apexMarkClear() {
  apexPosLoad();
  s_ax_man = false; s_ax_man_lat = s_ax_man_lon = 0;
  apexPosSaveManual();
  if (g_lv.task && !apexGpsLive()) { g_lv.task->setPosition(0.0, 0.0); refreshStatusLabels(); }
}

// ---- pins (NVS "apex" "pins") ----
static apexmap::Pins s_ax_pins;
static bool s_ax_pins_loaded = false;
static void apexPinsLoad() {
  if (s_ax_pins_loaded) return;
  s_ax_pins_loaded = true;
  Preferences p;
  if (p.begin("apex", true)) {
    if (p.getBytesLength("pins") == sizeof s_ax_pins) p.getBytes("pins", &s_ax_pins, sizeof s_ax_pins);
    p.end();
  }
  if (s_ax_pins.n > apexmap::kPinMax) s_ax_pins.clear();
}
static void apexPinsSave() {
  Preferences p;
  if (!p.begin("apex", false)) return;
  p.putBytes("pins", &s_ax_pins, sizeof s_ax_pins);
  p.end();
  ++s_ax_pos_gen;   // redraw the markers
}

// ---- installed regions, from the archives the map itself reads ----
static char s_ax_lastreg[40] = "";
static bool s_ax_lastreg_loaded = false;
static void apexLastRegionLoad() {
  if (s_ax_lastreg_loaded) return;
  s_ax_lastreg_loaded = true;
  Preferences p;
  if (p.begin("apex", true)) { p.getString("lastreg", s_ax_lastreg, sizeof s_ax_lastreg); p.end(); }
}
static void apexLastRegionSet(const char* id) {
  if (!id || !strcmp(id, kAxOverviewId)) return;
  apexLastRegionLoad();
  if (!strcmp(s_ax_lastreg, id)) return;
  snprintf(s_ax_lastreg, sizeof s_ax_lastreg, "%s", id);
  Preferences p;
  if (p.begin("apex", false)) { p.putString("lastreg", s_ax_lastreg); p.end(); }
}

struct ApexMapRegion { apexmap::Box box; char id[40]; char name[44]; };
static constexpr int kAxMapRegMax = 12;
// Fills out[] with the installed regions (not the overview). Returns the count.
static int apexMapRegions(ApexMapRegion* out, int cap) {
  int k = 0;
  apexLastRegionLoad();
#if defined(WADA_WEB)
  if (s_ax_sim_maxz) {   // simulator: "Florida (state)" installed
    out[0] = {{-87.64, 24.39, -79.97, 31.0, 5, 13, true}, "florida-state", "Florida (state)"};
    return 1;
  }
#endif
#if CAP_MAP_PMTILES
  if (!s_tiles_from_sd || !mapSdStorageMounted()) return 0;
  if (!s_pmtiles_scanned) pmTilesScan();
  for (int i = 0; i < s_pmtiles_count && k < cap; ++i) {
    const PmTilesArchive& a = s_pmtiles[i];
    if (!strcmp(a.name, kAxOverviewId)) continue;
    const PmTiles::Header& h = a.header;
    if (!apexHeaderHasBounds(h)) continue;
    ApexMapRegion& r = out[k];
    r.box = {h.min_lon_e7 / 1e7, h.min_lat_e7 / 1e7, h.max_lon_e7 / 1e7, h.max_lat_e7 / 1e7, h.min_zoom, h.max_zoom,
             !strcmp(a.name, s_ax_lastreg)};
    snprintf(r.id, sizeof r.id, "%s", a.name);
    r.name[0] = 0;
    for (int j = 0; j < s_ax_inst_n; ++j)
      if (!strcmp(s_ax_inst[j].id, a.name)) snprintf(r.name, sizeof r.name, "%s", s_ax_inst[j].name);
    if (!r.name[0]) {   // copied from a computer without region.txt: its folder name
      snprintf(r.name, sizeof r.name, "%s", a.name);
      for (char* p = r.name; *p; ++p) if (*p == '-' || *p == '_') *p = ' ';
    }
    ++k;
  }
#else
  (void)out; (void)cap;
#endif
  return k;
}
static bool apexOverviewInstalled() {
#if CAP_MAP_PMTILES
  if (!s_tiles_from_sd || !mapSdStorageMounted()) return false;
  if (!s_pmtiles_scanned) pmTilesScan();
  for (int i = 0; i < s_pmtiles_count; ++i) if (!strcmp(s_pmtiles[i].name, kAxOverviewId)) return true;
#endif
  return false;
}

// ---- where the map opens ----
static apexmap::Pt apexLastFixPt() {
  apexPosLoad();
  return {s_ax_lf_t != 0 || s_ax_lf_lat != 0 || s_ax_lf_lon != 0, s_ax_lf_lat / 1e6, s_ax_lf_lon / 1e6};
}
// Picks the view and puts it on the map. Returns the source. A position keeps the map's own
// zoom choice (the caller's auto-snap); a region or the US sets the zoom too.
static int apexMapChooseView() {
  apexPosLoad();
  apexmap::Pt fix{false, 0, 0};
  if (apexGpsLive()) fix = {true, g_lv.task->getNodeLat(), g_lv.task->getNodeLon()};
  apexmap::Pt mark{s_ax_man, s_ax_man_lat / 1e6, s_ax_man_lon / 1e6};
  // A position typed in Settings > Profile (before 0.4.5, or with the mark cleared) counts as a mark.
  if (!apexmap::valid(mark) && g_lv.task && !apexGpsLive()) mark = {true, g_lv.task->getNodeLat(), g_lv.task->getNodeLon()};
  static ApexMapRegion regs[kAxMapRegMax];
  apexmap::Box boxes[kAxMapRegMax];
  const int n = apexMapRegions(regs, kAxMapRegMax);
  for (int i = 0; i < n; ++i) boxes[i] = regs[i].box;
  const apexmap::View v = apexmap::choose(fix, mark, apexLastFixPt(), boxes, n, k_map_canvas_w, k_map_canvas_h);
  s_map_center_lat = v.lat;
  s_map_center_lon = v.lon;
  if (v.zoom) s_map_zoom = LV_MAX(k_map_zoom_min, v.zoom);
  else if (s_map_zoom < k_map_zoom_min) s_map_zoom = k_map_zoom_default;
  return v.src;
}

static void apexMapGoTo(double lat, double lon, uint8_t zoom) {
  if (!apexmap::valid(lat, lon)) return;
  apexFollowManual();   // 0.4.6: a jump ends Follow; Re-center brings it back
  s_map_center_lat = lat;
  s_map_center_lon = lon;
  if (zoom) s_map_zoom = LV_MAX(k_map_zoom_min, LV_MIN(k_map_zoom_max, zoom));
  s_map_view_inited = true;
  if (getActiveTab() != MAP_TAB_INDEX) goToTab(MAP_TAB_INDEX);
  renderMapTiles();
  renderMapMarkers();
  refreshMapInfoLabel();
}
// The detail to show a single spot at: the deepest installed level there, at most 15.
static uint8_t apexSpotZoom(double lat, double lon) {
  const uint8_t hi = apexPmMaxZoomAt(lat, lon);
  return hi > 7 ? LV_MIN(hi, (uint8_t)15) : (hi ? hi : (uint8_t)12);
}

// ---- "Mark me here": the crosshair flow (wadamesh's Profile pick, with "Set") ----
static void apexMarkHereStart() {
  if (apexGpsLive()) { if (g_lv.task) g_lv.task->showAlert("GPS has a fix: your position is live", 1800); return; }
  s_ax_pick_mark = true;
  mapPickStart();
  if (!s_map_pick_active) { s_ax_pick_mark = false; return; }
  // The Set / Cancel bar sits low, clear of the crosshair in the middle.
  if (s_map_pick_bar) {
    lv_obj_update_layout(s_map_pick_bar);
    const lv_coord_t h = lv_obj_get_height(s_map_pick_bar);
    lv_coord_t y = k_map_canvas_h / 2 + 22;
    if (s_map_info_lbl && !lv_obj_has_flag(s_map_info_lbl, LV_OBJ_FLAG_HIDDEN))
      y = LV_MAX(y, (lv_coord_t)(lv_obj_get_y(s_map_info_lbl) - h - 4));
    lv_obj_set_y(s_map_pick_bar, y);
  }
  if (g_lv.task) g_lv.task->showAlert("Move the map under the cross, then tap Set", 2200);
}
static void apexMarkHereCb(lv_event_t* e) {
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexMarkHereStart();
}

// ---- Go to ----
static ApexMapRegion s_ax_go_regs[kAxMapRegMax];
static int s_ax_go_reg_n = 0;
template <int I> static void apexGoRegion() {
  if (I >= s_ax_go_reg_n) return;
  const apexmap::Box& b = s_ax_go_regs[I].box;
  double la, lo;
  apexmap::centre(b, &la, &lo);
  apexLastRegionSet(s_ax_go_regs[I].id);
  apexMapGoTo(la, lo, apexmap::regionZoom(b, k_map_canvas_w, k_map_canvas_h));
}
template <int I> static void apexGoPin() {
  apexPinsLoad();
  if (I >= s_ax_pins.n) return;
  const double la = s_ax_pins.p[I].lat_e6 / 1e6, lo = s_ax_pins.p[I].lon_e6 / 1e6;
  apexMapGoTo(la, lo, apexSpotZoom(la, lo));
}
static void (*const kAxGoRegionFn[])() = {apexGoRegion<0>, apexGoRegion<1>, apexGoRegion<2>, apexGoRegion<3>,
                                         apexGoRegion<4>, apexGoRegion<5>, apexGoRegion<6>, apexGoRegion<7>,
                                         apexGoRegion<8>, apexGoRegion<9>, apexGoRegion<10>, apexGoRegion<11>};
static void (*const kAxGoPinFn[])() = {apexGoPin<0>, apexGoPin<1>, apexGoPin<2>, apexGoPin<3>,
                                      apexGoPin<4>, apexGoPin<5>, apexGoPin<6>, apexGoPin<7>};
static void apexGoMark() {
  apexPosLoad();
  if (!s_ax_man) return;
  const double la = s_ax_man_lat / 1e6, lo = s_ax_man_lon / 1e6;
  apexMapGoTo(la, lo, apexSpotZoom(la, lo));
}
static void apexGoLastFix() {
  const apexmap::Pt p = apexLastFixPt();
  if (apexmap::valid(p)) apexMapGoTo(p.lat, p.lon, apexSpotZoom(p.lat, p.lon));
}
static void apexGoGps() {
  if (apexGpsLive()) { const double la = g_lv.task->getNodeLat(), lo = g_lv.task->getNodeLon(); apexMapGoTo(la, lo, apexSpotZoom(la, lo)); }
}
static void apexGoUsa() { apexMapGoTo(apexmap::kUsaLat, apexmap::kUsaLon, apexmap::kUsaZoom); }
static void apexClearMarkDo() {
  apexMarkClear();
  if (g_lv.task) g_lv.task->showAlert("Mark cleared", 1200);
  renderMapTiles();
}
static void apexClearPinsDo() {
  apexPinsLoad();
  s_ax_pins.clear();
  apexPinsSave();
  if (g_lv.task) g_lv.task->showAlert("Pins cleared", 1200);
  renderMapTiles();
}
static void apexDropPinCentre() {
  apexPinsLoad();
  const int i = s_ax_pins.add(s_map_center_lat, s_map_center_lon);
  if (i < 0) return;
  apexPinsSave();
  char m[48]; snprintf(m, sizeof m, "%s dropped", s_ax_pins.p[i].name);
  if (g_lv.task) g_lv.task->showAlert(m, 1400);
  renderMapTiles();
}
static void apexGoToOpen() {
  static char labels[24][48];
  ActItem it[16];
  int n = 0, L = 0;
  apexPosLoad();
  apexPinsLoad();
  if (apexGpsLive()) it[n++] = {LV_SYMBOL_GPS, "My GPS position", apexGoGps, false};
  if (s_ax_man) it[n++] = {LV_SYMBOL_HOME, "My mark (set by hand)", apexGoMark, false};
  if (apexmap::valid(apexLastFixPt())) it[n++] = {LV_SYMBOL_GPS, "Last GPS fix", apexGoLastFix, false};
  s_ax_go_reg_n = apexMapRegions(s_ax_go_regs, kAxMapRegMax);
  for (int i = 0; i < s_ax_go_reg_n && n < 12; ++i) {
    snprintf(labels[L], sizeof labels[L], "%s", s_ax_go_regs[i].name);
    it[n++] = {LV_SYMBOL_IMAGE, labels[L++], kAxGoRegionFn[i], false};
  }
  for (int i = 0; i < s_ax_pins.n && n < 14; ++i) {
    snprintf(labels[L], sizeof labels[L], "%s", s_ax_pins.p[i].name);
    it[n++] = {LV_SYMBOL_DIRECTORY, labels[L++], kAxGoPinFn[i], false};
  }
  if (n < 15) it[n++] = {LV_SYMBOL_HOME, "Whole USA", apexGoUsa, false};
  if (n < 16) it[n++] = {LV_SYMBOL_PLUS, "Drop a pin at the centre", apexDropPinCentre, false};
  if (s_ax_man && n < 16) it[n++] = {LV_SYMBOL_TRASH, "Clear my mark", apexClearMarkDo, true};
  if (s_ax_pins.n && n < 16) it[n++] = {LV_SYMBOL_TRASH, "Clear all pins", apexClearPinsDo, true};
  openActionList("Go to", it, n);
}
static void apexGoToCb(lv_event_t* e) {
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexGoToOpen();
}

// ---- long-press on the map: I'm here / Drop a pin here ----
static void apexImHereDo() {
  apexMarkSet(s_ax_lp_lat, s_ax_lp_lon, false);
  if (g_lv.task) g_lv.task->showAlert("Marked by hand (gray, never sent as GPS)", 2200);
  if (s_map_canvas) renderMapTiles();
}
static void apexPinHereDo() {
  apexPinsLoad();
  const int i = s_ax_pins.add(s_ax_lp_lat, s_ax_lp_lon);
  if (i < 0) return;
  apexPinsSave();
  char m[48]; snprintf(m, sizeof m, "%s dropped", s_ax_pins.p[i].name);
  if (g_lv.task) g_lv.task->showAlert(m, 1400);
  if (s_map_canvas) renderMapTiles();
}
static void apexLongPressMenu() {
  static char title[48];
  snprintf(title, sizeof title, "%.5f, %.5f", s_ax_lp_lat, s_ax_lp_lon);
  ActItem it[3];
  int n = 0;
  if (!apexGpsLive()) it[n++] = {LV_SYMBOL_HOME, "I'm here (set by hand)", apexImHereDo, false};
  it[n++] = {LV_SYMBOL_PLUS, "Drop a pin here", apexPinHereDo, false};
  n += apexLongPressDownloadItem(&it[n], s_ax_lp_lat, s_ax_lp_lon);   // 0.4.6: a gray area: download its state
  openActionList(title, it, n);
}

// ---- pins on the map ----
static lv_obj_t* s_ax_pin_mk[apexmap::kPinMax * 2] = {};
static void apexPinsDraw(lv_obj_t* parent, double cwx, double cwy) {
  for (auto& o : s_ax_pin_mk) { if (o && lv_obj_is_valid(o)) lv_obj_del(o); o = nullptr; }
  apexPinsLoad();
  for (int i = 0; i < s_ax_pins.n; ++i) {
    double wx, wy;
    latLonToWorldPx(s_ax_pins.p[i].lat_e6 / 1e6, s_ax_pins.p[i].lon_e6 / 1e6, s_map_zoom, &wx, &wy);
    const int sx = (int)(wx - cwx + k_map_canvas_w / 2), sy = (int)(wy - cwy + k_map_canvas_h / 2);
    if (sx < -10 || sx >= k_map_canvas_w + 10 || sy < -10 || sy >= k_map_canvas_h + 10) continue;
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 10, 10);
    lv_obj_set_pos(o, sx - 5, sy - 5);
    lv_obj_set_style_radius(o, 2, LV_PART_MAIN);
    lv_obj_set_style_transform_angle(o, 450, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, lv_color_hex(0xF59E0B), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(o, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 1, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_ax_pin_mk[i * 2] = o;
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text(l, s_ax_pins.p[i].name);
    lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(0xFDE68A), LV_PART_MAIN);
    lv_obj_set_style_bg_color(l, lv_color_hex(0x03070D), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(l, LV_OPA_70, LV_PART_MAIN);
    lv_obj_set_style_radius(l, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(l, 3, LV_PART_MAIN);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, sx + 8, sy - 8);
    s_ax_pin_mk[i * 2 + 1] = l;
  }
}

// ---- 0.4.8.2: which maps are on the card, when zoomed out ----
// Hugo (field): zoomed out to the whole USA everything was the same gray (the overview), so there was no telling
// which states were on the card. At zoom 6 and out each installed map is a teal box (its pack's bounds) with its
// name; the map works the same underneath (the boxes take no touches).
static constexpr int kAxCovMax = kAxMapRegMax;
static lv_obj_t* s_ax_cov_mk[kAxCovMax * 2] = {};
static constexpr uint8_t kAxCovMaxZoom = 6;   // USA / several states in view; closer in, the map itself shows
static void apexCoverageDraw(lv_obj_t* parent, double cwx, double cwy) {
  for (auto& o : s_ax_cov_mk) { if (o && lv_obj_is_valid(o)) lv_obj_del(o); o = nullptr; }
  if (!parent || s_map_zoom > kAxCovMaxZoom) return;
  static ApexMapRegion r[kAxCovMax];
  const int n = apexMapRegions(r, kAxCovMax);
  for (int i = 0; i < n; ++i) {
    double x0, y0, x1, y1;
    latLonToWorldPx(r[i].box.n, r[i].box.w, s_map_zoom, &x0, &y0);   // top-left
    latLonToWorldPx(r[i].box.s, r[i].box.e, s_map_zoom, &x1, &y1);   // bottom-right
    int sx = (int)(x0 - cwx + k_map_canvas_w / 2), sy = (int)(y0 - cwy + k_map_canvas_h / 2);
    int w = (int)(x1 - x0), h = (int)(y1 - y0);
    if (w < 4 || h < 4 || sx + w < 0 || sy + h < 0 || sx > k_map_canvas_w || sy > k_map_canvas_h) continue;
    // Keep the box inside a few px of the screen: LVGL coordinates stay small, the border stays visible.
    const int L = LV_MAX(sx, -4), T = LV_MAX(sy, -4);
    const int R = LV_MIN(sx + w, k_map_canvas_w + 4), B = LV_MIN(sy + h, k_map_canvas_h + 4);
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, L, T);
    lv_obj_set_size(o, R - L, B - T);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x14B8A6), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, s_map_zoom <= 5 ? LV_OPA_20 : LV_OPA_TRANSP, LV_PART_MAIN);   // a state filling the view: outline only
    lv_obj_set_style_border_color(o, lv_color_hex(0x0D9488), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(o, 3, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    s_ax_cov_mk[i * 2] = o;
    if (R - L < 36 || B - T < 16) continue;   // too small for its name
    char nm[44];
    snprintf(nm, sizeof nm, "%s", r[i].name);
    if (char* p = strstr(nm, " (")) *p = 0;   // "Florida (state)" -> "Florida"
    lv_obj_t* l = lv_label_create(parent);
    lv_label_set_text_fmt(l, LV_SYMBOL_OK " %s", nm);
    lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_color(l, lv_color_hex(0x0D9488), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(l, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(l, 3, LV_PART_MAIN);
    lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(l, LV_MAX(L, 0) + 3, LV_MAX(T, 0) + 3);
    s_ax_cov_mk[i * 2 + 1] = l;
  }
}

// ---- on the map: the GPS chip, "Mark me here", "Go to" ----
static lv_obj_t* s_ax_gps_chip = nullptr;
static lv_obj_t* s_ax_mark_btn = nullptr;
static lv_obj_t* s_ax_goto_btn = nullptr;
static lv_obj_t* apexMapPill(lv_obj_t* parent, const char* text, lv_event_cb_t cb, uint32_t bg, uint32_t fg) {
  lv_obj_t* b = lv_btn_create(parent);
  styleButton(b);
  lv_obj_set_style_bg_color(b, lv_color_hex(bg), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(b, 215, LV_PART_MAIN);
  lv_obj_set_style_radius(b, 12, LV_PART_MAIN);
  lv_obj_set_style_pad_hor(b, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_ver(b, 3, LV_PART_MAIN);
  lv_obj_set_size(b, LV_SIZE_CONTENT, 24);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, text);
  lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(fg), LV_PART_MAIN);
  lv_obj_center(l);
  return b;
}
// 0.4.8.2 (Hugo, field): the "Go to" / "Mark me here" pills and the long "No GPS - map works, tap to mark your
// spot" chip filled the middle of the map. Now two small squares in the top-left corner, like the right-hand
// column; "Mark me here" gets an amber ring while there is no GPS fix (the bottom line says "GPS 0/0").
static lv_obj_t* apexMapSquare(lv_obj_t* parent, const char* sym, lv_event_cb_t cb) {
  lv_obj_t* b = lv_btn_create(parent);
  styleButton(b);
  lv_obj_set_style_bg_color(b, lv_color_hex(0x0B1118), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(b, LV_OPA_80, LV_PART_MAIN);
  lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_all(b, 0, LV_PART_MAIN);
  lv_obj_set_size(b, 32, 32);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, sym);
  lv_obj_set_style_text_font(l, &g_font_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(0xE6EDF3), LV_PART_MAIN);
  lv_obj_center(l);
  return b;
}
static void apexMapControls(lv_obj_t* parent) {
  if (!parent) return;
  for (lv_obj_t** o : {&s_ax_gps_chip, &s_ax_mark_btn, &s_ax_goto_btn})
    if (*o && (!lv_obj_is_valid(*o) || lv_obj_get_parent(*o) != parent)) { if (lv_obj_is_valid(*o)) lv_obj_del(*o); *o = nullptr; }
  const bool live = apexGpsLive();
  if (!s_ax_goto_btn) {
    s_ax_goto_btn = apexMapSquare(parent, LV_SYMBOL_LIST, apexGoToCb);
    s_ax_mark_btn = apexMapSquare(parent, LV_SYMBOL_HOME, apexMarkHereCb);
    navSetTip(s_ax_goto_btn, "Go to", "My mark, last fix, your maps, pins");
    navSetTip(s_ax_mark_btn, "Mark me here", "No GPS? Set your spot by hand");
    navMarkDirty();
  }
  if (s_ax_gps_chip) lv_obj_add_flag(s_ax_gps_chip, LV_OBJ_FLAG_HIDDEN);   // gone in 0.4.8.2 (kept null)
  const lv_coord_t top = STATUSBAR_H + 4;
  lv_obj_set_pos(s_ax_goto_btn, 4, top);
  lv_obj_set_pos(s_ax_mark_btn, 4, top + 36);
  if (live) lv_obj_add_flag(s_ax_mark_btn, LV_OBJ_FLAG_HIDDEN);
  else lv_obj_clear_flag(s_ax_mark_btn, LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_border_color(s_ax_mark_btn, lv_color_hex(0xFCD34D), LV_PART_MAIN);
  lv_obj_set_style_border_width(s_ax_mark_btn, live ? 0 : 2, LV_PART_MAIN);
  const bool pick = s_map_pick_active;   // the Set / Cancel bar is up: keep the map clear
  for (lv_obj_t* o : {s_ax_goto_btn, s_ax_mark_btn}) if (pick) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
  if (!pick) lv_obj_clear_flag(s_ax_goto_btn, LV_OBJ_FLAG_HIDDEN);
  for (lv_obj_t* o : {s_ax_goto_btn, s_ax_mark_btn}) lv_obj_move_foreground(o);
  apexMapControls6(parent);   // 0.4.6: zoom bottom-left, Re-center bottom-right
}

// ---- the overview comes with the maps: queue it when a region is on the card without it ----
static void apexOverviewTick() {
#if APEX_HW && CAP_MAP_PMTILES
  static uint32_t last = 0;
  static bool asked_cat = false, queued = false;
  if (queued || millis() - last < 15000) return;
  last = millis();
  if (!s_cfg_apex.map_srv[0] || WiFi.status() != WL_CONNECTED || s_c4.dl_paused) return;
  static ApexMapRegion r[2];
  if (!apexMapRegions(r, 1) || apexOverviewInstalled() || apexQueued(kAxOverviewId)) return;
  for (int i = 0; i < s_ax_cat_n; ++i)
    if (!strcmp(s_ax_cat[i].id, kAxOverviewId)) { apexQueueRegion(s_ax_cat[i]); queued = true; return; }
  if (!asked_cat && s_dl.state != AXD_RUN) {   // the catalog was never fetched this boot: once, quietly
    asked_cat = true;
    if (!s_ax_cat) s_ax_cat = (apex::Region*)psAlloc(sizeof(apex::Region) * kAxCatMax);
    if (s_ax_cat) { s_ax_cat_done = false; s_dl.req_cat = true; apexWorker4Kick(); }
  }
#endif
}

static void apexV045Tick() {
  apexOverviewTick();
  if (s_map_canvas && getActiveTab() == MAP_TAB_INDEX) {
    static bool was_live = false;
    const bool live = apexGpsLive();
    if (live != was_live) { was_live = live; renderMapTiles(); }
  }
}

#if defined(WADA_WEB)
// Simulator: APEX_SIM_PAGE = map-nogps (Florida installed, no GPS, no mark) | map-nogps-out (zoomed
// out: the overview) | map-mark (the Mark me here crosshair) | map-goto (the Go to list)
static bool apexV045SimOpen(const char* pg) {
  if (strncmp(pg, "map-nogps", 9) && strcmp(pg, "map-mark") && strcmp(pg, "map-goto") && strcmp(pg, "map-pins")) return false;
  s_ax_sim_maxz = 13;
  // A fresh T-Deck: no GPS fix, no position typed in Profile, no mark, no last fix.
  if (g_lv.task) g_lv.task->setPosition(0.0, 0.0);
  s_ax_pos_loaded = true; s_ax_man = false; s_ax_lf_t = 0; s_ax_lf_lat = s_ax_lf_lon = 0;
  s_map_center_lat = 0; s_map_center_lon = 0;
  s_map_view_inited = false;
  goToTab(MAP_TAB_INDEX);
  if (!strcmp(pg, "map-nogps-out")) apexMapGoTo(apexmap::kUsaLat, apexmap::kUsaLon, 4);
  if (!strcmp(pg, "map-nogps-se")) apexMapGoTo(31.0, -84.0, 5);   // 0.4.8.2: the Southeast, Florida's box
  if (!strcmp(pg, "map-nogps-pan")) apexMapGoTo(28.5383, -81.3792, 12);   // downtown Orlando
  if (!strcmp(pg, "map-mark")) { apexMapGoTo(28.5383, -81.3792, 13); apexMarkHereStart(); }
  if (!strcmp(pg, "map-goto")) apexGoToOpen();
  if (!strcmp(pg, "map-pins")) {
    apexMapGoTo(28.5383, -81.3792, 12);
    s_ax_pins_loaded = true; s_ax_pins.clear(); s_ax_pins.add(28.5472, -81.3601); s_ax_pins.add(28.5302, -81.3911);
    renderMapTiles();
  }
  return true;
}
#endif
