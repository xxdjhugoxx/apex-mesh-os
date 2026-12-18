// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors.
//
// APEX Mesh OS 0.3 (MIT; the combined firmware is GPL-3.0 with wadamesh). Included once
// from UITask.cpp right after apex/ApexUi.inc. Settings pages under the "APEX" group:
//
//   - Offline maps and Storage: moved to apex/ApexV04.inc in 0.4 (one PMTiles file per
//     region instead of z/x/y tiles).
//   - Team tracking: this node's position on a PRIVATE team channel as #TEL texts (the
//     format MeshCore Open TAK and its ATAK plugin read), team members on the map and in
//     a list with fix age, distance and bearing.
//   - Open-source licenses (from Settings > Device).
//
// Nothing here changes MeshCore's crypto, packet format, ACK or routing: team texts are
// ordinary channel texts sent through the same call the chat composer uses.

#include "../ApexTileMath.h"
#include "../ApexTeam.h"
#include "../ApexGpsState.h"
#include "ApexLicenseTexts.h"

static void apexV04Tick();   // apex/ApexV04.inc
static void apexV04Init();

#if defined(ESP32) && !defined(WADA_WEB)
#define APEX_HW 1
#include <HTTPClient.h>
#include <WiFi.h>
#include <ArduinoJson.h>
#else
#define APEX_HW 0
#endif

#if __has_include("rom/miniz.h")
#include "rom/miniz.h"
#elif __has_include("miniz.h")
#include "miniz.h"
#endif

#ifndef APEX_MAP_SERVER_DEFAULT
#define APEX_MAP_SERVER_DEFAULT ""   // set per build from the APEX_MAP_SERVER environment (never in the source)
#endif
#ifndef APEX_MAP_SERVER_FALLBACK
#define APEX_MAP_SERVER_FALLBACK ""  // optional second server (APEX_MAP_SERVER_FALLBACK at build time), tried when the first does not answer
#endif

// ======================================================================
// Prefs (namespace "apex", next to the 0.2 keys)
// ======================================================================
struct ApexCfg {
  char team_name[32] = "";     // team channel, by name (slots move when channels are deleted)
  bool team_on = false;        // share my position
  uint16_t team_iv = 120;      // seconds between shares
  char map_srv[64] = "";       // host:port of the APEX map server
  char map_ssid[33] = "";      // home Wi-Fi the auto-sync may use
  char pack_id[32] = "";       // chosen pack
  char pack_name[40] = "";
  uint32_t pack_tiles = 0;
  uint64_t pack_bytes = 0;
  uint8_t pack_nparts = 0;
  apex::PackPart parts[4];
  bool map_auto = true;        // auto-sync
  bool pack_done = false;      // every tile fetched once
  apex::PackCursor cur;        // resume point
  uint32_t cur_walked = 0;     // tiles walked (progress)
};
static ApexCfg s_cfg_apex;

