// APEX Mesh OS 0.4.7: Channels in your area (MIT). Included from UITask.cpp after ApexV047.inc.
//   - the directory: the built-in Florida list, plus the list for each installed state fetched
//     from the map server (channels/<state pack id>.txt, e.g. channels/florida-state.txt) when
//     Wi-Fi is on. Kept in RAM only: no card writes.
//   - Join: the same path as Chats > + > Join (first free slot, saved, the thread list refreshed);
//     a full channel table says so (MAX_GROUP_CHANNELS).
//   - Heard nearby: the channel hashes counted from received group packets in the last 2 hours
//     (ApexHeard.h, fed by MyMesh::logRxRaw; nothing decrypted, nothing sent), named when they
//     match the directory or a common hashtag. One byte, so the names say "probably".
// Pure parts: src/ui-touch/ApexChannels.h (test/test_apex_channels.cpp).

#include "ApexHeard.h"

static void apexChSha(uint8_t* d, size_t dl, const uint8_t* m, int ml) { mesh::Utils::sha256(d, dl, m, ml); }

static const int kAxChMax = 24;
static apexch::Entry* s_axc = nullptr;   // the directory (PSRAM when there is some)
static int s_axc_n = 0;
static char* s_axc_srv = nullptr;          // text fetched from the map server
static volatile bool s_axc_req = false, s_axc_done = false;
static volatile int s_axc_err = 0;

static const int kAxChFl = 8;   // the built-in Florida list
static void apexChBuild() {
  // 0.4.8 field bug: the scratch lists were locals (5.5 KB of stack). Built from a button tap
  // (the wizard's Later / Next) that overflowed the T-Deck's 8-9 KB loop task: a stack-canary
  // reboot, and the unfinished first-boot setup opened again at Welcome. All three lists now
  // live in one heap block (PSRAM when there is some), allocated once.
  static apexch::Entry* tmp = nullptr;   // [kAxChMax] merged list, then [kAxChFl] Florida
  if (!s_axc) {
    const size_t sz = sizeof(apexch::Entry) * (kAxChMax * 2 + kAxChFl);
    apexch::Entry* blk = (apexch::Entry*)ps_malloc(sz);
    if (!blk) blk = (apexch::Entry*)malloc(sz);
    if (!blk) return;
    s_axc = blk;
    tmp = blk + kAxChMax;
  }
  apexch::Entry* fl = tmp + kAxChMax;
  // server lists first (newer), then the built-in Florida list; duplicates (same key) once
  int n = 0;
  if (s_axc_srv && s_axc_srv[0]) n = apexch::parseDir(s_axc_srv, tmp, kAxChMax, apexChSha);
  const int nf = apexch::parseDir(apexch::kFloridaDir, fl, kAxChFl, apexChSha);
  for (int i = 0; i < nf && n < kAxChMax; ++i) {
    bool dup = false;
    for (int j = 0; j < n && !dup; ++j) dup = !memcmp(tmp[j].key, fl[i].key, 16);
    if (!dup) tmp[n++] = fl[i];
  }
  memcpy(s_axc, tmp, sizeof(apexch::Entry) * n);
  s_axc_n = n;
}

// Is this key already one of my channels? (slot, or -1)
static int apexChJoinedSlot(const uint8_t* key16) {
  for (int i = 0; i < MAX_GROUP_CHANNELS; ++i) {
    ChannelDetails cd;
    if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
    if (!memcmp(cd.channel.secret, key16, 16)) return i;
  }
  return -1;
}

