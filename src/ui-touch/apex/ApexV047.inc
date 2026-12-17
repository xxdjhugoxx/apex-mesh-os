// APEX Mesh OS 0.4.7: the full GPS details screen (MIT). Included from UITask.cpp after
// ApexV046.inc, whose basic screen this replaces (apexGpsDetailsOpen now opens this one).
//   Where I am: decimal, DMS, MGRS; altitude ft, speed mph, heading; accuracy ft + PDOP/HDOP/VDOP;
//               2D / 3D; with no fix the mark or last fix in gray, never presented as live
//   The sky:    polar sky plot (N up; filled = used in the fix), per-system used / in view with
//               the single-band L1 frequency, and the satellite list with C/N0 bars
//   Receiver:   chip (MON-VER / $GPTXT / NMEA only), baud, sentences/s, UTC, TTFF and the kind
//               of start, the last 5 raw NMEA lines
//   Buttons:    Share (a live fix only, to a channel you pick, as a normal text), Save waypoint
//               (a map pin), Copy (the in-app clipboard: paste into a message), Reset GPS module
//               (hot / warm / cold restart in the receiver's own protocol; nothing is saved)
// Pure parts: src/ui-touch/ApexGnss.h + ApexGnssRx.h (test/test_apex_gnss.cpp).

#if CAP_GPS_BAUD_FIND
static apexgnss::Rx& apexRx() { return apexGnssRx(); }
#else
static apexgnss::Rx& apexRx() { static apexgnss::Rx r; return r; }
#endif

// ---- the receiver identified on an earlier boot (NVS "apex" gchip) --------------------------
static uint8_t s_ax7_chip_saved = 0xFF;
static void apexV047ChipTick() {
  const uint8_t c = (uint8_t)apexRx().id.chip;
  if (c == apexgnss::kUnknown) return;
  if (s_ax7_chip_saved == 0xFF) {
    Preferences p;
    if (p.begin("apex", true)) { s_ax7_chip_saved = p.getUChar("gchip", 0); p.end(); }
  }
  if (c == s_ax7_chip_saved) return;
  Preferences p;
  if (p.begin("apex", false)) { p.putUChar("gchip", c); p.end(); }
  s_ax7_chip_saved = c;
}

#if defined(WADA_WEB)
// Simulator: a GT-U7 style stream (u-blox 7, GPS + SBAS) or, with APEX_SIM_CHIP=m10, an M10 with
// four systems, so the screens show what the device will.
static void apexV047SimFeed() {
  apexgnss::Rx& r = apexRx();
  const uint32_t now = millis();
  const bool m10 = getenv("APEX_SIM_CHIP") && !strcmp(getenv("APEX_SIM_CHIP"), "m10");
  if (!r.ubx_answered) {
    uint8_t pl[40 + 30 * 4] = {};
    const char* sw = m10 ? "ROM SPG 5.10 (7b202e)" : "1.00 (59842)";
    memcpy(pl, sw, strlen(sw));
    memcpy(pl + 30, m10 ? "000A0000" : "00070000", 8);
    size_t n = 40;
    if (m10) { memcpy(pl + 40, "FWVER=SPG 5.10", 14); memcpy(pl + 70, "MOD=MAX-M10S", 12); n = 100; }
    uint8_t f[200];
    const size_t fn = apexgnss::ubxFrame(0x0A, 0x04, pl, (uint16_t)n, f, sizeof f);
    for (size_t i = 0; i < fn; ++i) r.feedByte(f[i]);
    r.noteStart(now > 41000u ? now - 41000u : 1);
    r.noteFix(now ? now : 1);
  }
  static const char* const kU7[] = {
    "$GPGSV,4,1,14,02,71,012,44,05,62,045,41,07,48,301,39,09,40,233,36*7C",
    "$GPGSV,4,2,14,13,33,290,33,15,27,121,30,16,18,058,28,20,12,170,24*74",
    "$GPGSV,4,3,14,26,09,330,21,29,05,095,17,30,64,180,42,46,35,200,30*7B",
    "$GPGSV,4,4,14,48,30,215,29,51,44,160,31*70",
    "$GPGSA,A,3,02,05,07,09,13,15,16,30,20,,,,1.9,1.2,1.5*0C",
    "$GPRMC,152233.00,A,2832.298,N,08122.752,W,23.3,60.0,161226,,,A*6E",
    "$GPGGA,152233.00,2832.298,N,08122.752,W,1,09,1.2,30.0,M,-31.0,M,,*5D",
  };
  static const char* const kM10[] = {
    "$GPGSV,2,1,08,02,71,012,44,05,62,045,41,07,48,301,39,09,40,233,36*7C",
    "$GPGSV,2,2,08,13,33,290,33,15,27,121,30,30,64,180,42,46,35,200,30*70",
    "$GLGSV,1,1,03,70,52,100,38,71,30,020,33,80,15,250,25*60",
    "$GAGSV,1,1,03,304,40,140,37,311,22,310,30,327,58,075,40*70",
    "$GBGSV,1,1,02,206,35,190,34,214,18,045,27*60",
    "$GNGSA,A,3,02,05,07,09,13,15,30,,,,,,1.3,0.7,1.1,1*00",
    "$GNGSA,A,3,70,71,,,,,,,,,,,1.3,0.7,1.1,2*00",
    "$GNGSA,A,3,304,327,,,,,,,,,,,1.3,0.7,1.1,3*00",
    "$GNGSA,A,3,206,,,,,,,,,,,,1.3,0.7,1.1,4*00",
    "$GNRMC,152233.00,A,2832.298,N,08122.752,W,23.3,60.0,161226,,,A*70",
  };
  const char* const* L = m10 ? kM10 : kU7;
  const int n = m10 ? (int)(sizeof kM10 / sizeof *kM10) : (int)(sizeof kU7 / sizeof *kU7);
  for (int i = 0; i < n; ++i) r.feedSentence(L[i], now ? now : 1);
}
#endif

