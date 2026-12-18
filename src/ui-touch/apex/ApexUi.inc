// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors.
//
// APEX Mesh OS UI extras for wadamesh (GPL-3.0). This file is MIT-licensed APEX
// code; the combined firmware is distributed under wadamesh's GPL-3.0.
//
// Included ONCE from UITask.cpp (right before openAppDrawer) when APEX_EXTRAS is
// set, so it can use the touch UI's own helpers and state. Everything APEX adds to
// the screen lives here; UITask.cpp only carries one-line #if APEX_EXTRAS hooks.
//
//   - APEX home: a tile grid (live mini-map, RSSI/SNR graphs, unread badges) that
//     takes the place of the app drawer on the Home tab (Settings > Display >
//     Launcher > Home style). Built from wadamesh's own launcher plumbing, so the
//     tab bar, keypad/trackball focus, Back and badge refresh all behave the same.
//   - Nodes view: a sidebar + card list ("N of M nodes online"), all or repeaters.
//   - Privacy: lock / warning on every chat row and in every open chat, and a
//     one-time confirm before the first send on a public channel.
//   - Delivery: Sending / Sent / Repeated / Delivered (round trip, hops) / Failed
//     for DMs; "heard N times, channels have no ACK" for channel posts.
//   - Channel share: a meshcore://channel/add QR beside the hex key.
//
// It never touches MeshCore's crypto, packet format, ACK or routing logic.

#include "../ApexDelivery.h"
#include "../ApexPrivacy.h"
#include <Preferences.h>


// ---- palette: dark navy, cyan glow (APEX's own; no third-party artwork) ----
static constexpr uint32_t AX_BG      = 0x03070D;
static constexpr uint32_t AX_TILE    = 0x0A1522;
static constexpr uint32_t AX_TILE_HI = 0x11263A;
static constexpr uint32_t AX_EDGE    = 0x0E5C73;
static constexpr uint32_t AX_CYAN    = 0x22D3EE;
static constexpr uint32_t AX_BLUE    = 0x60A5FA;
static constexpr uint32_t AX_TEXT    = 0xE4F4FF;
static constexpr uint32_t AX_SUB     = 0x7C9BB0;
static constexpr uint32_t AX_RED     = 0xEF4444;
static constexpr uint32_t AX_AMBER   = 0xF5A524;
static constexpr uint32_t AX_GREEN   = 0x34D399;

// ======================================================================
// Prefs (own NVS namespace: wadamesh's versioned prefs schema stays untouched)
// ======================================================================
static uint8_t s_apex_home_style = 1;   // 1 = APEX tiles (default), 0 = wadamesh default
static bool    s_apex_pub_warned = false;
static bool    s_apex_wada_drawer = false;   // "Apps" tile: show wadamesh's own drawer this visit

static void apexPrefsLoad() {
  Preferences p;
  if (p.begin("apex", true)) {
    s_apex_home_style = p.getUChar("home", 1);
    s_apex_pub_warned = p.getUChar("pubwarn", 0) != 0;
    p.end();
  }
}
static void apexPrefsSave() {
  Preferences p;
  if (p.begin("apex", false)) {
    p.putUChar("home", s_apex_home_style);
    p.putUChar("pubwarn", s_apex_pub_warned ? 1 : 0);
    p.end();
  }
}
static bool apexHomeEnabled() { return s_apex_home_style != 0; }

// ======================================================================
// Privacy
// ======================================================================
static void apexSha(uint8_t* dest, size_t dest_len, const uint8_t* msg, int msg_len) {
  mesh::Utils::sha256(dest, dest_len, msg, msg_len);
}
// 1 = public (anyone can read), 0 = private, -1 = channel not found.
static int apexChannelIsPublic(const char* name, apex::ChannelKeyKind* kind = nullptr) {
#ifdef MAX_GROUP_CHANNELS
  if (!name || !name[0]) return -1;
  ChannelDetails cd{};
  for (int i = 0; i < MAX_GROUP_CHANNELS; ++i) {
    if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
    if (strncmp(cd.name, name, sizeof cd.name) != 0) continue;
    const apex::ChannelKeyKind k = apex::classifyChannelKey(cd.name, cd.channel.secret, apexSha);
    if (kind) *kind = k;
    return apex::channelPrivacy(k) == apex::Privacy::Public ? 1 : 0;
  }
#else
  (void)name; (void)kind;
#endif
  return -1;
}