#if APEX_HW && CAP_MAP_PMTILES
// Worker task: one GET per installed state pack, appended into s_axc_srv.
static void apexChDirWorker(HTTPClient& http, WiFiClient& cl) {
  if (!s_axc_req) return;
  s_axc_req = false;
  if (WiFi.status() != WL_CONNECTED) { s_axc_err = -4; s_axc_done = true; return; }
  const size_t cap = 8192;
  if (!s_axc_srv) { s_axc_srv = (char*)ps_malloc(cap); if (!s_axc_srv) s_axc_srv = (char*)malloc(cap); }
  if (!s_axc_srv) { s_axc_err = -2; s_axc_done = true; return; }
  size_t len = 0;
  s_axc_srv[0] = 0;
  int got = 0, err = 0;
  for (int i = 0; i < s_ax_inst_n && i < kAxInstMax; ++i) {
    const char* id = s_ax_inst[i].id;
    const size_t il = strlen(id);
    if (il < 7 || strcmp(id + il - 6, "-state")) continue;
    char path[72], url[160];
    snprintf(path, sizeof path, "/channels/%s.txt", id);
    apexServerUrl4(url, sizeof url, path);
    http.setReuse(false);
    if (!http.begin(cl, url)) { err = -1; continue; }
    http.setConnectTimeout(4000);
    http.setTimeout(6000);
    http.setUserAgent(APEX_HTTP_UA);
    const int code = http.GET();
    if (code == 200) {
      WiFiClient* st = http.getStreamPtr();
      const uint32_t t0 = millis();
      while (st && millis() - t0 < 8000 && len + 2 < cap) {
        const int c = st->read();
        if (c < 0) { if (!http.connected() && !st->available()) break; vTaskDelay(pdMS_TO_TICKS(2)); continue; }
        s_axc_srv[len++] = (char)c;
      }
      if (len && s_axc_srv[len - 1] != '\n') s_axc_srv[len++] = '\n';
      s_axc_srv[len] = 0;
      ++got;
    } else if (code != 404) {
      err = code ? code : -1;
    }
    http.end();
  }
  s_axc_err = got ? 0 : err;
  s_axc_done = true;
}
#endif

// ---- the screen ---------------------------------------------------------------------------
static lv_obj_t* s_axc_root = nullptr;
static lv_obj_t* s_axc_list = nullptr;
static lv_obj_t* s_axc_heard = nullptr;
static lv_obj_t* s_axc_note = nullptr;
static bool s_axc_wizard = false;   // opened by the first-boot wizard: the bottom button says Next
static void (*s_axc_after)() = nullptr;

static void apexChFill();
static void apexChClose() {
  if (s_axc_root && lv_obj_is_valid(s_axc_root)) lv_obj_del(s_axc_root);
  s_axc_root = s_axc_list = s_axc_heard = s_axc_note = nullptr;
  if (s_axc_after) { void (*f)() = s_axc_after; s_axc_after = nullptr; f(); }
}
static void apexChCloseCb(lv_event_t* e) { if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexChClose(); }

static void apexChJoinCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED || !g_lv.task) return;
  const int k = (int)(intptr_t)lv_event_get_user_data(e);
  if (k < 0 || k >= s_axc_n) return;
  const apexch::Entry& en = s_axc[k];
  if (apexChJoinedSlot(en.key) >= 0) { g_lv.task->showAlert("Already joined", 1200); return; }
  const int slot = the_mesh.findFirstEmptyChannelSlot();
  if (slot < 0) { g_lv.task->showAlert("Channel table is full: leave a channel first", 2500); return; }
  if (!the_mesh.uiAddOrUpdateChannel(slot, en.name, en.key)) { g_lv.task->showAlert("Failed to save channel", 2000); return; }
  g_lv.task->refreshThreadsFromMesh();
  g_lv.dirty_threads = true;
  char t[64];
  snprintf(t, sizeof t, "Joined %s", en.name);
  g_lv.task->showAlert(t, 1500);
  apexChFill();
}

static const char* apexChKindText(const apexch::Entry& e, uint32_t* col) {
  switch (e.kind) {
    case apexch::kPublic:  *col = 0xF9A825; return "Public";
    case apexch::kHashtag: *col = 0xF9A825; return "Hashtag";
    default:               *col = 0x43A047; return "Private";
  }
}