static void apexCfgLoad() {
  Preferences p;
  if (!p.begin("apex", true)) {
    snprintf(s_cfg_apex.map_srv, sizeof s_cfg_apex.map_srv, "%s", APEX_MAP_SERVER_DEFAULT);
    return;
  }
  ApexCfg& c = s_cfg_apex;
  p.getString("team_nm", c.team_name, sizeof c.team_name);
  c.team_on = p.getUChar("team_on", 0) != 0;
  c.team_iv = p.getUShort("team_iv", 120);
  if (p.isKey("map_srv")) p.getString("map_srv", c.map_srv, sizeof c.map_srv);
  else snprintf(c.map_srv, sizeof c.map_srv, "%s", APEX_MAP_SERVER_DEFAULT);
  p.getString("map_ssid", c.map_ssid, sizeof c.map_ssid);
  p.getString("pack_id", c.pack_id, sizeof c.pack_id);
  p.getString("pack_nm", c.pack_name, sizeof c.pack_name);
  c.pack_tiles = p.getULong("pack_n", 0);
  c.pack_bytes = p.getULong64("pack_b", 0);
  c.pack_nparts = p.getUChar("pack_np", 0);
  if (c.pack_nparts > 4) c.pack_nparts = 0;
  if (c.pack_nparts) p.getBytes("pack_pt", c.parts, sizeof(apex::PackPart) * c.pack_nparts);
  c.map_auto = p.getUChar("map_auto", 1) != 0;
  c.pack_done = p.getUChar("pack_ok", 0) != 0;
  if (p.getBytesLength("map_cur") == sizeof c.cur) p.getBytes("map_cur", &c.cur, sizeof c.cur);
  c.cur_walked = p.getULong("map_wk", 0);
  p.end();
}
static void apexCfgSave() {
  Preferences p;
  if (!p.begin("apex", false)) return;
  const ApexCfg& c = s_cfg_apex;
  p.putString("team_nm", c.team_name);
  p.putUChar("team_on", c.team_on ? 1 : 0);
  p.putUShort("team_iv", c.team_iv);
  p.putString("map_srv", c.map_srv);
  p.putString("map_ssid", c.map_ssid);
  p.putString("pack_id", c.pack_id);
  p.putString("pack_nm", c.pack_name);
  p.putULong("pack_n", c.pack_tiles);
  p.putULong64("pack_b", c.pack_bytes);
  p.putUChar("pack_np", c.pack_nparts);
  if (c.pack_nparts) p.putBytes("pack_pt", c.parts, sizeof(apex::PackPart) * c.pack_nparts);
  p.putUChar("map_auto", c.map_auto ? 1 : 0);
  p.putUChar("pack_ok", c.pack_done ? 1 : 0);
  p.end();
}
static void apexCursorSave() {   // the sync's resume point (every ~100 tiles)
  Preferences p;
  if (!p.begin("apex", false)) return;
  p.putBytes("map_cur", &s_cfg_apex.cur, sizeof s_cfg_apex.cur);
  p.putULong("map_wk", s_cfg_apex.cur_walked);
  p.putUChar("pack_ok", s_cfg_apex.pack_done ? 1 : 0);
  p.end();
}

static void apexFmtBytes(char* out, size_t cap, uint64_t b) {
  if (b >= 10ull * 1024 * 1024 * 1024) snprintf(out, cap, "%.0f GB", b / 1073741824.0);
  else if (b >= 1024ull * 1024 * 1024) snprintf(out, cap, "%.1f GB", b / 1073741824.0);
  else if (b >= 10ull * 1024 * 1024)   snprintf(out, cap, "%.0f MB", b / 1048576.0);
  else if (b >= 1024 * 1024)           snprintf(out, cap, "%.1f MB", b / 1048576.0);
  else                                 snprintf(out, cap, "%.0f KB", b / 1024.0);
}

// (0.3's SD status and z/x/y pack sync were replaced in 0.4: apex/ApexV04.inc)

// ======================================================================
// Team tracking
// ======================================================================
static int s_apex_team_slot = -1;
static uint32_t s_apex_team_last_ms = 0, s_apex_cap_last_ms = 0;

// Slot of the team channel if it is a PRIVATE channel, else -1.
static int apexTeamResolve() {
  int slot = -1;
#ifdef MAX_GROUP_CHANNELS
  if (s_cfg_apex.team_name[0]) {
    ChannelDetails cd{};
    for (int i = 0; i < MAX_GROUP_CHANNELS; ++i) {
      if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
      if (strncmp(cd.name, s_cfg_apex.team_name, sizeof cd.name) != 0) continue;
      const apex::ChannelKeyKind k = apex::classifyChannelKey(cd.name, cd.channel.secret, apexSha);
      if (apex::channelPrivacy(k) != apex::Privacy::Public) slot = i;
      break;
    }
  }
#endif
  s_apex_team_slot = slot;
  apex::teamTable().channel = slot;
  return slot;
}