// ---- text sections ------------------------------------------------------------------------
static bool apexV047Live(double* la, double* lo) {
#if CAP_GPS
  const ApexGpsNow g = apexGpsNow();
  if (g.st == apexgps::kOff || !g_lv.task || !g_lv.task->getGpsFix()) return false;
  *la = g_lv.task->getNodeLat();
  *lo = g_lv.task->getNodeLon();
  return !(*la == 0.0 && *lo == 0.0);
#else
  (void)la; (void)lo;
  return false;
#endif
}

static void apexV047WhereText(char* b, size_t cap, bool* gray) {
  int n = 0;
#define add(...) do { if (n < (int)cap) n += snprintf(b + n, cap - n, __VA_ARGS__); } while (0)
  *gray = false;
#if CAP_GPS
  const ApexGpsNow g = apexGpsNow();
  const bool on = g.st != apexgps::kOff;
  double la = 0, lo = 0;
  const bool live = apexV047Live(&la, &lo);
  if (!live && !apexMyPosition(&la, &lo)) {
    add("%s", on ? "No position yet. Searching for satellites..." : "GPS is off (GPS settings below).");
    if (on && g.searching_ms) add("\nSearching for %u min. Open sky helps; a cold start can take a few minutes.", (unsigned)(g.searching_ms / 60000u));
    b[n < (int)cap ? n : (int)cap - 1] = 0;
    return;
  }
  char dms[48], mgrs[32];
  apexgnss::fmtDms(la, lo, dms, sizeof dms);
  if (!apexgnss::fmtMgrs(la, lo, mgrs, sizeof mgrs)) snprintf(mgrs, sizeof mgrs, "-");
  if (!live) {
    *gray = true;
    add("%s (not live)\n", s_ax_man ? "Your mark, set by hand" : "Last GPS fix");
  }
  add("%.6f, %.6f\n%s\nMGRS %s", la, lo, dms, mgrs);
  if (live) {
    const apexgnss::Rx& r = apexRx();
    const char* ft = r.fix_mode == 3 ? "3D" : r.fix_mode == 2 ? "2D" : "fix";
    add("\nAltitude %d ft", (int)lround(g_lv.task->getGpsAltitude() * 3.28084));
#if defined(HAS_GPS_MOTION) || defined(WADA_WEB)
    float kmh = NAN, course = NAN;
    if (wadaGpsMotion(&kmh, &course) && !isnan(kmh)) {
      add(" \xC2\xB7 %.0f mph", kmh * 0.621371);
      if (!isnan(course)) add(" \xC2\xB7 %.0f\xC2\xB0 %s", (double)course, apexux::compass8(course));
    }
#endif
    const uint16_t h10 = r.hdop10 ? r.hdop10 : (g.hdop10 > 0 && g.hdop10 < 255 ? (uint16_t)g.hdop10 : 0);
    const uint32_t acc = apexux::accuracyFt(h10);
    add("\n%s", ft);
    if (acc) add(" \xC2\xB7 about %u ft", (unsigned)acc);
    if (r.pdop10 || h10 || r.vdop10) add(" \xC2\xB7 P %.1f H %.1f V %.1f", r.pdop10 / 10.0, h10 / 10.0, r.vdop10 / 10.0);
    if (g.held) add(" (held)");
  }
#else
  add("This device has no GPS.");
#endif
  if (n > (int)cap - 1) n = (int)cap - 1;
  b[n] = 0;
#undef add
}

