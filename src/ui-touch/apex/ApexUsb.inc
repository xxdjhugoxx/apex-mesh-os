// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: USB drive mode (Settings > APEX > Storage, and Offline maps).
//
// The T-Deck runs the ESP32-S3's built-in USB serial (ARDUINO_USB_MODE=1). Mass storage needs
// the chip's other USB controller, driven by TinyUSB, so drive mode starts TinyUSB at runtime
// with one mass-storage interface. From then until a restart the computer sees the drive, not
// the USB serial port (the mesh, Bluetooth and the phone app keep working; the T-Deck shows
// "USB serial returns after a restart" in Storage).
//
// The card belongs to ONE side at a time. Start: wait until no file is open on the card,
// stop the map download, unmount (SD.end), then hand the raw sectors to the computer through
// the same driver and the 0.4.4 write hook (retries + SD error log). While the computer has
// it, every mount attempt on the T-Deck is refused (fmSdTryMount checks apexUsbOwnsCard()),
// and the health tick stays off (apexSdBusy()). Done, an eject on the computer, or the cable
// coming out: "no media" to the computer, the card back to the T-Deck, mount, rescan the maps.
// A copy cut short leaves a file whose PMTiles header points past its end: the map and the
// Storage scan both ignore it (apexusb::classify).

static apexusb::State s_usb_state = apexusb::kOff;
static volatile bool s_usb_ev_mount = false, s_usb_ev_eject = false, s_usb_ev_unplug = false;
static volatile uint64_t s_usb_bytes_w = 0, s_usb_bytes_r = 0;
static volatile uint32_t s_usb_t_first = 0, s_usb_t_last = 0;
static lv_obj_t* s_usb_scr = nullptr;
static lv_obj_t* s_usb_status = nullptr;
static lv_obj_t* s_usb_copied = nullptr;
static bool s_usb_paused_dl = false;
   // TinyUSB took the USB port: serial is back after a restart
static char s_usb_before[kAxInstMax][40];
static int s_usb_before_n = 0;
static uint32_t s_usb_gen_wait = 0;      // s_ax_inst_gen to wait for after giving the card back

static bool apexUsbOwnsCard() { return apexusb::cardIsHosts(s_usb_state) || s_usb_state == apexusb::kGiveBack; }

#if APEX_HW && defined(APEX_USB_DRIVE) && defined(HAS_TDECK_GT911)
#include "../ApexUsbHw.h"
static bool apexUsbExpose() {
  apexUsbHwLabelCard(sdDriveNumber());   // a blank card shows as "APEX" on the computer
  fmSdUnmount();
  if (!apexUsbHwExpose(PIN_SD_CS, tdeckSharedSPI(), g_sd_operating_hz ? g_sd_operating_hz : 4000000)) return false;
  s_usb_serial_gone = true;
  return true;
}
static void apexUsbTakeBack() { apexUsbHwTakeBack(); }
static void apexUsbPollHw() {
  ApexUsbHwEvents ev = apexUsbHwTake();
  if (ev.mount) s_usb_ev_mount = true;
  if (ev.eject) s_usb_ev_eject = true;
  if (ev.unplug) s_usb_ev_unplug = true;
  s_usb_bytes_w = ev.bytes_w; s_usb_t_first = ev.t_first; s_usb_t_last = ev.t_last;
}
#else
static bool apexUsbExpose() {
#if defined(WADA_WEB)
  return true;   // simulator: the screens only
#else
  return false;
#endif
}
static void apexUsbTakeBack() {}
static void apexUsbPollHw() {}
#endif