static bool apexTeamSendText(const char* text) {
#ifdef MAX_GROUP_CHANNELS
  const int slot = apexTeamResolve();
  if (slot < 0) return false;
  ChannelDetails cd{};
  if (!the_mesh.getChannel(slot, cd)) return false;
  const uint32_t ts = the_mesh.getRTCClock()->getCurrentTimeUnique();
  return sendGroupMessageScoped(slot, cd, ts, the_mesh.getNodePrefs()->node_name, text);
#else
  (void)text; return false;
#endif
}

static bool apexTeamShareNow(bool with_cap) {
  if (!g_lv.task) return false;
  const bool fix = g_lv.task->getGpsFix();
  const double la = g_lv.task->getNodeLat(), lo = g_lv.task->getNodeLon();
  // Only a live GPS fix is shared: never the last known or a hand-set position (0.4.3).
  if (!apexgps::shareable(apexgps::pickPosition(fix, true, true)) || (la == 0.0 && lo == 0.0)) return false;
  char t[48];
  if (apex::encodeTel(la, lo, g_lv.task->getBattMilliVolts(), t, sizeof t) < 0) return false;
  if (with_cap) {
    char cap[80];
    if (apex::encodeCap(the_mesh.getSelfPubKey(), the_mesh.getNodePrefs()->node_name, cap, sizeof cap) > 0)
      apexTeamSendText(cap);
    s_apex_cap_last_ms = millis();
  }
  return apexTeamSendText(t);
}

static void apexTeamTick() {
  static uint32_t s_resolve_ms = 0;
  const uint32_t now = millis();
  if (now - s_resolve_ms > 5000) { s_resolve_ms = now; apexTeamResolve(); }
  if (!s_cfg_apex.team_on || s_apex_team_slot < 0) return;
  const uint32_t iv = (uint32_t)LV_MAX(30, s_cfg_apex.team_iv) * 1000u;
  if (s_apex_team_last_ms && now - s_apex_team_last_ms < iv) return;
  const bool cap_due = !s_apex_cap_last_ms || now - s_apex_cap_last_ms > 6u * 3600u * 1000u;
  if (apexTeamShareNow(cap_due)) s_apex_team_last_ms = now;
  else if (!s_apex_team_last_ms) s_apex_team_last_ms = now - iv + 15000;   // no fix yet: look again in 15 s
}

// ---- team members on the map (called from renderMapMarkers / freeMapMarkers) ----
static constexpr int kApexTeamMarkers = apex::TEAM_MAX;
static lv_obj_t* s_apex_team_mk[kApexTeamMarkers] = {};
static uint32_t s_apex_team_drawn_gen = 0;

static void apexTeamFreeMarkers() {
  for (auto& o : s_apex_team_mk) { if (o && lv_obj_is_valid(o)) lv_obj_del(o); o = nullptr; }
  apexSelfFreeMarkers();
}

static void apexFmtAgeMs(char* out, size_t cap, uint32_t now, uint32_t then) {
  const uint32_t s = (now - then) / 1000;
  if (s < 60) snprintf(out, cap, "%us", (unsigned)s);
  else if (s < 3600) snprintf(out, cap, "%um", (unsigned)(s / 60));
  else snprintf(out, cap, "%uh", (unsigned)(s / 3600));
}