static uint32_t s_ax7_start_seen = 0;
static uint8_t s_ax7_start_kind = apexgnss::kStartCold;
static void apexV047RxText(char* b, size_t cap) {
  int n = 0;
#define add(...) do { if (n < (int)cap) n += snprintf(b + n, cap - n, __VA_ARGS__); } while (0)
  const apexgnss::Rx& r = apexRx();
  const uint32_t now = millis();
  char nm[64];
  r.name(nm, sizeof nm, true);
  const char* how = r.ubx_answered ? "UBX MON-VER" : r.id.chip == apexgnss::kQuectelL76K ? "$GPTXT" : r.sentences ? "NMEA talkers" : "no data yet";
  add("Receiver: %s\nFound by: %s", nm, how);
  if (r.id.fw[0]) add(" \xC2\xB7 fw %s", r.id.fw);
#if CAP_GPS_BAUD_FIND
  add("\nSerial: %lu baud \xC2\xB7 %u sentences/s \xC2\xB7 %lu total", (unsigned long)gps.activeBaud(), (unsigned)r.rate, (unsigned long)r.sentences);
#else
  add("\nSerial: %u sentences/s \xC2\xB7 %lu total", (unsigned)r.rate, (unsigned long)r.sentences);
#endif
  add("\nSingle-band L1:");
  for (int s = 0; s < apexgnss::kSysN; ++s) {
    if (!(r.talkers & (1u << s)) || s == apexgnss::kSbas || s == apexgnss::kQzss) continue;
    add(" %s %.3f", apexgnss::sysName(s), apexgnss::l1MHz(s));
  }
  add(" MHz");
  if (r.first_byte_ms != s_ax7_start_seen) {   // a new start: what kind, from the last fix
    s_ax7_start_seen = r.first_byte_ms;
    const bool ever = s_ax_gps_fix_ms != 0;
    s_ax7_start_kind = apexgnss::startKind(ever ? (r.first_byte_ms - s_ax_gps_fix_ms) / 1000u : 0u, ever);
  }
  if (r.ttff_ms) add("\nTime to first fix: %lu s (%s start)", (unsigned long)(r.ttff_ms / 1000u), apexgnss::startName((apexgnss::StartKind)s_ax7_start_kind));
  else if (r.first_byte_ms) add("\nNo fix since the start %lu s ago (%s start)", (unsigned long)((now - r.first_byte_ms) / 1000u), apexgnss::startName((apexgnss::StartKind)s_ax7_start_kind));
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  const uint32_t t = rtc ? rtc->getCurrentTime() : 0;
  if (t > 1700000000u) add("\nUTC %02lu:%02lu:%02lu%s", (unsigned long)(t / 3600 % 24), (unsigned long)(t / 60 % 60), (unsigned long)(t % 60), g_apex_time_src == APEX_TS_GPS ? " (set by GPS)" : "");
  if (n > (int)cap - 1) n = (int)cap - 1;
  b[n] = 0;
#undef add
}

static void apexV047NmeaText(char* b, size_t cap) {
  const apexgnss::Rx& r = apexRx();
  int n = 0;
  b[0] = 0;
  for (int i = 0; i < r.lineCount() && n < (int)cap; ++i) n += snprintf(b + n, cap - n, "%s%s", i ? "\n" : "", r.line(i));
  if (!r.lineCount()) snprintf(b, cap, "No NMEA sentences yet.");
}