static void apexUsbSetStatus() {
  if (s_usb_status && lv_obj_is_valid(s_usb_status)) lv_label_set_text(s_usb_status, apexusb::status(s_usb_state));
  if (s_usb_copied && lv_obj_is_valid(s_usb_copied)) {
    char b[64];
    apexusb::copied(s_usb_bytes_w, s_usb_t_last - s_usb_t_first, b, sizeof b);
    lv_label_set_text(s_usb_copied, b);
  }
}
static void apexUsbDoneCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_usb_state = apexusb::step(s_usb_state, apexusb::kDone);
  apexUsbSetStatus();
}
static void apexUsbScreenClose() {
  if (s_usb_scr && lv_obj_is_valid(s_usb_scr)) lv_obj_del(s_usb_scr);
  s_usb_scr = nullptr; s_usb_status = nullptr; s_usb_copied = nullptr;
  navMarkDirty();
}
// Full screen, above everything (lv_layer_top), until the card is back.
static void apexUsbScreenOpen() {
  apexUsbScreenClose();
  const lv_coord_t w = lv_disp_get_hor_res(nullptr), h = lv_disp_get_ver_res(nullptr);
  lv_obj_t* s = lv_obj_create(lv_layer_top());
  s_usb_scr = s;
  lv_obj_remove_style_all(s);
  lv_obj_set_size(s, w, h);
  lv_obj_set_style_bg_color(s, lv_color_hex(0x050B12), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_add_flag(s, LV_OBJ_FLAG_CLICKABLE);   // nothing underneath takes a tap
  lv_obj_t* t = lv_label_create(s);
  lv_label_set_text(t, "USB drive mode");
  lv_obj_set_style_text_font(t, &g_font_semi_16, LV_PART_MAIN);
  lv_obj_set_style_text_color(t, lv_color_hex(0x22D3EE), LV_PART_MAIN);
  lv_obj_set_pos(t, 12, 8);
  s_usb_status = lv_label_create(s);
  lv_label_set_long_mode(s_usb_status, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(s_usb_status, w - 24);
  lv_obj_set_style_text_font(s_usb_status, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_usb_status, lv_color_hex(0xE6EDF3), LV_PART_MAIN);   // 0.4.7: was the theme default (dark on dark)
  lv_obj_set_pos(s_usb_status, 12, 38);
  lv_obj_t* st = lv_label_create(s);
  lv_label_set_long_mode(st, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(st, w - 24);
  lv_label_set_text(st, "1. Plug into the computer\n2. Copy maps\n3. Eject, then tap Done");
  lv_obj_set_style_text_font(st, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(st, lv_color_hex(0xDBE7EE), LV_PART_MAIN);
  lv_obj_set_pos(st, 12, 62);
  s_usb_copied = lv_label_create(s);
  lv_obj_set_style_text_font(s_usb_copied, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_usb_copied, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  lv_obj_set_pos(s_usb_copied, 12, h - 76);
  lv_obj_t* b = lv_btn_create(s);
  lv_obj_set_size(b, w - 24, 46);
  lv_obj_set_pos(b, 12, h - 56);
  styleButton(b);
  lv_obj_set_style_bg_color(b, lv_color_hex(0x22D3EE), LV_PART_MAIN);
  lv_obj_add_event_cb(b, apexUsbDoneCb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* bl = lv_label_create(b);
  lv_label_set_text(bl, "Done");
  lv_obj_set_style_text_color(bl, lv_color_hex(0x03111A), LV_PART_MAIN);
  lv_obj_center(bl);
  apexUsbSetStatus();
  navMarkDirty();
}

#if defined(WADA_WEB)
// Simulator: the card is "there" and always idle (the firmware's storage code is not built).
static bool mapSdStorageMounted() { return true; }
static bool sdRuntimeLifecycleBusy() { return false; }
static bool fmSdTryMount() { return true; }
#endif
static void apexUsbStartDo() {
  if (s_usb_state != apexusb::kOff) return;
  if (!mapSdStorageMounted()) { if (g_lv.task) g_lv.task->showAlert("No SD card", 1600); return; }
  s_usb_bytes_w = s_usb_bytes_r = 0; s_usb_t_first = s_usb_t_last = 0;
#if APEX_HW && defined(APEX_USB_DRIVE) && defined(HAS_TDECK_GT911)
  apexUsbHwReset();
#endif
  s_usb_ev_mount = s_usb_ev_eject = s_usb_ev_unplug = false;
  s_usb_before_n = 0;
  for (int i = 0; i < s_ax_inst_n && i < kAxInstMax; ++i) snprintf(s_usb_before[s_usb_before_n++], 40, "%s", s_ax_inst[i].id);
  s_usb_paused_dl = false;
#if APEX_HW && CAP_MAP_PMTILES
  if (s_c4.nq && !s_c4.dl_paused) { s_c4.dl_paused = true; s_usb_paused_dl = true; }   // resumes after Done
  if (s_dl.state == AXD_RUN) s_dl.stop = true;
#endif
  s_usb_state = apexusb::step(s_usb_state, apexusb::kStart);
  apexUsbScreenOpen();
}
static void apexUsbStartCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  showConfirm("Let a computer use the SD card?\n\nMaps and history on the card pause until you tap Done. "
              "The mesh keeps running.", "Start", apexUsbStartDo);
}

// UI task, every tick.
static void apexUsbTick() {
  using namespace apexusb;
  if (s_usb_state == kOff) return;
  if (s_usb_state == kWaitIdle) {
    bool idle = !sdRuntimeLifecycleBusy();
#if APEX_HW && CAP_MAP_PMTILES
    idle = idle && s_dl.state != AXD_RUN && !s_ax_sd_busy;
#endif
    if (!idle) return;
    s_usb_state = step(s_usb_state, kSdIdle);   // -> kExposed: from here no mount on the T-Deck
    if (!apexUsbExpose()) {
      s_usb_state = step(s_usb_state, kExposeFail);
      apexUsbTakeBack();
    } else {
      s_usb_state = step(s_usb_state, kExposeOk);
    }
    apexUsbSetStatus();
    return;
  }
  apexUsbPollHw();
  if (s_usb_ev_mount) { s_usb_ev_mount = false; s_usb_state = step(s_usb_state, kHostMount); }
  if (s_usb_ev_eject) { s_usb_ev_eject = false; s_usb_state = step(s_usb_state, kHostEject); }
  if (s_usb_ev_unplug) { s_usb_ev_unplug = false; s_usb_state = step(s_usb_state, kUnplug); }
  static uint32_t last = 0;
  if (millis() - last > 500) { last = millis(); apexUsbSetStatus(); }
  if (s_usb_state == kGiveBack || s_usb_state == kFailed) {
    const bool failed = s_usb_state == kFailed;
    apexUsbTakeBack();
    s_usb_state = step(s_usb_state, kRemounted);   // -> kOff: mounts allowed again
    const bool ok = fmSdTryMount();
    mapNoteStorageChanged();
#if APEX_HW && CAP_MAP_PMTILES
    if (ok) { apexSdHookInstall(sdDriveNumber()); apexMapUseSd4(); s_usb_gen_wait = s_ax_inst_gen; apexSd4Request(); }
    if (s_usb_paused_dl) { s_c4.dl_paused = false; s_usb_paused_dl = false; s_dl.next_try_ms = millis() + 3000; }
#endif
    apexUsbScreenClose();
    if (g_lv.task) {
      if (failed) g_lv.task->showAlert("USB drive mode could not start", 2500);
      else if (!ok) g_lv.task->showAlert("The SD card did not come back: take it out and put it in again", 3500);
    }
    char b[64];
    apexusb::copied(s_usb_bytes_w, s_usb_t_last - s_usb_t_first, b, sizeof b);
    if (s_usb_bytes_w) Serial.printf("[apex-usb] %s\n", b);
  }
}
// After the card is back and the worker has rescanned it: name the maps that are new.
static void apexUsbNewMapsTick() {
  if (!s_usb_gen_wait || s_ax_inst_gen == s_usb_gen_wait) return;
  s_usb_gen_wait = 0;
  char msg[120] = "";
  int added = 0;
  for (int i = 0; i < s_ax_inst_n; ++i) {
    bool old = false;
    for (int k = 0; k < s_usb_before_n; ++k) if (!strcmp(s_usb_before[k], s_ax_inst[i].id)) old = true;
    if (old) continue;
    const size_t n = strlen(msg);
    if (added++ < 2) snprintf(msg + n, sizeof msg - n, "%s%s", n ? ", " : "", s_ax_inst[i].name);
  }
  if (!g_lv.task) return;
  if (added) {
    const size_t n = strlen(msg);
    snprintf(msg + n, sizeof msg - n, added > 2 ? " and more: installed" : added == 1 ? " map installed" : " maps installed");
    g_lv.task->showAlert(msg, 3500);
  } else if (s_ax_inst_bad) {
    g_lv.task->showAlert("A map file on the card is incomplete: copy it again", 3500);
  }
}

#if defined(WADA_WEB)
// Simulator screenshots: APEX_SIM_PAGE = usb-wait | usb-host | usb-copied
static bool apexUsbSimOpen(const char* pg) {
  if (strncmp(pg, "usb-", 4)) return false;
  s_usb_state = !strcmp(pg, "usb-wait") ? apexusb::kExposed : apexusb::kHostIn;
  if (!strcmp(pg, "usb-copied")) { s_usb_bytes_w = 173746089ull; s_usb_t_first = 1; s_usb_t_last = 1 + 9 * 60000 + 30000; }
  apexUsbScreenOpen();
  return true;
}
#endif