static void apexChFill() {
  if (!s_axc_list) return;
  lv_obj_clean(s_axc_list);
  apexChBuild();
  const uint32_t now_s = millis() / 1000u;
  apexHeard().age(now_s, 7200u);
  for (int k = 0; k < s_axc_n; ++k) {
    const apexch::Entry& en = s_axc[k];
    lv_obj_t* row = lv_obj_create(s_axc_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(row, 4, LV_PART_MAIN);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_border_width(row, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(row, lv_color_hex(COLOR_BORDER), LV_PART_MAIN);
    lv_obj_t* nm = lv_label_create(row);
    lv_obj_set_style_text_font(nm, &g_font_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(nm, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
    lv_label_set_text(nm, en.name);
    lv_obj_set_pos(nm, 0, 0);
    uint32_t col = 0;
    const char* kind = apexChKindText(en, &col);
    const uint16_t heard = apexHeard().count[en.hash];
    char info[160];
    int n = snprintf(info, sizeof info, "#%06X %s# \xC2\xB7 %s", (unsigned)col, kind, en.purpose[0] ? en.purpose : en.source);
    if (heard) snprintf(info + n, sizeof info - n, "\n#43A047 heard nearby: %u packet%s#", (unsigned)heard, heard == 1 ? "" : "s");
    lv_obj_t* il = lv_label_create(row);
    lv_label_set_recolor(il, true);
    lv_obj_set_width(il, lv_pct(72));
    lv_label_set_long_mode(il, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(il, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(il, lv_color_hex(0xB0BEC5), LV_PART_MAIN);
    lv_label_set_text(il, info);
    lv_obj_set_pos(il, 0, 22);
    const bool joined = apexChJoinedSlot(en.key) >= 0;
    lv_obj_t* b = lv_btn_create(row);
    styleButton(b);
    lv_obj_set_size(b, 70, 30);
    lv_obj_align(b, LV_ALIGN_TOP_RIGHT, 0, 2);
    lv_obj_t* bl = lv_label_create(b);
    lv_label_set_text(bl, joined ? LV_SYMBOL_OK " In" : "Join");
    lv_obj_set_style_text_font(bl, &g_font_14, LV_PART_MAIN);
    lv_obj_center(bl);
    if (joined) lv_obj_add_state(b, LV_STATE_DISABLED);
    else {
      lv_obj_set_style_bg_color(b, lv_color_hex(0x1A73E8), LV_PART_MAIN);
      lv_obj_add_event_cb(b, apexChJoinCb, LV_EVENT_CLICKED, (void*)(intptr_t)k);
    }
  }
  // Heard nearby: hashes not in the directory
  if (s_axc_heard) {
    static char b[700];
    int n = 0;
    const char* extra[1] = { nullptr };
    int shown = 0;
    for (int h = 0; h < 256 && n < (int)sizeof b - 80; ++h) {
      const uint16_t c = apexHeard().count[h];
      if (!c) continue;
      const apexch::Guess g = apexch::guess((uint8_t)h, s_axc, s_axc_n, extra, 0, apexChSha);
      if (g.dir >= 0) continue;   // listed above
      uint8_t mine[16];
      bool own = false;
      for (int i = 0; i < MAX_GROUP_CHANNELS && !own; ++i) {
        ChannelDetails cd;
        if (!the_mesh.getChannel(i, cd) || !cd.name[0]) continue;
        memcpy(mine, cd.channel.secret, 16);
        if (apexch::channelHash(mine, apexChSha) == h) { own = true; n += snprintf(b + n, sizeof b - n, "%s (yours): %u\n", cd.name, (unsigned)c); }
      }
      if (own) { ++shown; continue; }
      if (g.tag[0]) n += snprintf(b + n, sizeof b - n, "probably %s: %u packet%s\n", g.tag, (unsigned)c, c == 1 ? "" : "s");
      else n += snprintf(b + n, sizeof b - n, "private channel %02X: %u packet%s\n", h, (unsigned)c, c == 1 ? "" : "s");
      ++shown;
    }
    if (!shown) snprintf(b, sizeof b, "Nothing else heard in the last 2 hours. Leave the radio on: group packets from channels near you show up here (only the 1-byte channel id is read; nothing is decrypted or sent).");
    else if (n > 0 && b[n - 1] == '\n') b[n - 1] = 0;
    lv_label_set_text(s_axc_heard, b);
  }
  if (s_axc_note) {
    if (s_axc_req) lv_label_set_text(s_axc_note, "Getting the lists for your states...");
    else if (s_axc_done && s_axc_err == -4) lv_label_set_text(s_axc_note, "Built-in Florida list (no Wi-Fi for the online lists).");
    else if (s_axc_done && s_axc_err) lv_label_set_text(s_axc_note, "Built-in Florida list (the map server did not answer).");
    else lv_label_set_text(s_axc_note, "From community lists (Florida: areyoumeshingwith.us). Public and hashtag channels can be read by anyone.");
  }
}

static lv_timer_t* s_axc_tmr = nullptr;
static void apexChTick(lv_timer_t*) {
  if (!s_axc_root || !lv_obj_is_valid(s_axc_root)) {
    s_axc_root = nullptr;
    if (s_axc_tmr) { lv_timer_del(s_axc_tmr); s_axc_tmr = nullptr; }
    return;
  }
  if (s_axc_done) { s_axc_done = false; apexChFill(); }
  static uint32_t last = 0;
  if (millis() - last > 15000u) { last = millis(); apexChFill(); }   // heard counts move
}

static void apexChDiscoverOpen(bool wizard, void (*after)()) {
  if (s_axc_root && lv_obj_is_valid(s_axc_root)) lv_obj_del(s_axc_root);
  s_axc_wizard = wizard;
  s_axc_after = after;
  const lv_coord_t W = lv_disp_get_hor_res(nullptr), H = lv_disp_get_ver_res(nullptr);
  lv_obj_t* root = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(root);
  lv_obj_set_size(root, W, H);
  lv_obj_set_style_bg_color(root, lv_color_hex(0x0B1118), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
  lv_obj_t* top = lv_obj_create(root);
  lv_obj_remove_style_all(top);
  lv_obj_set_size(top, lv_pct(100), 32);
  lv_obj_set_style_pad_hor(top, 6, LV_PART_MAIN);
  lv_obj_t* tl = lv_label_create(top);
  lv_label_set_text(tl, "Channels in your area");
  lv_obj_set_style_text_font(tl, &g_font_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(tl, lv_color_hex(COLOR_TEXT), LV_PART_MAIN);
  lv_obj_align(tl, LV_ALIGN_LEFT_MID, 0, 0);
  lv_obj_t* cb = apexGpsdBtn(top, wizard ? "Next " LV_SYMBOL_RIGHT : LV_SYMBOL_CLOSE, apexChCloseCb);
  lv_obj_set_height(cb, 28);
  lv_obj_align(cb, LV_ALIGN_RIGHT_MID, 0, 0);
  lv_obj_t* body = lv_obj_create(root);
  lv_obj_remove_style_all(body);
  lv_obj_set_width(body, lv_pct(100));
  lv_obj_set_flex_grow(body, 1);
  lv_obj_set_style_pad_hor(body, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_bottom(body, 8, LV_PART_MAIN);
  lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(body, 4, LV_PART_MAIN);
  lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_scroll_dir(body, LV_DIR_VER);
  s_axc_note = apexGps7Text(body, &g_font_12);
  lv_obj_set_style_text_color(s_axc_note, lv_color_hex(0x90A4AE), LV_PART_MAIN);
  s_axc_list = lv_obj_create(body);
  lv_obj_remove_style_all(s_axc_list);
  lv_obj_set_size(s_axc_list, lv_pct(100), LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(s_axc_list, LV_FLEX_FLOW_COLUMN);
  apexGps7Head(body, "Heard nearby");
  s_axc_heard = apexGps7Text(body, &g_font_12);
  s_axc_root = root;
#if APEX_HW && CAP_MAP_PMTILES
  if (WiFi.status() == WL_CONNECTED && s_ax_worker4) { s_axc_req = true; s_axc_done = false; xTaskNotifyGive(s_ax_worker4); }
#endif
  apexChFill();
  if (!s_axc_tmr) s_axc_tmr = lv_timer_create(apexChTick, 1000, nullptr);
}
static void apexChDiscoverCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  closeAddChannelSheet();
  apexChDiscoverOpen(false, nullptr);
}

#if defined(WADA_WEB)
// Simulator: channels (the Florida list; APEX_SIM_HEARD=1 adds heard packets: #weather,
// FloridaMesh, #hurricane, an unknown private channel).
static bool apexChSimOpen(const char* pg) {
  if (strcmp(pg, "channels-discover")) return false;
  if (getenv("APEX_SIM_HEARD")) {
    const char* tags[] = { "#weather", "#hurricane" };
    const uint16_t cnt[] = { 7, 3 };
    for (int i = 0; i < 2; ++i) {
      uint8_t k[16];
      apexch::hashtagKey(tags[i], k, apexChSha);
      for (int j = 0; j < cnt[i]; ++j) apexHeard().note(apexch::channelHash(k, apexChSha), millis() / 1000u);
    }
    uint8_t fm[16];
    apexch::hex16("e9a7128005b364ae010dd6330d693fa6", fm);
    for (int j = 0; j < 12; ++j) apexHeard().note(apexch::channelHash(fm, apexChSha), millis() / 1000u);
    for (int j = 0; j < 4; ++j) apexHeard().note(0xA7, millis() / 1000u);
  }
  closeAppDrawer();
  apexChDiscoverOpen(false, nullptr);
  if (getenv("APEX_SIM_SCROLL") && s_axc_root) {
    lv_obj_t* body = lv_obj_get_child(s_axc_root, 1);
    lv_obj_update_layout(s_axc_root);
    lv_obj_scroll_to_y(body, LV_COORD_MAX, LV_ANIM_OFF);
  }
  return true;
}
#endif