// ---- the sky plot -------------------------------------------------------------------------
static const uint32_t kAxSysColor[apexgnss::kSysN] = { 0x4CAF50, 0xE53935, 0x1E88E5, 0xFFB300, 0x8E24AA, 0x9E9E9E };
static void apexSkyDrawCb(lv_event_t* e) {
  lv_obj_t* o = lv_event_get_target(e);
  lv_draw_ctx_t* dc = lv_event_get_draw_ctx(e);
  lv_area_t a;
  lv_obj_get_content_coords(o, &a);
  const lv_coord_t cx = (a.x1 + a.x2) / 2, cy = (a.y1 + a.y2) / 2;
  const lv_coord_t R = LV_MIN(a.x2 - a.x1, a.y2 - a.y1) / 2 - 6;
  lv_draw_arc_dsc_t ad;
  lv_draw_arc_dsc_init(&ad);
  ad.width = 1;
  ad.color = lv_color_hex(0x3A4652);
  const lv_point_t c = { cx, cy };
  for (int k = 1; k <= 3; ++k) lv_draw_arc(dc, &ad, &c, (uint16_t)(R * k / 3), 0, 360);   // 60, 30, 0 degrees
  lv_draw_line_dsc_t ld;
  lv_draw_line_dsc_init(&ld);
  ld.width = 1;
  ld.color = lv_color_hex(0x3A4652);
  lv_point_t p1 = { cx, (lv_coord_t)(cy - R) }, p2 = { cx, (lv_coord_t)(cy + R) };
  lv_draw_line(dc, &ld, &p1, &p2);
  p1 = { (lv_coord_t)(cx - R), cy }; p2 = { (lv_coord_t)(cx + R), cy };
  lv_draw_line(dc, &ld, &p1, &p2);
  lv_draw_label_dsc_t td;
  lv_draw_label_dsc_init(&td);
  td.font = &g_font_12;
  td.color = lv_color_hex(0xB0BEC5);
  lv_area_t na = { (lv_coord_t)(cx - 5), (lv_coord_t)(a.y1 - 2), (lv_coord_t)(cx + 7), (lv_coord_t)(a.y1 + 12) };
  lv_draw_label(dc, &td, &na, "N", nullptr);
  const apexgnss::Rx& r = apexRx();
  const uint32_t now = millis();
  lv_draw_rect_dsc_t rd;
  lv_draw_rect_dsc_init(&rd);
  rd.radius = LV_RADIUS_CIRCLE;
  for (int i = 0; i < r.nsat; ++i) {
    const apexgnss::SatInfo& s = r.sat[i];
    if (!r.fresh(i, now) || s.elev < 0 || s.az < 0) continue;
    const double rr = R * (90 - s.elev) / 90.0, th = s.az * M_PI / 180.0;
    const lv_coord_t x = (lv_coord_t)lround(cx + rr * sin(th)), y = (lv_coord_t)lround(cy - rr * cos(th));
    const lv_color_t col = lv_color_hex(kAxSysColor[s.sys < apexgnss::kSysN ? s.sys : 5]);
    rd.bg_opa = s.used ? LV_OPA_COVER : LV_OPA_TRANSP;
    rd.bg_color = col;
    rd.border_width = 2;
    rd.border_color = col;
    rd.border_opa = s.cn0 ? LV_OPA_COVER : LV_OPA_50;
    const lv_area_t da = { (lv_coord_t)(x - 4), (lv_coord_t)(y - 4), (lv_coord_t)(x + 4), (lv_coord_t)(y + 4) };
    lv_draw_rect(dc, &rd, &da);
  }
}