static void apexTeamDrawMarkers(lv_obj_t* parent, double cwx, double cwy) {
  apexTeamFreeMarkers();
  apexCoverageDraw(parent, cwx, cwy);      // 0.4.8.2: the maps on the card, when zoomed out (under the dots)
  apexSelfDrawMarkers(parent, cwx, cwy);   // 0.4.3: last fix / hand-set position, gray
  apexPinsDraw(parent, cwx, cwy);          // 0.4.5: pins
  // (wadamesh already shows "(c) OpenStreetMap" on the map itself: the ODbL attribution stays.)
  apex::TeamTable& t = apex::teamTable();
  s_apex_team_drawn_gen = t.generation();
  const uint32_t now = millis();
  int k = 0;
  for (int i = 0; i < apex::TEAM_MAX && k < kApexTeamMarkers; ++i) {
    const apex::TeamMember& m = t.at(i);
    if (!m.used || !m.heard_ms) continue;
    double wx, wy;
    latLonToWorldPx(m.lat, m.lon, s_map_zoom, &wx, &wy);
    const int sx = (int)(wx - cwx + k_map_canvas_w / 2), sy = (int)(wy - cwy + k_map_canvas_h / 2);
    if (sx < -10 || sx >= k_map_canvas_w + 10 || sy < -10 || sy >= k_map_canvas_h + 10) continue;
    const bool stale = now - m.heard_ms > 15u * 60u * 1000u;
    lv_obj_t* o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, 14, 14);
    lv_obj_set_pos(o, sx - 7, sy - 7);
    lv_obj_set_style_transform_angle(o, 450, LV_PART_MAIN);   // a diamond: team, not a contact dot
    lv_obj_set_style_transform_pivot_x(o, 7, LV_PART_MAIN);
    lv_obj_set_style_transform_pivot_y(o, 7, LV_PART_MAIN);
    lv_obj_set_style_bg_color(o, lv_color_hex(stale ? 0x6B7C88 : AX_CYAN), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(o, lv_color_hex(0x03070D), LV_PART_MAIN);
    lv_obj_set_style_border_width(o, 2, LV_PART_MAIN);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    s_apex_team_mk[k++] = o;
    // name chip: callsign (or node name) + fix age; a sibling, so the diamond's rotation leaves it upright
    char age[8], txt[48];
    apexFmtAgeMs(age, sizeof age, now, m.heard_ms);
    snprintf(txt, sizeof txt, "%s %s", m.alias[0] ? m.alias : m.name, age);
    if (k < kApexTeamMarkers) {
      lv_obj_t* l = lv_label_create(parent);
      lv_label_set_text(l, txt);
      lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
      lv_obj_set_style_text_color(l, lv_color_hex(stale ? 0xC0CCD4 : AX_CYAN), LV_PART_MAIN);
      lv_obj_set_style_bg_color(l, lv_color_hex(0x03070D), LV_PART_MAIN);
      lv_obj_set_style_bg_opa(l, LV_OPA_80, LV_PART_MAIN);
      lv_obj_set_style_radius(l, 3, LV_PART_MAIN);
      lv_obj_set_style_pad_hor(l, 3, LV_PART_MAIN);
      lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
      lv_obj_update_layout(l);
      const lv_coord_t lw = lv_obj_get_width(l);
      lv_obj_set_pos(l, sx > k_map_canvas_w * 2 / 3 ? sx - 12 - lw : sx + 12, sy - 8);
      s_apex_team_mk[k++] = l;
    }
  }
}

// ======================================================================
// Settings pages ("APEX" group) + licenses
// ======================================================================
static lv_obj_t* s_ax_team_lbl = nullptr;

// ---- Team page ----
static void apexTeamPickCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int slot = (int)(intptr_t)lv_event_get_user_data(e);
#ifdef MAX_GROUP_CHANNELS
  ChannelDetails cd{};
  if (!the_mesh.getChannel(slot, cd) || !cd.name[0]) return;
  const apex::ChannelKeyKind k = apex::classifyChannelKey(cd.name, cd.channel.secret, apexSha);
  if (apex::channelPrivacy(k) == apex::Privacy::Public) {
    if (g_lv.task) g_lv.task->showAlert("Blocked: anyone can read a public or #hashtag channel. Positions only go on a private channel.", 3500);
    return;
  }
  snprintf(s_cfg_apex.team_name, sizeof s_cfg_apex.team_name, "%s", cd.name);
  apexCfgSave();
  apexTeamResolve();
  apex::teamTable().clear();
  openSettingsCategory(CAT_APEX_TEAM);   // rebuild with the new choice