static void apexRowBadge(lv_obj_t* row, bool channel, const char* thread_name, lv_coord_t av_x,
                         lv_coord_t av_size) {
  if (!row) return;
  const bool pub = channel && apexChannelIsPublic(thread_name) != 0;   // unknown channel: warn
  lv_obj_t* b = lv_label_create(row);
  lv_obj_add_flag(b, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);
  lv_label_set_text(b, pub ? UI_ICON_CIRCLE_ALERT : UI_ICON_LOCK);
  lv_obj_set_style_text_font(b, &ui_icons_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(b, lv_color_hex(pub ? AX_AMBER : AX_GREEN), LV_PART_MAIN);
  lv_obj_set_style_bg_color(b, lv_color_hex(COLOR_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_pad_all(b, 1, LV_PART_MAIN);
  lv_obj_align(b, LV_ALIGN_LEFT_MID, av_x + av_size - 11, av_size / 2 - 7);
}

// 0.4.6: the privacy chip in the chat HEADER (was a big pill over the messages): a small
// "Public" (amber) / "Private" (green lock) / "Hashtag" (amber) next to "N nodes heard today".
// Tap it: what it means. It never covers a message.
static lv_obj_t* s_apex_pill = nullptr;
static lv_obj_t* s_apex_pill_parent = nullptr;
static int       s_apex_pill_state = -1;
static void apexPillDrop() {
  if (s_apex_pill && lv_obj_is_valid(s_apex_pill)) lv_obj_del(s_apex_pill);
  s_apex_pill = nullptr;
  s_apex_pill_parent = nullptr;
  s_apex_pill_state = -1;
}
static void apexPillTapCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED || !g_lv.task) return;
  const apexux::Chip c = apexux::privacyChip(s_apex_pill_state);
  g_lv.task->showAlert(c.help, 4500);
}
static void apexPillSync() {
  LvChatPanel* p = g_lv.dm.detail_open ? &g_lv.dm : g_lv.ch.detail_open ? &g_lv.ch : nullptr;
  lv_obj_t* host = g_statusbar.root;
  lv_obj_t* sub = g_statusbar.chat_sub;
  if (!p || !p->overlay || !lv_obj_is_valid(p->overlay) || !g_lv.task || !g_lv.task->hasActiveThread() ||
      !host || !sub || !lv_obj_is_valid(sub)) {
    if (s_apex_pill) apexPillDrop();
    return;
  }
  const bool ch = g_lv.task->activeThreadIsChannel();
  int state = 0;   // 0 private DM, 1 private channel, 2 public, 3 hashtag
  if (ch) {
    bool c2; uint16_t unread; uint32_t ts;
    char tname[UITask::MAX_THREAD_NAME + 1];
    apex::ChannelKeyKind k = apex::ChannelKeyKind::Custom;
    int pub = -1;
    if (g_lv.task->getThreadInfo(g_lv.task->activeThreadIdx(), c2, unread, ts, tname, sizeof tname))
      pub = apexChannelIsPublic(tname, &k);
    state = pub == 0 ? 1 : (k == apex::ChannelKeyKind::NameDerived ? 3 : 2);
  }
  // Right after the subtitle text ("N nodes heard today"); on a bar too short for a subtitle,
  // right after the chat's name. Its width follows the text, not the label box.
  const char* st = lv_label_get_text(sub);
  lv_obj_update_layout(sub);
  lv_area_t sa;
  lv_obj_get_coords(sub, &sa);
  // The T-Deck's one-row header clips the subtitle (it sits below the bar): then after the name.
  const bool sub_shown = st && st[0] && !lv_obj_has_flag(sub, LV_OBJ_FLAG_HIDDEN) && sa.y2 <= statusBarCurH();
  lv_obj_t* anchor = sub_shown ? sub : g_statusbar.left_label;
  if (!anchor || !lv_obj_is_valid(anchor)) anchor = sub;
  if (!(s_apex_pill && lv_obj_is_valid(s_apex_pill) && s_apex_pill_parent == anchor && state == s_apex_pill_state)) {
    apexPillDrop();
    const apexux::Chip c = apexux::privacyChip(state);
    const uint32_t col = c.warn ? AX_AMBER : AX_GREEN;
    // A child of the label it follows: the bar re-aligns its own children on every refresh.
    lv_obj_add_flag(anchor, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_t* pill = lv_obj_create(anchor);
    lv_obj_remove_style_all(pill);
    lv_obj_add_flag(pill, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pill, NAV_SKIP_FLAG);
    lv_obj_set_ext_click_area(pill, 6);
    lv_obj_set_size(pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(pill, 2, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(pill, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(pill, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_border_color(pill, lv_color_hex(col), LV_PART_MAIN);
    lv_obj_set_style_border_width(pill, 1, LV_PART_MAIN);
    lv_obj_add_event_cb(pill, apexPillTapCb, LV_EVENT_CLICKED, nullptr);
    if (!c.warn) {
      lv_obj_t* ic = lv_label_create(pill);
      lv_label_set_text(ic, UI_ICON_LOCK);
      lv_obj_set_style_text_font(ic, &ui_icons_16, LV_PART_MAIN);
      lv_obj_set_style_text_color(ic, lv_color_hex(col), LV_PART_MAIN);
      lv_obj_set_style_transform_zoom(ic, 192, LV_PART_MAIN);
    }
    lv_obj_t* tx = lv_label_create(pill);
    lv_label_set_text(tx, c.text);
    lv_obj_set_style_text_font(tx, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(tx, lv_color_hex(col), LV_PART_MAIN);
    s_apex_pill = pill;
    s_apex_pill_parent = anchor;
    s_apex_pill_state = state;
  }
  lv_obj_update_layout(anchor);
  const lv_font_t* f = lv_obj_get_style_text_font(anchor, LV_PART_MAIN);
  lv_point_t sz;
  lv_txt_get_size(&sz, lv_label_get_text(anchor), f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  const lv_coord_t tw = LV_MIN(sz.x, lv_obj_get_width(anchor));
  lv_obj_update_layout(s_apex_pill);
  const lv_coord_t ph = lv_obj_get_height(s_apex_pill);
  const lv_coord_t line_h = lv_font_get_line_height(f);
  lv_obj_set_pos(s_apex_pill, tw + 6, (line_h - ph) / 2);
  lv_obj_move_foreground(s_apex_pill);
}

// One-time warning before the first public send.
static void apexPubConfirmed() {
  s_apex_pub_warned = true;
  apexPrefsSave();
  if (!g_lv.task) return;
  if (g_lv.task->composerSend()) {   // the composer still holds the text that was held back
    for (LvChatPanel* p : { &g_lv.dm, &g_lv.ch })
      if (p->detail_open && p->composer_ta) { lv_textarea_set_text(p->composer_ta, ""); refreshChatDetailAsync(*p); }
    g_lv.dirty_threads = true;
  }
}
static bool apexGatePublicSend(const ChannelDetails& cd) {
  if (s_apex_pub_warned) return false;
  const apex::ChannelKeyKind k = apex::classifyChannelKey(cd.name, cd.channel.secret, apexSha);
  if (apex::channelPrivacy(k) != apex::Privacy::Public) return false;
  showConfirm(k == apex::ChannelKeyKind::NameDerived
                ? "This is a hashtag channel: anyone who knows the name can read it.\nSend anyway? (asked once)"
                : "This is a PUBLIC channel: anyone in range can read it.\nSend anyway? (asked once)",
              "Send", apexPubConfirmed);
  return true;
}

// ======================================================================
// Delivery status (bubble foot)
// ======================================================================
static bool apexChatFoot(const UITask::UIMessage& m, bool channel_mode, char* text, size_t cap,
                         uint32_t* fg, uint8_t* dots, const char* ts) {
  if (!m.outgoing || !text) return false;
  const char* sep = (ts && ts[0]) ? " \xC2\xB7 " : "";
  if (channel_mode || m.channel) {
    const uint8_t reps = m.sent_fp ? the_mesh.uiRepeatsForFp(m.sent_fp) : 0;
    if (reps > 0) {
      if (dots) *dots = (uint8_t)(reps > 5 ? 5 : reps);
      if (fg) *fg = COLOR_GLOW;
      // 0.4.8.3: what was really heard. A channel has no ACK in MeshCore; the repeats are the echoes
      // of our own packet heard back from repeaters (display only: packets, ACKs, routing unchanged).
      snprintf(text, cap, "Repeated \xC3\x97%u%s%s", (unsigned)reps, sep, ts ? ts : "");
    } else {
      snprintf(text, cap, "Sent \xC2\xB7 no repeat heard yet%s%s", sep, ts ? ts : "");
    }
    return true;
  }
  const apex::DEntry* e = apex::deliveryTable().find(m.ack_hash);
  if (!e) return false;
  if (e->st == apex::DState::Delivered && m.deliv_state != UITask::DELIV_DELIVERED) {
    // table first: still fine, onMessageAcked runs right after
  }
  if (!apex::formatDmFoot(text, cap, e, ts)) return false;
  if (fg) {
    switch (e->st) {
      case apex::DState::Delivered: *fg = COLOR_GLOW; break;
      case apex::DState::Repeated:  *fg = AX_BLUE; break;
      case apex::DState::Failed:    *fg = COLOR_STATUS_DANGER_TEXT; break;
      default: break;
    }
  }
  if (dots && e->st == apex::DState::Repeated) *dots = (uint8_t)(e->repeats > 5 ? 5 : e->repeats);
  return true;
}

void UITask::apexMarkAckFailed(uint32_t ack_hash) {
  if (ack_hash == 0) return;
  bool any = false;
  for (int i = 0; i < _ui_msg_cap; ++i) {
    UIMessage& m = _ui_msgs[i];
    if (!m.outgoing || m.channel || m.ack_hash != ack_hash) continue;
    if (m.deliv_state == DELIV_SENT) { m.deliv_state = DELIV_FAILED; any = true; }
  }
  if (any) { g_lv.dirty_timeline = true; g_lv.dirty_threads = true; ++s_deliv_gen; }
}

// ======================================================================
// Channel QR share
// ======================================================================
static void apexChannelShareQr(lv_obj_t* body, int y, const char* name, const uint8_t secret[16]) {
  if (!body || !secret) return;
  char url[160];
  apex::buildChannelShareUrl(url, sizeof url, name ? name : "Channel", secret);
  lv_obj_t* hint = lv_label_create(body);
  lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(hint, lv_pct(100));
  lv_obj_set_style_text_color(hint, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  lv_obj_set_style_text_font(hint, &g_font_12, LV_PART_MAIN);
  lv_label_set_text(hint, "Scan with the MeshCore app (Add channel > Scan QR):");
  lv_obj_set_pos(hint, 2, y);
  // Sized to fit under the sheet's title on a 240 px panel, with a white quiet zone.
  lv_coord_t qs = lv_disp_get_ver_res(nullptr) - STATUSBAR_H - 70;
  if (qs > 160) qs = 160;
  if (qs < 96) qs = 96;
  lv_obj_t* qr = lv_qrcode_create(body, qs, lv_color_hex(0x000000), lv_color_hex(0xFFFFFF));
  lv_qrcode_update(qr, url, strlen(url));
  lv_obj_set_style_border_color(qr, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_set_style_border_width(qr, 4, LV_PART_MAIN);
  const lv_coord_t qy = y + 4 + lv_font_get_line_height(&g_font_12) * 2 + 4;
  lv_obj_set_pos(qr, 2, qy);
  // A spacer past the code so the sheet scrolls until the whole code is on screen.
  lv_obj_t* sp = lv_obj_create(body);
  lv_obj_remove_style_all(sp);
  lv_obj_clear_flag(sp, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_size(sp, 4, 24);
  lv_obj_set_pos(sp, 0, qy + qs + 8);
}
static void apexAfterChannelCreate(const char* name, const uint8_t secret[16]) {
  openChannelShareModal(name, secret);
}

// ======================================================================
// Battery cache (Nodes view): filled when wadamesh's repeater admin gets a status
// ======================================================================
struct ApexBatt { uint8_t pub[4]; uint16_t mv; uint32_t at; };
static ApexBatt s_apex_batt[16];
static void apexNoteBattery(const uint8_t* pub, uint16_t batt_mv) {
  if (!pub || !batt_mv) return;
  int slot = -1, oldest = 0;
  for (int i = 0; i < 16; ++i) {
    if (s_apex_batt[i].mv && memcmp(s_apex_batt[i].pub, pub, 4) == 0) { slot = i; break; }
    if (s_apex_batt[i].at < s_apex_batt[oldest].at) oldest = i;
  }
  if (slot < 0) slot = oldest;
  memcpy(s_apex_batt[slot].pub, pub, 4);
  s_apex_batt[slot].mv = batt_mv;
  s_apex_batt[slot].at = millis() | 1u;
}
static uint16_t apexBattFor(const uint8_t* pub) {
  for (auto& b : s_apex_batt) if (b.mv && memcmp(b.pub, pub, 4) == 0) return b.mv;
  return 0;
}
static int apexBattPct(uint16_t mv) {   // single Li-ion cell, rough
  if (mv == 0) return -1;
  int p = ((int)mv - 3300) * 100 / (4150 - 3300);
  return p < 0 ? 0 : p > 100 ? 100 : p;
}

// ======================================================================
// Shared small builders
// ======================================================================
static lv_obj_t* apexLabel(lv_obj_t* parent, const char* txt, const lv_font_t* f, uint32_t col) {
  lv_obj_t* l = lv_label_create(parent);
  lv_label_set_text(l, txt ? txt : "");
  lv_obj_set_style_text_font(l, f, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(col), LV_PART_MAIN);
  lv_obj_clear_flag(l, LV_OBJ_FLAG_CLICKABLE);
  return l;
}
static void apexStyleTile(lv_obj_t* t) {
  lv_obj_remove_style_all(t);
  lv_obj_clear_flag(t, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(t, lv_color_hex(AX_TILE), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(t, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(t, 9, LV_PART_MAIN);
  lv_obj_set_style_border_color(t, lv_color_hex(AX_EDGE), LV_PART_MAIN);
  lv_obj_set_style_border_width(t, 1, LV_PART_MAIN);
  lv_obj_set_style_border_opa(t, 190, LV_PART_MAIN);
  lv_obj_set_style_bg_color(t, lv_color_hex(AX_TILE_HI), LV_PART_MAIN | LV_STATE_PRESSED);
  // Focus (keypad / trackball nav): a lit cyan edge with a soft outer glow.
  lv_obj_set_style_border_color(t, lv_color_hex(AX_CYAN), LV_PART_MAIN | LV_STATE_FOCUS_KEY);
  lv_obj_set_style_border_width(t, 2, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
  lv_obj_set_style_outline_color(t, lv_color_hex(AX_CYAN), LV_PART_MAIN | LV_STATE_FOCUS_KEY);
  lv_obj_set_style_outline_width(t, 2, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
  lv_obj_set_style_outline_opa(t, 70, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
  lv_obj_set_style_bg_color(t, lv_color_hex(AX_TILE_HI), LV_PART_MAIN | LV_STATE_FOCUS_KEY);
}
static lv_obj_t* apexBadge(lv_obj_t* tile) {
  lv_obj_t* b = lv_label_create(tile);
  lv_obj_add_flag(b, LV_OBJ_FLAG_IGNORE_LAYOUT | LV_OBJ_FLAG_HIDDEN);
  lv_obj_set_style_bg_color(b, lv_color_hex(AX_RED), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_pad_hor(b, 4, LV_PART_MAIN);
  lv_obj_set_style_min_width(b, 16, LV_PART_MAIN);
  lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  lv_obj_set_style_text_font(b, &g_font_semi_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(b, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
  lv_obj_align(b, LV_ALIGN_TOP_RIGHT, -3, 3);
  return b;
}
static void apexBadgeSet(lv_obj_t* b, int n) {
  if (!b || !lv_obj_is_valid(b)) return;
  if (n <= 0) { if (!lv_obj_has_flag(b, LV_OBJ_FLAG_HIDDEN)) lv_obj_add_flag(b, LV_OBJ_FLAG_HIDDEN); return; }
  char t[8];
  snprintf(t, sizeof t, n > 99 ? "99+" : "%d", n);
  setLabelIfChanged(b, t);
  if (lv_obj_has_flag(b, LV_OBJ_FLAG_HIDDEN)) lv_obj_clear_flag(b, LV_OBJ_FLAG_HIDDEN);
}

// ======================================================================
// Mesh snapshot for the tiles and the Nodes view
// ======================================================================
struct ApexCounts { int contacts, repeaters, rooms, online, online_reps, dm_unread, ch_unread, channels; };
static uint32_t apexNow() {
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  return rtc ? rtc->getCurrentTime() : 0;
}
static bool apexOnline(const ContactInfo& c, uint32_t now) {
  return c.lastmod && now >= c.lastmod && now - c.lastmod < 3600u;   // heard in the last hour
}
static void apexCount(ApexCounts& k) {
  memset(&k, 0, sizeof k);
  const uint32_t now = apexNow();
  const int n = the_mesh.getNumContacts();
  ContactInfo c;
  for (int i = 0; i < n; ++i) {
    if (!the_mesh.getContactByIdx((uint32_t)i, c)) continue;
    const bool on = apexOnline(c, now);
    if (c.type == ADV_TYPE_REPEATER) { k.repeaters++; if (on) k.online_reps++; }
    else if (c.type == ADV_TYPE_ROOM) k.rooms++;
    else k.contacts++;
    if (on) k.online++;
  }
  if (g_lv.task) {
    for (int i = 0; i < UITask::MAX_UI_THREADS; ++i) {
      bool ch; uint16_t unread; uint32_t ts; char tn[UITask::MAX_THREAD_NAME + 1];
      if (!g_lv.task->getThreadInfo(i, ch, unread, ts, tn, sizeof tn)) continue;
      if (ch) { k.ch_unread += unread; k.channels++; } else k.dm_unread += unread;
    }
  }
}

// ======================================================================
// APEX home (tile grid)
// ======================================================================
enum ApexAct : uint8_t {
  AX_MSG = 1, AX_CHAN, AX_MAP, AX_RSSI, AX_SNR, AX_NODES, AX_REPS, AX_CONTACTS,
  AX_RADIO, AX_FILES, AX_SETTINGS, AX_ADVERT, AX_APPS, AX_WIDGETS, AX_POWER,
};
struct ApexTileDef { uint8_t act; const char* icon; const char* label; uint8_t col, row, span; };
static const ApexTileDef k_apex_tiles[] = {
  { AX_MSG,      UI_ICON_MESSAGE_SQUARE, "Messages",  0, 0, 1 },
  { AX_CHAN,     UI_ICON_HASH,           "Channels",  1, 0, 1 },
  { AX_MAP,      UI_ICON_MAP,            "Map",       2, 0, 2 },
  { AX_RSSI,     UI_ICON_SIGNAL,         "RSSI",      0, 1, 1 },
  { AX_SNR,      UI_ICON_ACTIVITY,       "SNR",       1, 1, 1 },
  { AX_NODES,    UI_ICON_ROUTE,          "Nodes",     2, 1, 1 },
  { AX_REPS,     UI_ICON_RADIO_TOWER,    "Repeaters", 3, 1, 1 },
  { AX_CONTACTS, UI_ICON_USER,           "Contacts",  0, 2, 1 },
  { AX_RADIO,    UI_ICON_ANTENNA,        "Radio",     1, 2, 1 },
  { AX_FILES,    UI_ICON_FOLDER,         "Files",     2, 2, 1 },
  { AX_SETTINGS, UI_ICON_SETTINGS,       "Settings",  3, 2, 1 },
  { AX_ADVERT,   UI_ICON_RADIO,          "Advert",    0, 3, 1 },
  { AX_APPS,     UI_ICON_LAYOUT_GRID,    "Apps",      1, 3, 1 },
  { AX_WIDGETS,  UI_ICON_HOUSE,          "Widgets",   2, 3, 1 },
  { AX_POWER,    UI_ICON_POWER,          "Power",     3, 3, 1 },
};
static constexpr int kApexTiles = (int)(sizeof k_apex_tiles / sizeof k_apex_tiles[0]);
static constexpr int kApexGraphPts = 16;

struct ApexHome {
  lv_obj_t* root = nullptr;
  lv_obj_t* badge_msg = nullptr;
  lv_obj_t* badge_chan = nullptr;
  lv_obj_t* sub[kApexTiles] = {};
  lv_obj_t* map_area = nullptr;
  lv_obj_t* line_rssi = nullptr;
  lv_obj_t* line_snr = nullptr;
  lv_obj_t* val_rssi = nullptr;
  lv_obj_t* val_snr = nullptr;
  lv_point_t pts_rssi[kApexGraphPts];
  lv_point_t pts_snr[kApexGraphPts];
  lv_coord_t graph_w = 0, graph_h = 0;
  uint32_t rx_seq = 0xFFFFFFFFu;
  uint32_t map_ms = 0;
};
static ApexHome s_ax;
static lv_timer_t* s_apex_timer = nullptr;

static void apexOpenNodes(bool repeaters_only);

static void apexTileCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int act = (int)(intptr_t)lv_event_get_user_data(e);
  switch (act) {
    case AX_MSG:      closeAppDrawer(); chatsFilterApply(0); goToTab(CHAT_INBOX_TAB_INDEX); break;
    case AX_CHAN:     closeAppDrawer(); chatsFilterApply(1); goToTab(CHAT_INBOX_TAB_INDEX); break;
    case AX_MAP:      appLaunch(APPACT_MAP, e); break;
    case AX_RSSI:
    case AX_SNR:
    case AX_RADIO:    appLaunch(APPACT_SIGNAL, e); break;
    case AX_NODES:    apexOpenNodes(false); break;
    case AX_REPS:     apexOpenNodes(true); break;
    case AX_CONTACTS: appLaunch(APPACT_CONTACTS, e); break;
#if CAP_FILESYSTEM || defined(TLORA_PAGER)
    case AX_FILES:    appLaunch(APPACT_FILES, e); break;
#else
    case AX_FILES:    if (g_lv.task) g_lv.task->showAlert("No SD / files on this board", 1500); break;
#endif
    case AX_SETTINGS: appLaunch(APPACT_SETTINGS, e); break;
    case AX_ADVERT:   appLaunch(APPACT_ADVERT, e); break;
    case AX_APPS:     s_apex_wada_drawer = true; renderAppDrawer(true); break;   // wadamesh's own grid
    case AX_WIDGETS:  setHomeDrawer(false); break;                              // wadamesh's Home widgets
    case AX_POWER:    appLaunch(APPACT_POWER, e); break;
    default: break;
  }
}

// Graph: newest RX samples (wadamesh's RX ring), right-aligned, scaled into the tile.
static void apexGraphRefresh() {
  if (!s_ax.line_rssi || !lv_obj_is_valid(s_ax.line_rssi)) return;
  const uint32_t seq = the_mesh.uiRxLogSeq();
  if (seq == s_ax.rx_seq) return;
  s_ax.rx_seq = seq;
  int8_t rssi[kApexGraphPts], snr[kApexGraphPts];
  int n = 0;
  const int cnt = the_mesh.uiRxLogCount();
  for (int i = cnt - 1; i >= 0 && n < kApexGraphPts; --i) {   // oldest first
    MyMesh::UiRxRec r;
    if (!the_mesh.uiRxLogGet((uint8_t)i, r)) continue;
    rssi[n] = r.rssi;
    snr[n] = r.snr_q4;
    n++;
  }
#if defined(WADA_WEB)
  if (n == 0) {   // simulator / screenshot build only: a demo trace, never on a device
    static const int8_t dr[] = { -98, -95, -101, -92, -90, -94, -88, -91, -86, -89, -93, -87, -84, -88, -85, -83 };
    static const int8_t ds[] = { 10, 14, 6, 18, 22, 16, 26, 20, 30, 24, 18, 28, 34, 26, 30, 36 };
    for (n = 0; n < kApexGraphPts; ++n) { rssi[n] = dr[n]; snr[n] = ds[n]; }
  }
#endif
  const lv_coord_t w = s_ax.graph_w, h = s_ax.graph_h;
  auto fill = [&](lv_point_t* pts, const int8_t* v, int lo, int hi, int div) {
    for (int i = 0; i < n; ++i) {
      int val = v[i] / div;
      if (val < lo) val = lo;
      if (val > hi) val = hi;
      pts[i].x = (lv_coord_t)(n > 1 ? (w - 1) * i / (n - 1) : w - 1);
      pts[i].y = (lv_coord_t)((h - 1) - (val - lo) * (h - 1) / (hi - lo));
    }
  };
  if (n > 0) {
    fill(s_ax.pts_rssi, rssi, -130, -40, 1);
    fill(s_ax.pts_snr, snr, -20, 15, 4);
  }
  lv_line_set_points(s_ax.line_rssi, s_ax.pts_rssi, (uint16_t)n);
  lv_line_set_points(s_ax.line_snr, s_ax.pts_snr, (uint16_t)n);
  char b[24];
  if (n > 0) {
    snprintf(b, sizeof b, "%d dBm", (int)rssi[n - 1]);
    setLabelIfChanged(s_ax.val_rssi, b);
    const int s4 = snr[n - 1];
    snprintf(b, sizeof b, "%s%d.%d dB", s4 < 0 ? "-" : "+", abs(s4) / 4, (abs(s4) % 4) * 25 / 10);
    setLabelIfChanged(s_ax.val_snr, b);
  } else {
    setLabelIfChanged(s_ax.val_rssi, "no RX yet");
    setLabelIfChanged(s_ax.val_snr, "no RX yet");
  }
}

// Mini-map: every contact with a shared position as a dot, scaled to the tile.
static void apexMapRefresh() {
  lv_obj_t* a = s_ax.map_area;
  if (!a || !lv_obj_is_valid(a)) return;
  lv_obj_clean(a);
  const lv_coord_t w = lv_obj_get_width(a), h = lv_obj_get_height(a);
  struct P { int32_t lat, lon; uint8_t kind; } pts[40];
  int n = 0;
  const double slat = g_lv.task ? g_lv.task->getNodeLat() : 0.0;
  const double slon = g_lv.task ? g_lv.task->getNodeLon() : 0.0;
  const bool have_self = slat != 0.0 || slon != 0.0;
  if (have_self) pts[n++] = { (int32_t)(slat * 1e6), (int32_t)(slon * 1e6), 0 };
  const int nc = the_mesh.getNumContacts();
  ContactInfo c;
  for (int i = 0; i < nc && n < 40; ++i) {
    if (!the_mesh.getContactByIdx((uint32_t)i, c)) continue;
    if (c.gps_lat == 0 && c.gps_lon == 0) continue;
    pts[n++] = { c.gps_lat, c.gps_lon, (uint8_t)(c.type == ADV_TYPE_REPEATER ? 1 : 2) };
  }
  // grid lines: a faint cyan lattice so the tile reads as a map
  for (int g = 1; g < 4; ++g) {
    lv_obj_t* vl = lv_obj_create(a);
    lv_obj_remove_style_all(vl);
    lv_obj_set_size(vl, 1, h);
    lv_obj_set_pos(vl, w * g / 4, 0);
    lv_obj_set_style_bg_color(vl, lv_color_hex(AX_EDGE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(vl, 70, LV_PART_MAIN);
    lv_obj_t* hl = lv_obj_create(a);
    lv_obj_remove_style_all(hl);
    lv_obj_set_size(hl, w, 1);
    lv_obj_set_pos(hl, 0, h * g / 4);
    lv_obj_set_style_bg_color(hl, lv_color_hex(AX_EDGE), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(hl, 70, LV_PART_MAIN);
  }
#if CAP_GPS
  {
    // 0.4.1: the GPS state without a fix ("GPS 3/9 - go outside"); centred on the last
    // known position (the saved one) when there is one.
    char gs[80];
    if (apexGpsNoFixText(gs, sizeof gs, n == 0)) {
      lv_obj_t* l = apexLabel(a, gs, &g_font_12, n == 0 ? AX_AMBER : AX_SUB);
      lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
      lv_obj_set_width(l, w - 8);
      lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      if (n == 0) { lv_obj_center(l); return; }
      lv_obj_align(l, LV_ALIGN_BOTTOM_MID, 0, -1);
      lv_obj_move_foreground(l);
    }
  }
#endif
  if (n == 0) {
    lv_obj_t* l = apexLabel(a, "no positions yet", &g_font_12, AX_SUB);
    lv_obj_center(l);
    return;
  }
  int32_t lat0 = pts[0].lat, lat1 = pts[0].lat, lon0 = pts[0].lon, lon1 = pts[0].lon;
  for (int i = 1; i < n; ++i) {
    lat0 = LV_MIN(lat0, pts[i].lat); lat1 = LV_MAX(lat1, pts[i].lat);
    lon0 = LV_MIN(lon0, pts[i].lon); lon1 = LV_MAX(lon1, pts[i].lon);
  }
  const int64_t dlat = LV_MAX((int64_t)lat1 - lat0, (int64_t)2000), dlon = LV_MAX((int64_t)lon1 - lon0, (int64_t)2000);
  for (int i = 0; i < n; ++i) {
    const int d = pts[i].kind == 0 ? 7 : 5;
    const lv_coord_t x = (lv_coord_t)(4 + (int64_t)(pts[i].lon - lon0) * (w - 8 - d) / dlon);
    const lv_coord_t y = (lv_coord_t)(4 + (int64_t)(lat1 - pts[i].lat) * (h - 8 - d) / dlat);
    lv_obj_t* dot = lv_obj_create(a);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, d, d);
    lv_obj_set_pos(dot, x, y);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(dot, lv_color_hex(pts[i].kind == 0 ? 0xFFFFFF : pts[i].kind == 1 ? AX_CYAN : AX_BLUE), LV_PART_MAIN);
    if (pts[i].kind == 0) {
      lv_obj_set_style_outline_color(dot, lv_color_hex(AX_CYAN), LV_PART_MAIN);
      lv_obj_set_style_outline_width(dot, 2, LV_PART_MAIN);
      lv_obj_set_style_outline_opa(dot, 120, LV_PART_MAIN);
    }
  }
}

static void apexHomeRefresh(bool full) {
  if (!s_ax.root || !lv_obj_is_valid(s_ax.root)) return;
  ApexCounts k;
  apexCount(k);
  apexBadgeSet(s_ax.badge_msg, k.dm_unread + k.ch_unread);
  apexBadgeSet(s_ax.badge_chan, k.ch_unread);
  char b[32];
  for (int i = 0; i < kApexTiles; ++i) {
    lv_obj_t* l = s_ax.sub[i];
    if (!l || !lv_obj_is_valid(l)) continue;
    b[0] = '\0';
    switch (k_apex_tiles[i].act) {
      case AX_MSG:      snprintf(b, sizeof b, "%d unread", k.dm_unread + k.ch_unread); break;
      case AX_CHAN:     snprintf(b, sizeof b, "%d joined", k.channels); break;
      case AX_NODES:    snprintf(b, sizeof b, "%d/%d on", k.online, k.contacts + k.repeaters + k.rooms); break;
      case AX_REPS:     snprintf(b, sizeof b, "%d/%d on", k.online_reps, k.repeaters); break;
      case AX_CONTACTS: snprintf(b, sizeof b, "%d known", k.contacts); break;
      case AX_RADIO: {
        NodePrefs* np = the_mesh.getNodePrefs();
        if (np) snprintf(b, sizeof b, "%.1f MHz", (double)np->freq);
        break;
      }
      default: break;
    }
    setLabelIfChanged(l, b);
  }
  apexGraphRefresh();
  const uint32_t now = millis();
  if (full || now - s_ax.map_ms > 5000u) { s_ax.map_ms = now; apexMapRefresh(); }
}

static void apexHomeDeleteCb(lv_event_t* e) {
  if (lv_event_get_target(e) == s_ax.root) s_ax = ApexHome{};
}

static bool s_apex_home_shown = false;   // once per boot: open the grid after the first-boot wizard
static void apexRenderHome() {
  s_apex_home_shown = true;
  closeAppDrawer();
  s_apex_wada_drawer = false;
  const lv_coord_t sw = tabContentW();
  const lv_coord_t sh = lv_disp_get_ver_res(nullptr);
  const lv_coord_t vis_h = sh - STATUSBAR_H - TABBAR_H;
  s_appdrawer_root = lv_obj_create(lv_layer_top());
  lv_obj_t* root = s_appdrawer_root;
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, sw, vis_h);
  lv_obj_set_pos(root, tabContentX(), tabContentTop());
  lv_obj_set_style_bg_color(root, lv_color_hex(AX_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_color(root, lv_color_hex(0x071526), LV_PART_MAIN);
  lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_scroll_dir(root, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_ACTIVE);
  lv_obj_set_style_bg_color(root, lv_color_hex(AX_CYAN), LV_PART_SCROLLBAR);
  lv_obj_set_style_width(root, 2, LV_PART_SCROLLBAR);
  lv_obj_set_style_pad_bottom(root, 6, LV_PART_MAIN);
  lv_obj_move_foreground(root);
  lv_obj_add_event_cb(root, appDrawerDeleteCb, LV_EVENT_DELETE, nullptr);
  lv_obj_add_event_cb(root, apexHomeDeleteCb, LV_EVENT_DELETE, nullptr);
  appDrawerCoverContent(true);
  if (s_settings_sheet) { s_settings_hid_drawer = nullptr; settingsHideDrawer(); }
  // The same badge signature wadamesh's drawer records, so its per-tick check
  // (updateGlobalStatusBar) only rebuilds this grid on a real count change.
  {
    const int unread   = g_lv.task ? g_lv.task->getUnreadTotal()        : 0;
    const int mentions = g_lv.task ? g_lv.task->getUnreadMentionCount() : 0;
    s_appdrawer_badge_sig = ((uint32_t)(unread & 0x7FFF) << 16) | (uint32_t)(mentions & 0x0FFF) |
                            ((uint32_t)(s_store_updates & 0xF) << 12) |
                            (s_update_available ? 0x80000000u : 0u);
    s_appdrawer_live = appTilesLiveMask();
  }
  s_ax = ApexHome{};
  s_ax.root = root;

  const int cols = 4, pad = 5, gap = 5;
  const int tile_w = (sw - 2 * pad - (cols - 1) * gap) / cols;
  int tile_h = (vis_h - 2 * pad - 2 * gap) / 3;   // three rows fill the screen; the fourth scrolls
  if (tile_h < 52) tile_h = 52;
  for (int i = 0; i < kApexTiles; ++i) {
    const ApexTileDef& d = k_apex_tiles[i];
    lv_obj_t* t = lv_btn_create(root);
    apexStyleTile(t);
    const int w = tile_w * d.span + gap * (d.span - 1);
    lv_obj_set_size(t, w, tile_h);
    lv_obj_set_pos(t, pad + d.col * (tile_w + gap), pad + d.row * (tile_h + gap));
    lv_obj_add_event_cb(t, apexTileCb, LV_EVENT_CLICKED, (void*)(intptr_t)d.act);
    const bool live = d.act == AX_MAP || d.act == AX_RSSI || d.act == AX_SNR;
    lv_obj_t* ic = apexLabel(t, d.icon, live ? &ui_icons_16 : &ui_icons_20,
                             d.act == AX_POWER ? AX_RED : AX_CYAN);
    lv_obj_t* lb = apexLabel(t, d.label, live ? &g_font_semi_12 : &g_font_12, AX_TEXT);
    if (live) {
      lv_obj_align(ic, LV_ALIGN_TOP_LEFT, 5, 3);
      lv_obj_align(lb, LV_ALIGN_TOP_LEFT, 24, 3);
      const lv_coord_t head = LV_MAX(lv_font_get_line_height(&ui_icons_16), lv_font_get_line_height(&g_font_semi_12));
      const lv_coord_t vh = lv_font_get_line_height(&g_font_12);
      const lv_coord_t gx = 5, gy = head + 4, gw = w - 10, gh = tile_h - gy - 4;
      if (d.act == AX_MAP) {
        lv_obj_t* a = lv_obj_create(t);
        lv_obj_remove_style_all(a);
        lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(a, gw, gh);
        lv_obj_set_pos(a, gx, gy);
        lv_obj_set_style_bg_color(a, lv_color_hex(0x061019), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(a, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(a, 5, LV_PART_MAIN);
        lv_obj_set_style_clip_corner(a, true, LV_PART_MAIN);
        s_ax.map_area = a;
      } else {
        const bool is_rssi = d.act == AX_RSSI;
        lv_obj_t* val = apexLabel(t, "", &g_font_12, is_rssi ? AX_CYAN : AX_GREEN);
        lv_obj_align(val, LV_ALIGN_BOTTOM_RIGHT, -5, -3);
        lv_obj_t* ln = lv_line_create(t);
        lv_obj_clear_flag(ln, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(ln, gx, gy);
        lv_obj_set_size(ln, gw, LV_MAX(8, gh - vh));
        lv_obj_set_style_line_width(ln, 2, LV_PART_MAIN);
        lv_obj_set_style_line_color(ln, lv_color_hex(is_rssi ? AX_CYAN : AX_GREEN), LV_PART_MAIN);
        lv_obj_set_style_line_rounded(ln, true, LV_PART_MAIN);
        s_ax.graph_w = gw;
        s_ax.graph_h = LV_MAX(8, gh - vh);
        if (is_rssi) { s_ax.line_rssi = ln; s_ax.val_rssi = val; }
        else         { s_ax.line_snr = ln;  s_ax.val_snr = val; }
      }
    } else {
      // Icon, name and a live line, stacked by their real font heights (the UI-size
      // setting grows the fonts); the live line goes when the three do not fit.
      const lv_coord_t ih = lv_font_get_line_height(&ui_icons_20);
      const lv_coord_t lh = lv_font_get_line_height(&g_font_12);
      const bool with_sub = ih + 2 * lh + 4 <= tile_h;
      const lv_coord_t top = with_sub ? (tile_h - ih - 2 * lh) / 2 : (tile_h - ih - lh) / 2;
      lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, LV_MAX(1, top));
      lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
      lv_obj_set_width(lb, w - 4);
      lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
      lv_obj_align(lb, LV_ALIGN_TOP_MID, 0, LV_MAX(1, top) + ih);
      if (with_sub) {
        lv_obj_t* sub = apexLabel(t, "", &g_font_12, AX_SUB);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
        lv_obj_set_width(sub, w - 6);
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, LV_MAX(1, top) + ih + lh);
        s_ax.sub[i] = sub;
      }
    }
    if (d.act == AX_MSG)  s_ax.badge_msg = apexBadge(t);
    if (d.act == AX_CHAN) s_ax.badge_chan = apexBadge(t);
  }
  lv_obj_update_layout(root);
  apexTzBannerHome(root);   // 0.4.1: "Time zone not set - tap to choose"
  apexHomeRefresh(true);
}

// ======================================================================
// Nodes view (sidebar + node cards)
// ======================================================================
static lv_obj_t* s_apex_nodes_root = nullptr;
static bool      s_apex_nodes_reps = false;
static void apexNodesClose() {
  if (s_apex_nodes_root) popupClose(&s_apex_nodes_root);
  appPageEnd(apexNodesClose);
}
static void apexNodesSideCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int which = (int)(intptr_t)lv_event_get_user_data(e);
  if (which == 3) return;   // Nodes: already here
  apexNodesClose();
  switch (which) {
    case 0: break;   // Home: the APEX grid is under this page
    case 1: closeAppDrawer(); goToTab(CHAT_INBOX_TAB_INDEX); break;
    case 2: closeAppDrawer(); goToTab(MAP_TAB_INDEX); break;
    case 4: closeAppDrawer(); goToTab(SETTINGS_TAB_INDEX); break;
  }
}
static void apexNodeCardCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const uint32_t idx = (uint32_t)(intptr_t)lv_event_get_user_data(e);
  ContactInfo c;
  if (!the_mesh.getContactByIdx(idx, c)) return;
  openContactActionSheet(idx, c.type == ADV_TYPE_REPEATER, c.name);
}
static void apexFmtAgo(char* out, size_t cap, uint32_t now, uint32_t then) {
  if (!then || now < then) { snprintf(out, cap, "-"); return; }
  const uint32_t d = now - then;
  if (d < 60) snprintf(out, cap, "now");
  else if (d < 3600) snprintf(out, cap, "%um", (unsigned)(d / 60));
  else if (d < 86400) snprintf(out, cap, "%uh", (unsigned)(d / 3600));
  else snprintf(out, cap, "%ud", (unsigned)(d / 86400));
}
static lv_obj_t* apexNodeCard(lv_obj_t* list, lv_coord_t w, const char* icon, const char* name, const char* hash,
                              bool online, const char* line2, const char* ago) {
  lv_obj_t* card = lv_btn_create(list);
  apexStyleTile(card);
  lv_obj_set_size(card, w, 40);
  lv_obj_t* ic = apexLabel(card, icon, &ui_icons_20, online ? AX_CYAN : AX_SUB);
  lv_obj_align(ic, LV_ALIGN_LEFT_MID, 6, 0);
  lv_obj_t* dot = lv_obj_create(card);
  lv_obj_remove_style_all(dot);
  lv_obj_set_size(dot, 7, 7);
  lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(dot, lv_color_hex(online ? AX_GREEN : 0x3A4A57), LV_PART_MAIN);
  lv_obj_align(dot, LV_ALIGN_LEFT_MID, 23, -9);
  lv_obj_t* nm = apexLabel(card, name, &g_font_semi_14, AX_TEXT);
  lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
  lv_obj_set_width(nm, w - 34 - 70);
  lv_obj_align(nm, LV_ALIGN_TOP_LEFT, 34, 3);
  lv_obj_t* l2 = apexLabel(card, line2, &g_font_12, AX_SUB);
  lv_label_set_long_mode(l2, LV_LABEL_LONG_DOT);
  lv_obj_set_width(l2, w - 34 - 40);
  lv_obj_align(l2, LV_ALIGN_BOTTOM_LEFT, 34, -3);
  lv_obj_t* hl = apexLabel(card, hash, &g_font_12, AX_BLUE);
  lv_obj_align(hl, LV_ALIGN_TOP_RIGHT, -6, 4);
  lv_obj_t* al = apexLabel(card, ago, &g_font_12, online ? AX_GREEN : AX_SUB);
  lv_obj_align(al, LV_ALIGN_BOTTOM_RIGHT, -6, -3);
  return card;
}

static void apexOpenNodes(bool repeaters_only) {
  apexNodesClose();
  s_apex_nodes_reps = repeaters_only;
  const lv_coord_t sw = tabContentW();
  const lv_coord_t sh = lv_disp_get_ver_res(nullptr);
  const lv_coord_t vis_h = sh - STATUSBAR_H - TABBAR_H;
  s_apex_nodes_root = lv_obj_create(lv_layer_top());
  lv_obj_t* root = s_apex_nodes_root;
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, sw, vis_h);
  lv_obj_set_pos(root, tabContentX(), tabContentTop());
  lv_obj_set_style_bg_color(root, lv_color_hex(AX_BG), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_move_foreground(root);
  appPageBegin(repeaters_only ? "Repeaters" : "Nodes", apexNodesClose);

  // Left sidebar: home, chats, map, nodes (lit), settings.
  const lv_coord_t side_w = 38;
  const lv_coord_t header_h = statusBarCurH() - STATUSBAR_H;   // the page title's taller bar
  const lv_coord_t side_h = vis_h - header_h;
  lv_obj_t* side = lv_obj_create(root);
  lv_obj_remove_style_all(side);
  lv_obj_clear_flag(side, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_size(side, side_w, side_h);
  lv_obj_set_pos(side, 0, header_h);
  lv_obj_set_style_bg_color(side, lv_color_hex(0x07111C), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(side, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_side(side, LV_BORDER_SIDE_RIGHT, LV_PART_MAIN);
  lv_obj_set_style_border_color(side, lv_color_hex(AX_EDGE), LV_PART_MAIN);
  lv_obj_set_style_border_width(side, 1, LV_PART_MAIN);
  static const char* const kSide[5] = { UI_ICON_HOUSE, UI_ICON_MESSAGE_SQUARE, UI_ICON_MAP, UI_ICON_ROUTE, UI_ICON_SETTINGS };
  const lv_coord_t step = side_h / 5;
  for (int i = 0; i < 5; ++i) {
    lv_obj_t* b = lv_btn_create(side);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, side_w - 8, LV_MIN(step - 6, 32));
    lv_obj_set_pos(b, 4, i * step + (step - LV_MIN(step - 6, 32)) / 2);
    lv_obj_set_style_radius(b, 8, LV_PART_MAIN);
    const bool sel = i == 3;
    lv_obj_set_style_bg_color(b, lv_color_hex(sel ? 0x0C3446 : AX_TILE_HI), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(b, sel ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_set_style_border_color(b, lv_color_hex(AX_CYAN), LV_PART_MAIN);
    lv_obj_set_style_border_width(b, sel ? 1 : 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(b, 2, LV_PART_MAIN | LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(b, apexNodesSideCb, LV_EVENT_CLICKED, (void*)(intptr_t)i);
    lv_obj_t* ic = apexLabel(b, kSide[i], &ui_icons_20, sel ? AX_CYAN : AX_SUB);
    lv_obj_center(ic);
  }

  // Main: header + scrolling card list.
  const lv_coord_t main_x = side_w + 4, main_w = sw - side_w - 8;
  lv_obj_t* hdr = apexLabel(root, "", &g_font_semi_14, AX_CYAN);
  lv_obj_set_pos(hdr, main_x + 2, header_h + 4);
  lv_obj_t* list = lv_obj_create(root);
  lv_obj_remove_style_all(list);
  lv_obj_set_pos(list, main_x, header_h + 24);
  lv_obj_set_size(list, main_w, vis_h - header_h - 26);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 4, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(list, 6, LV_PART_MAIN);
  lv_obj_set_scroll_dir(list, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ACTIVE);
  lv_obj_set_style_bg_color(list, lv_color_hex(AX_CYAN), LV_PART_SCROLLBAR);
  lv_obj_set_style_width(list, 2, LV_PART_SCROLLBAR);

  const uint32_t now = apexNow();
  char l2[64], ago[12], hash[8];
  // This device first: our own battery and identity.
  if (!repeaters_only) {
    const uint16_t mv = batteryMvSmoothed();
    const NodePrefs* np = the_mesh.getNodePrefs();
    if (mv) snprintf(l2, sizeof l2, "%u.%02u V  %d%%  (this T-Deck)", mv / 1000, (mv % 1000) / 10, batteryPercentFromMv(mv));
    else    snprintf(l2, sizeof l2, "this T-Deck");
    snprintf(hash, sizeof hash, "%02X", the_mesh.getSelfPubKey()[0]);
    apexNodeCard(list, main_w - 4, UI_ICON_SMARTPHONE, np && np->node_name[0] ? np->node_name : "Me", hash, true, l2, "you");
  }
  // Contacts sorted by last heard (newest first), capped to keep the page light.
  static constexpr int kMax = 60;
  struct Row { uint32_t idx, heard; };
  static Row rows[kMax];
  int n = 0, total = 0, online = 0;
  const int nc = the_mesh.getNumContacts();
  ContactInfo c;
  for (int i = 0; i < nc; ++i) {
    if (!the_mesh.getContactByIdx((uint32_t)i, c)) continue;
    if (repeaters_only && c.type != ADV_TYPE_REPEATER) continue;
    total++;
    if (apexOnline(c, now)) online++;
    Row r = { (uint32_t)i, c.lastmod };
    if (n < kMax) rows[n++] = r;
    else {   // keep the newest kMax
      int lo = 0;
      for (int k = 1; k < n; ++k) if (rows[k].heard < rows[lo].heard) lo = k;
      if (r.heard > rows[lo].heard) rows[lo] = r;
    }
  }
  for (int a = 1; a < n; ++a) {   // insertion sort, newest first
    Row r = rows[a]; int b = a - 1;
    while (b >= 0 && rows[b].heard < r.heard) { rows[b + 1] = rows[b]; --b; }
    rows[b + 1] = r;
  }
  char h[48];
  snprintf(h, sizeof h, "%d of %d %s online", online, total, repeaters_only ? "repeaters" : "nodes");
  lv_label_set_text(hdr, h);
  for (int i = 0; i < n; ++i) {
    if (!the_mesh.getContactByIdx(rows[i].idx, c)) continue;
    const char* icon = c.type == ADV_TYPE_REPEATER ? UI_ICON_RADIO_TOWER
                     : c.type == ADV_TYPE_ROOM ? UI_ICON_USERS
                     : c.type == ADV_TYPE_SENSOR ? UI_ICON_GAUGE : UI_ICON_USER;
    const uint16_t mv = apexBattFor(c.id.pub_key);
    char route[20];
    if (c.out_path_len == OUT_PATH_UNKNOWN) snprintf(route, sizeof route, "flood");
    else if ((c.out_path_len & 0x3F) == 0) snprintf(route, sizeof route, "direct");
    else snprintf(route, sizeof route, "%u hop%s", (unsigned)(c.out_path_len & 0x3F), (c.out_path_len & 0x3F) == 1 ? "" : "s");
    if (mv) snprintf(l2, sizeof l2, "%u.%02u V  %d%%  %s", mv / 1000, (mv % 1000) / 10, apexBattPct(mv), route);
    else if (c.type == ADV_TYPE_REPEATER) snprintf(l2, sizeof l2, "batt ? (open > Status)  %s", route);
    else snprintf(l2, sizeof l2, "%s", route);
    apexFmtAgo(ago, sizeof ago, now, c.lastmod);
    snprintf(hash, sizeof hash, "%02X", c.id.pub_key[0]);
    lv_obj_t* card = apexNodeCard(list, main_w - 4, icon, c.name[0] ? c.name : "?", hash, apexOnline(c, now), l2, ago);
    lv_obj_add_event_cb(card, apexNodeCardCb, LV_EVENT_CLICKED, (void*)(intptr_t)rows[i].idx);
  }
  if (n == 0) {
    lv_obj_t* l = apexLabel(list, repeaters_only ? "No repeaters heard yet. Send an advert from Home." : "No nodes heard yet.",
                            &g_font_12, AX_SUB);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, main_w - 8);
  }
}

// ======================================================================
// Settings > Display > Launcher > Home style
// ======================================================================
static lv_obj_t* s_apex_style_row = nullptr;
static void apexHomeStyleApply(bool apex_on) {
  s_apex_home_style = apex_on ? 1 : 0;
  apexPrefsSave();
  s_home_is_drawer = apex_on ? true : touchPrefsGetHomeIsDrawer();
  if (getActiveTab() == HOME_TAB_INDEX) {
    if (s_appdrawer_root) closeAppDrawer();
    if (s_home_is_drawer) { s_home_drawer_mode = true; openAppDrawer(); }
    else setHomeDrawer(false);
    if (s_appgrid_sheet) lv_obj_move_foreground(s_appgrid_sheet);
  }
}
static void apexHomeStyleCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexHomeStyleApply((bool)(intptr_t)lv_event_get_user_data(e) == false);   // option 0 = APEX tiles
  appGridChoicePick(s_apex_style_row, apexHomeEnabled() ? 0 : 1);
}
static void apexLauncherRows(lv_obj_t* card, lv_coord_t inner_w) {
  s_apex_style_row = appGridChoiceRow(card, inner_w, "Home style", "APEX tiles", "Classic",
                                      apexHomeEnabled() ? 0 : 1, apexHomeStyleCb);
  appGridChoicePick(s_apex_style_row, apexHomeEnabled() ? 0 : 1);
}

// ======================================================================
// Tick + init
// ======================================================================
static void apexTickCb(lv_timer_t*) {
  // Delivery timeouts -> Failed (wadamesh's bubble then offers tap-to-resend).
  static uint32_t s_gen = 0;
  apex::DeliveryTable& dt = apex::deliveryTable();
  for (int guard = 0; guard < 4; ++guard) {
    const uint32_t failed = dt.tick(millis());
    if (!failed) break;
    if (g_lv.task) g_lv.task->apexMarkAckFailed(failed);
  }
  if (dt.generation() != s_gen) {
    s_gen = dt.generation();
    if (g_lv.dm.detail_open || g_lv.ch.detail_open) { g_lv.dirty_timeline = true; ++s_deliv_gen; }
  }
  apexPillSync();
  if (!s_apex_home_shown && apexHomeEnabled() && !s_setup_root && getActiveTab() == HOME_TAB_INDEX &&
      !s_appdrawer_root && !anyPopupOpen())
    setHomeDrawer(true);   // the wizard was up when Home first opened its launcher
  if (s_apex_wada_drawer && getActiveTab() != HOME_TAB_INDEX) s_apex_wada_drawer = false;
  static uint8_t s_div = 0;
  if (++s_div >= 4) { s_div = 0; apexHomeRefresh(false); apexV03Tick(); }   // ~1 s
}

// Called early in UITask::begin (before lv_init): prefs only, no LVGL calls.
static void apexInit() {
  apexPrefsLoad();
  apexV03Init();
  if (apexHomeEnabled()) s_home_is_drawer = true;   // RAM only: wadamesh's own pref is untouched
}
// Called once the UI is built (LVGL running).
static void apexStartTick() {
  if (!s_apex_timer) s_apex_timer = lv_timer_create(apexTickCb, 250, nullptr);
}