// ---- the satellite list -------------------------------------------------------------------
static const int kAxSatRows = 16;
static lv_obj_t* s_ax7_rows[kAxSatRows] = {};
static lv_obj_t* s_ax7_row_lbl[kAxSatRows] = {};
static lv_obj_t* s_ax7_row_bar[kAxSatRows] = {};
static lv_obj_t* s_ax7_row_tail[kAxSatRows] = {};
static void apexV047SatRows(char* sum, size_t cap) {
  const apexgnss::Rx& r = apexRx();
  const uint32_t now = millis();
  int idx[apexgnss::Rx::kMaxSats];
  int k = 0;
  for (int i = 0; i < r.nsat; ++i) if (r.fresh(i, now)) idx[k++] = i;
  // used first, then by signal
  for (int i = 1; i < k; ++i) {
    const int v = idx[i];
    int j = i - 1;
    while (j >= 0) {
      const apexgnss::SatInfo &A = r.sat[idx[j]], &B = r.sat[v];
      const bool after = (A.used != B.used) ? (!A.used && B.used) : (A.cn0 < B.cn0);
      if (!after) break;
      idx[j + 1] = idx[j];
      --j;
    }
    idx[j + 1] = v;
  }
  for (int i = 0; i < kAxSatRows; ++i) {
    if (!s_ax7_rows[i]) continue;
    if (i >= k) { lv_obj_add_flag(s_ax7_rows[i], LV_OBJ_FLAG_HIDDEN); continue; }
    const apexgnss::SatInfo& s = r.sat[idx[i]];
    lv_obj_clear_flag(s_ax7_rows[i], LV_OBJ_FLAG_HIDDEN);
    char t[24];
    snprintf(t, sizeof t, "%-7s %3u", apexgnss::sysName(s.sys), (unsigned)s.prn);
    lv_label_set_text(s_ax7_row_lbl[i], t);
    lv_obj_set_style_text_color(s_ax7_row_lbl[i], lv_color_hex(kAxSysColor[s.sys < apexgnss::kSysN ? s.sys : 5]), LV_PART_MAIN);
    lv_bar_set_value(s_ax7_row_bar[i], LV_MIN(50, (int)s.cn0), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_ax7_row_bar[i], lv_color_hex(s.used ? 0x43A047 : 0x607D8B), LV_PART_INDICATOR);
    char e[8], az[8];
    if (s.elev >= 0) snprintf(e, sizeof e, "%d\xC2\xB0", s.elev); else snprintf(e, sizeof e, "-");
    if (s.az >= 0) snprintf(az, sizeof az, "%03d\xC2\xB0", s.az); else snprintf(az, sizeof az, "-");
    snprintf(t, sizeof t, "%2u %4s %5s %s", (unsigned)s.cn0, e, az, s.used ? LV_SYMBOL_OK : "");
    lv_label_set_text(s_ax7_row_tail[i], t);
  }
  int n = snprintf(sum, cap, "%d used / %d in view", r.used(now), r.inView(now));
  for (int s = 0; s < apexgnss::kSysN && n < (int)cap; ++s) {
    const int v = r.inView(now, s);
    if (v) n += snprintf(sum + n, cap - n, "\n%s %d/%d", apexgnss::sysName(s), r.used(now, s), v);
  }
  if (!k && n < (int)cap) snprintf(sum + n, cap - n, "\nNo satellites reported yet.");
}

// ---- the screen ---------------------------------------------------------------------------
static lv_obj_t* s_ax7 = nullptr;
static lv_obj_t* s_ax7_where = nullptr;
static lv_obj_t* s_ax7_sky = nullptr;
static lv_obj_t* s_ax7_sum = nullptr;
static lv_obj_t* s_ax7_rx = nullptr;
static lv_obj_t* s_ax7_nmea = nullptr;
static lv_timer_t* s_ax7_tmr = nullptr;

static void apexGps7Tick(lv_timer_t*) {
  if (!s_ax7 || !lv_obj_is_valid(s_ax7)) return;
#if defined(WADA_WEB)
  apexV047SimFeed();
#endif
  static char b[520];
  bool gray = false;
  apexV047WhereText(b, sizeof b, &gray);
  lv_label_set_text(s_ax7_where, b);
  lv_obj_set_style_text_color(s_ax7_where, lv_color_hex(gray ? 0x90A4AE : COLOR_TEXT), LV_PART_MAIN);
  apexV047SatRows(b, sizeof b);
  lv_label_set_text(s_ax7_sum, b);
  apexV047RxText(b, sizeof b);
  lv_label_set_text(s_ax7_rx, b);
  apexV047NmeaText(b, sizeof b);
  lv_label_set_text(s_ax7_nmea, b);
  lv_obj_invalidate(s_ax7_sky);
}
static void apexGps7Close() {
  if (s_ax7_tmr) { lv_timer_del(s_ax7_tmr); s_ax7_tmr = nullptr; }
  if (s_ax7 && lv_obj_is_valid(s_ax7)) lv_obj_del(s_ax7);
  s_ax7 = nullptr;
  for (int i = 0; i < kAxSatRows; ++i) s_ax7_rows[i] = s_ax7_row_lbl[i] = s_ax7_row_bar[i] = s_ax7_row_tail[i] = nullptr;
}