#endif
}
static void apexTeamShareCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  s_cfg_apex.team_on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  s_apex_team_last_ms = 0;
  apexCfgSave();
}
static const uint16_t k_team_iv[] = {30, 60, 120, 300, 600};
static void apexTeamIvCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = setChoiceIndex(e);
  if (i < 0 || i >= (int)(sizeof k_team_iv / sizeof k_team_iv[0])) return;
  s_cfg_apex.team_iv = k_team_iv[i];
  apexCfgSave();
}
static void apexTeamSendNowCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (apexTeamResolve() < 0) { if (g_lv.task) g_lv.task->showAlert("Pick a private team channel first", 1800); return; }
  const bool ok = apexTeamShareNow(true);
  if (ok) s_apex_team_last_ms = millis();
  if (g_lv.task) g_lv.task->showAlert(ok ? "Position sent to the team" : "No GPS fix yet", 1600);
}

static void apexTeamListText(char* b, size_t cap) {
  apex::TeamTable& t = apex::teamTable();
  const uint32_t now = millis();
#if defined(WADA_WEB)
  const double la = 25.7740, lo = -80.1910;   // simulator: the demo map's centre
#else
  const double la = g_lv.task ? g_lv.task->getNodeLat() : 0, lo = g_lv.task ? g_lv.task->getNodeLon() : 0;
#endif
  size_t o = 0;
  int n = 0;
  for (int i = 0; i < apex::TEAM_MAX && o + 80 < cap; ++i) {
    const apex::TeamMember& m = t.at(i);
    if (!m.used || !m.heard_ms) continue;
    char age[8]; apexFmtAgeMs(age, sizeof age, now, m.heard_ms);
    char where[40] = "";
    if (la != 0.0 || lo != 0.0) {
      const double d = apex::distanceM(la, lo, m.lat, m.lon);
      const double brg = apex::bearingDeg(la, lo, m.lat, m.lon);
      if (d < 1000) snprintf(where, sizeof where, "%.0f m %s", d, apex::compass8(brg));
      else snprintf(where, sizeof where, "%.1f km %s", d / 1000.0, apex::compass8(brg));
    }
    char batt[12] = "";
    const uint16_t mv = apex::mvFromBattByte(m.radio_batt);
    if (mv) snprintf(batt, sizeof batt, " %d%%", apexBattPct(mv));
    o += snprintf(b + o, cap - o, "%s%s%s%s  %s ago  %s%s\n", m.alias[0] ? m.alias : m.name,
                  m.alias[0] ? " (" : "", m.alias[0] ? m.name : "", m.alias[0] ? ")" : "", age, where, batt);
    ++n;
  }
  if (!n) snprintf(b, cap, "No team positions heard yet.");
}