// Share: a live fix only, as a normal text to a channel the user picks.
static int s_ax7_share_slot[8];
static int s_ax7_share_n = 0;
static void apexGps7ShareTo(int k) {
  double la, lo;
  if (k < 0 || k >= s_ax7_share_n || !g_lv.task) return;
  if (!apexV047Live(&la, &lo)) { g_lv.task->showAlert("No live GPS fix: nothing was sent", 2500); return; }
  ChannelDetails cd;
  if (!the_mesh.getChannel(s_ax7_share_slot[k], cd) || !cd.name[0]) return;
  char mg[32], t[120];
  if (!apexgnss::fmtMgrs(la, lo, mg, sizeof mg)) snprintf(mg, sizeof mg, "-");
  snprintf(t, sizeof t, "My location: %.5f, %.5f (MGRS %s)", la, lo, mg);
#if defined(WADA_WEB)
  g_lv.task->showAlert("Simulator: not sent", 2000);
#else
  const bool ok = luaHostMeshSendChannel(cd.name, t);
  g_lv.task->showAlert(ok ? "Location sent" : "Not sent", 1800);
#endif
}
template <int K> static void apexGps7ShareK() { apexGps7ShareTo(K); }
static void apexGps7ShareCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED || !g_lv.task) return;
  double la, lo;
  if (!apexV047Live(&la, &lo)) {
    g_lv.task->showAlert("Share needs a live GPS fix. Your mark or last fix is never sent as live.", 3500);
    return;
  }
  static void (*const kFn[8])() = { apexGps7ShareK<0>, apexGps7ShareK<1>, apexGps7ShareK<2>, apexGps7ShareK<3>,
                                     apexGps7ShareK<4>, apexGps7ShareK<5>, apexGps7ShareK<6>, apexGps7ShareK<7> };
  static char names[8][34];
  ActItem it[8];
  s_ax7_share_n = 0;
  for (int i = 0; i < MAX_GROUP_CHANNELS && s_ax7_share_n < 8; ++i) {
    ChannelDetails cd;
    if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
    const int k = s_ax7_share_n++;
    s_ax7_share_slot[k] = i;
    snprintf(names[k], sizeof names[k], "%s", cd.name);
    it[k] = { LV_SYMBOL_GPS, names[k], kFn[k], false };
  }
  if (!s_ax7_share_n) { g_lv.task->showAlert("No channels to share to", 2000); return; }
  openActionList("Share my location to", it, s_ax7_share_n);
}
static void apexGps7SaveCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED || !g_lv.task) return;
  double la, lo;
  if (!apexV047Live(&la, &lo) && !apexMyPosition(&la, &lo)) { g_lv.task->showAlert("No position to save", 1800); return; }
  apexPinsLoad();
  const int i = s_ax_pins.add(la, lo);
  if (i < 0) { g_lv.task->showAlert("Not saved", 1500); return; }
  apexPinsSave();
  char t[64];
  snprintf(t, sizeof t, "Saved as %s (Map > Go to)", s_ax_pins.p[i].name);
  g_lv.task->showAlert(t, 2200);
}
static void apexGps7CopyCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  double la, lo;
  if (!apexV047Live(&la, &lo) && !apexMyPosition(&la, &lo)) { if (g_lv.task) g_lv.task->showAlert("No position to copy", 1800); return; }
  char mg[32], t[96];
  if (!apexgnss::fmtMgrs(la, lo, mg, sizeof mg)) snprintf(mg, sizeof mg, "-");
  snprintf(t, sizeof t, "%.6f, %.6f (MGRS %s)", la, lo, mg);
  clipboardSet(t, "coordinates (paste in a message)");
}
static void apexGps7Restart(apexgnss::Start k) {
  if (!g_lv.task) return;
#if CAP_GPS_BAUD_FIND
  const bool ok = gps.apexRestart(k);
  g_lv.task->showAlert(ok ? (k == apexgnss::kCold ? "GPS restarted (cold): a fix can take a few minutes" : "GPS restarted")
                          : "Not sent: the receiver is not identified yet, or GPS is off", 3000);
#else
  (void)k;
  g_lv.task->showAlert("Simulator: not sent", 2000);
#endif
}
static void apexGps7Hot() { apexGps7Restart(apexgnss::kHot); }
static void apexGps7Warm() { apexGps7Restart(apexgnss::kWarm); }
static void apexGps7Cold() { apexGps7Restart(apexgnss::kCold); }
static void apexGps7ResetCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const ActItem it[3] = {
    { LV_SYMBOL_REFRESH, "Hot restart (keeps everything)", apexGps7Hot, false },
    { LV_SYMBOL_REFRESH, "Warm restart (new orbit data)", apexGps7Warm, false },
    { LV_SYMBOL_REFRESH, "Cold restart (forget everything)", apexGps7Cold, true },
  };
  openActionList("Reset GPS module (settings are kept)", it, 3);
}
static void apexGps7CloseCb(lv_event_t* e) {
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexGps7Close();
}
static void apexGps7SettingsCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexGps7Close();
  openSettingsCategory(CAT_GPS);
}

static lv_obj_t* apexGps7Head(lv_obj_t* p, const char* t) {
  lv_obj_t* l = lv_label_create(p);
  lv_label_set_text(l, t);
  lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(0x64B5F6), LV_PART_MAIN);
  return l;
}
static lv_obj_t* apexGps7Text(lv_obj_t* p, const lv_font_t* f) {
  lv_obj_t* l = lv_label_create(p);
  lv_obj_set_width(l, lv_pct(100));
  lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(l, f, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  return l;
}

static void apexGps7Open() {
  if (g_lv.task && g_lv.task->isManualLock()) return;
  apexGps7Close();
  apexGpsDetailsClose();
  const lv_coord_t W = lv_disp_get_hor_res(nullptr), H = lv_disp_get_ver_res(nullptr);
  lv_obj_t* root = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, W, H);
  lv_obj_set_style_bg_color(root, lv_color_hex(0x0B1118), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
  // top bar: title + Close
  lv_obj_t* top = lv_obj_create(root);
  lv_obj_remove_style_all(top);
  lv_obj_set_size(top, lv_pct(100), 30);
  lv_obj_set_style_pad_hor(top, 6, LV_PART_MAIN);
  lv_obj_t* tl = lv_label_create(top);
  lv_label_set_text(tl, LV_SYMBOL_GPS " GPS details");
  lv_obj_set_style_text_font(tl, &g_font_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(tl, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  lv_obj_align(tl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t* cb = apexGpsdBtn(top, LV_SYMBOL_CLOSE, apexGps7CloseCb);
  lv_obj_set_height(cb, 26);
  lv_obj_align(cb, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_t* sb = apexGpsdBtn(top, LV_SYMBOL_SETTINGS, apexGps7SettingsCb);
  lv_obj_set_height(sb, 26);
  lv_obj_align_to(sb, cb, LV_ALIGN_OUT_LEFT_MID, -6, 0);
  // scrolling body
  lv_obj_t* body = lv_obj_create(root);
  lv_obj_remove_style_all(body);
  lv_obj_set_width(body, lv_pct(100));
  lv_obj_set_flex_grow(body, 1);
  lv_obj_set_style_pad_hor(body, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(body, 8, LV_PART_MAIN);
  lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(body, 4, LV_PART_MAIN);
  lv_obj_set_scroll_dir(body, LV_DIR_VER);
  lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
  apexGps7Head(body, "Where I am");
  s_ax7_where = apexGps7Text(body, &g_font_16);
  // buttons right under the position
  lv_obj_t* bt = lv_obj_create(body);
  lv_obj_remove_style_all(bt);
  lv_obj_set_size(bt, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(bt, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_style_pad_column(bt, 6, LV_PART_MAIN);
  lv_obj_set_style_pad_row(bt, 6, LV_PART_MAIN);
  apexGpsdBtn(bt, LV_SYMBOL_UPLOAD " Share", apexGps7ShareCb);
  apexGpsdBtn(bt, LV_SYMBOL_SAVE " Save waypoint", apexGps7SaveCb);
  apexGpsdBtn(bt, LV_SYMBOL_COPY " Copy", apexGps7CopyCb);
  apexGpsdBtn(bt, LV_SYMBOL_GPS " Map", apexGpsDetailsMapCb);
  apexGps7Head(body, "The sky");
  lv_obj_t* skyrow = lv_obj_create(body);
  lv_obj_remove_style_all(skyrow);
  lv_obj_set_size(skyrow, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(skyrow, LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(skyrow, 10, LV_PART_MAIN);
  s_ax7_sky = lv_obj_create(skyrow);
  lv_obj_remove_style_all(s_ax7_sky);
  lv_obj_set_size(s_ax7_sky, 128, 128);
  lv_obj_add_event_cb(s_ax7_sky, apexSkyDrawCb, LV_EVENT_DRAW_MAIN, nullptr);
  s_ax7_sum = apexGps7Text(skyrow, &g_font_14);
  lv_obj_set_width(s_ax7_sum, LV_SIZE_CONTENT);
  lv_obj_set_flex_grow(s_ax7_sum, 1);
  for (int i = 0; i < kAxSatRows; ++i) {
    lv_obj_t* r = lv_obj_create(body);
    lv_obj_remove_style_all(r);
    lv_obj_set_size(r, lv_pct(100), 16);
    lv_obj_t* l = lv_label_create(r);
    lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t* bar = lv_bar_create(r);
    lv_obj_set_size(bar, 70, 8);
    lv_bar_set_range(bar, 0, 50);
    lv_obj_set_style_bg_color(bar, lv_color_hex(0x263238), LV_PART_MAIN);
    lv_obj_align(bar, LV_ALIGN_LEFT_MID, 96, 0);
    lv_obj_t* tail = lv_label_create(r);
    lv_obj_set_style_text_font(tail, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(tail, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
    lv_obj_align(tail, LV_ALIGN_LEFT_MID, 172, 0);
    lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
    s_ax7_rows[i] = r; s_ax7_row_lbl[i] = l; s_ax7_row_bar[i] = bar; s_ax7_row_tail[i] = tail;
  }
  apexGps7Head(body, "Receiver");
  s_ax7_rx = apexGps7Text(body, &g_font_14);
  lv_obj_t* rb = lv_obj_create(body);
  lv_obj_remove_style_all(rb);
  lv_obj_set_size(rb, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(rb, LV_FLEX_FLOW_ROW);
  apexGpsdBtn(rb, LV_SYMBOL_REFRESH " Reset GPS module", apexGps7ResetCb);
  apexGps7Head(body, "Last NMEA lines");
  s_ax7_nmea = apexGps7Text(body, &g_font_12);
  lv_obj_set_style_text_color(s_ax7_nmea, lv_color_hex(0x90A4AE), LV_PART_MAIN);
  s_ax7 = root;
  apexGps7Tick(nullptr);
  s_ax7_tmr = lv_timer_create(apexGps7Tick, 1000, nullptr);
}

static void apexV047Tick() {
  if (s_ax7 && !lv_obj_is_valid(s_ax7)) { s_ax7 = nullptr; if (s_ax7_tmr) { lv_timer_del(s_ax7_tmr); s_ax7_tmr = nullptr; } }
  if (s_ax7 && g_lv.task && g_lv.task->isScreenOff()) apexGps7Close();
  static uint32_t last = 0;
  if (millis() - last > 5000u) { last = millis(); apexV047ChipTick(); }
}

#if defined(WADA_WEB)
// Simulator pages: gps-full (u-blox 7 GT-U7 stream; APEX_SIM_CHIP=m10 for an M10), gps-full-sky
// (scrolled to the satellites), gps-full-rx (scrolled to the receiver).
static bool apexV047SimOpen(const char* pg) {
  if (strncmp(pg, "gps-full", 8)) return false;
  double la, lo; apexSimAt(la, lo);
  if (getenv("WADA_GPS") && g_lv.task) { g_lv.task->setPosition(la, lo); wadaHostLocationFix(la, lo, 4.0, 30.0, 10.4, 60.0, 0); }
  apexGps7Open();
  if (s_ax7 && (!strcmp(pg, "gps-full-sky") || !strcmp(pg, "gps-full-rx"))) {
    lv_obj_t* body = lv_obj_get_child(s_ax7, 1);
    lv_obj_t* to = !strcmp(pg, "gps-full-sky") ? lv_obj_get_parent(s_ax7_sky) : s_ax7_rx;
    lv_obj_update_layout(s_ax7);
    lv_obj_scroll_to_y(body, lv_obj_get_y(to) - 24, LV_ANIM_OFF);
  }
  return true;
}
#endif