static void apexBuildTeamSettings() {
  apexTeamResolve();
  {
    lv_obj_t* c = setCard("Team channel");
    setNote(c, "Positions go only on a PRIVATE channel (its own key). Public and #hashtag channels are blocked.");
#ifdef MAX_GROUP_CHANNELS
    ChannelDetails cd{};
    int shown = 0;
    for (int i = 0; i < MAX_GROUP_CHANNELS; ++i) {
      if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
      const apex::ChannelKeyKind k = apex::classifyChannelKey(cd.name, cd.channel.secret, apexSha);
      const bool pub = apex::channelPrivacy(k) == apex::Privacy::Public;
      const bool sel = s_apex_team_slot == i;
      setActionRowRaw(c, pub ? UI_ICON_CIRCLE_ALERT : UI_ICON_LOCK, cd.name,
                      sel ? "team  \xE2\x9C\x93" : pub ? "public: blocked" : "private",
                      apexTeamPickCb, (void*)(intptr_t)i, pub ? SET_DANGER : SET_NORMAL, false);
      ++shown;
    }
    if (!shown) setNote(c, "No channels yet. Create a private channel in Chats (+), share its QR with your team.");
#endif
  }
  {
    lv_obj_t* c = setCard("Share my position");
    setSwitchRow(c, "Share my position", "From this T-Deck's GPS, as #TEL texts that MeshCore Open TAK and its ATAK plugin show as team members.",
                 s_cfg_apex.team_on, apexTeamShareCb);
    static const char* const kIv[] = {"30 s", "1 min", "2 min", "5 min", "10 min"};
    int sel = 2;
    for (int i = 0; i < 5; ++i) if (k_team_iv[i] == s_cfg_apex.team_iv) sel = i;
    setChoiceRow(c, "Every", nullptr, kIv, 5, sel, apexTeamIvCb);
    setActionRow(c, UI_ICON_MAP_PIN, "Send my position now", nullptr, apexTeamSendNowCb);
  }
  {
    lv_obj_t* c = setCard("Team");
    s_ax_team_lbl = setNote(c, "");
    char b[700]; apexTeamListText(b, sizeof b);
    lv_label_set_text(s_ax_team_lbl, b);
    setNote(c, "Team members also show on the map as cyan diamonds with their fix age.");
  }
}

// ---- Licenses ----
static void apexBuildLicensesSettings() {
  {
    lv_obj_t* c = setCard("");
    setNote(c, "APEX Mesh OS. Contains code from MeshCore (MIT, Scott Powell / rippleradios.com) and wadamesh "
               "(GPL-3.0-or-later, ALLFATHER-BV). The complete source code is published with every release.");
  }
  for (int d = 0; d < kApexLicenseDocCount; ++d) {
    const ApexLicenseDoc& doc = kApexLicenseDocs[d];
    lv_obj_t* c = setCard(doc.title);
    char* text = (char*)heap_caps_malloc(doc.len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tinfl_decompressor* dec = (tinfl_decompressor*)heap_caps_malloc(sizeof(tinfl_decompressor), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = false;
    if (text && dec) {
      tinfl_init(dec);
      size_t in = doc.zlen, out = doc.len;
      ok = tinfl_decompress(dec, doc.z, &in, (mz_uint8*)text, (mz_uint8*)text, &out,
                            TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE && out == doc.len;
      text[ok ? doc.len : 0] = '\0';
    }
    if (dec) heap_caps_free(dec);
    if (!ok) { setNote(c, "(could not unpack the text)"); if (text) heap_caps_free(text); continue; }
    // Long texts in ~2 KB labels, cut at line ends: LVGL lays out small labels fast.
    char* p = text;
    while (*p) {
      size_t n = strlen(p);
      if (n > 2000) {
        char* cut = p + 2000;
        while (cut > p + 1000 && *cut != '\n') --cut;
        n = (size_t)(cut - p);
      }
      const char keep = p[n];
      p[n] = '\0';
      lv_obj_t* l = setNote(c, p);
      lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
      p[n] = keep;
      p += n;
      if (*p == '\n') ++p;
    }
    heap_caps_free(text);
  }
}
static void apexLicensesOpenCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  openSettingsCategory(CAT_APEX_LICENSES);
}
// Settings > Device: one row for the licenses (the only place the upstream names appear).
static void apexAboutRows() {
  lv_obj_t* c = setCard("APEX Mesh OS " APEX_VERSION);
  setActionRow(c, UI_ICON_FILE_TEXT, "Open-source licenses", nullptr, apexLicensesOpenCb);
}

// ======================================================================
// Hooks: tick, boot notice, map messages, team texts
// ======================================================================
#if defined(WADA_WEB)
// Simulator only (screenshots): demo team members around this node and APEX_SIM_PAGE
// (storage | maps | team | licenses | map) opens that page a few seconds after boot.
static void apexSimTick() {
  static uint32_t t0 = millis();
  static bool seeded = false, opened = false;
  if (!seeded && millis() - t0 > 2500 && g_lv.task) {
    seeded = true;
    const double la = 25.7740, lo = -80.1910;   // the demo map's centre (downtown Miami)
    struct { const char* nm; double dla, dlo; uint16_t mv; uint32_t age_s; } k[] = {
      {"Alpha", 0.0018, 0.0016, 3950, 20}, {"Bravo", -0.0016, 0.0020, 3700, 140}, {"Charlie", 0.0006, -0.0030, 3600, 1300}};
    apex::TeamTable& t = apex::teamTable();
    const int keep = t.channel;
    t.channel = 77;
    for (auto& m : k) {
      char tel[48], line[96];
      apex::encodeTel(la + m.dla, lo + m.dlo, m.mv, tel, sizeof tel);
      snprintf(line, sizeof line, "%s: %s", m.nm, tel);
      t.onChannelText(77, line, millis() - m.age_s * 1000u);
    }
    char cap[80], line[110];
    static const uint8_t pub[6] = {0xA1, 0xB2, 0xC3, 0xD4, 0xE5, 0xF6};
    apex::encodeCap(pub, "TL-ALPHA", cap, sizeof cap);
    snprintf(line, sizeof line, "Alpha: %s", cap);
    t.onChannelText(77, line, 0);
    t.channel = keep;
    s_cfg_apex.team_on = true;
  }
  const char* pg = getenv("APEX_SIM_PAGE");
  if (!opened && pg && seeded && millis() - t0 > 4600) {   // after apexSim4Seed (4.2 s)
    opened = true;
    closeAppDrawer();
    if (!strcmp(pg, "storage")) openSettingsCategory(CAT_APEX_STORAGE);
    else if (!strcmp(pg, "maps")) openSettingsCategory(CAT_APEX_MAPS);
    else if (!strcmp(pg, "team")) openSettingsCategory(CAT_APEX_TEAM);
    else if (!strcmp(pg, "licenses")) openSettingsCategory(CAT_APEX_LICENSES);
    else if (!strcmp(pg, "device")) openSettingsCategory(CAT_DEVICE);
    else if (!strcmp(pg, "settings")) goToTab(SETTINGS_TAB_INDEX);
    else if (!strcmp(pg, "map")) {
      if (const char* ts = getenv("APEX_SIM_TILES")) touchPrefsSetTileServer(ts);   // e.g. a local map_server.py
      openMapAtCoords(25.7740, -80.1910);
      s_map_location_valid = false;   // no "searched place" pin in the demo
    }
  }
}
#endif

static void apexV03Tick() {
#if defined(WADA_WEB)
  apexSimTick();
  apexRobotTick();
#endif
  apexV04Tick();
  AX_PH("apex:team", apexTeamTick());
  AX_PH("apex:report", apexReportTick());
  // live labels on the open pages
  char b[700];
  if (s_ax_team_lbl && lv_obj_is_valid(s_ax_team_lbl)) { apexTeamListText(b, sizeof b); lv_label_set_text(s_ax_team_lbl, b); }
  else s_ax_team_lbl = nullptr;
  // team positions changed: redraw the map's markers if the map is on screen
  if (s_map_canvas && getActiveTab() == MAP_TAB_INDEX && apex::teamTable().generation() != s_apex_team_drawn_gen)
    renderMapMarkers();
}

// The map's empty-area message (APEX build): point at the APEX map server.
static const char* apexMapNoTilesText() {
  return "No offline map here.\n\nSettings > APEX > Offline maps";
}

// Channel texts that are team positions never show as chat bubbles.
static bool apexHidesTeamText(const char* text) {
  if (!text) return false;
  const char* sep = strstr(text, ": ");
  return apex::isTeamText(sep ? sep + 2 : text);
}

static void apexV03Init() {
  apexCfgLoad();
  apexV04Init();
}
