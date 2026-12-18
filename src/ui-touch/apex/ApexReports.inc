// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.3: crash reports to the SD card by themselves (see ApexReports.h).
// After any crash, watchdog or hang restart, or a safe-mode boot: 20 s after the start, if the
// card is in, the loop task gathers the text (cheap, RAM only) and a low-priority task writes
// /APEX/reports/<date-time>-<version>/summary.txt and core.elf, keeps the newest 10, and gives
// up after 20 s. Nothing waits for it. A toast says where it went.
#include "../ApexReports.h"

static volatile int s_rep_state = 0;     // 0 idle, 1 writing, 2 done, -1 failed
static char s_rep_path[64];

// The device state for the next report (ApexHangWatch keeps the last second in RTC memory).
static void apexReportNoteState() {
  uint8_t b = 0;
  if (g_lv.task) {
    if (g_lv.task->getGpsHadFix()) b |= apexhang::kStGpsHadFix;
    if (g_lv.task->getGpsFix()) b |= apexhang::kStGpsFix;
    if (g_lv.task->isBleEnabled()) b |= apexhang::kStBleOn;
    if (g_lv.task->hasConnection()) b |= apexhang::kStBleLink;
    if (g_lv.task->isScreenOff()) b |= apexhang::kStScreenOff;
  }
#if !defined(WADA_WEB)
  if (WiFi.getMode() != WIFI_OFF) b |= apexhang::kStWifiOn;
  if (WiFi.status() == WL_CONNECTED) b |= apexhang::kStWifiUp;
#endif
  if (mapSdStorageMounted()) b |= apexhang::kStSd;
  apexHangNoteState(b);
}

#if defined(ESP32) && !defined(WADA_WEB)
struct ApexRepJob {
  char dir[64];
  char text[3072];
  size_t text_len;
  size_t core_bytes;
  uint32_t t0;
};
static ApexRepJob* s_rep_job = nullptr;   // PSRAM, freed by the writer

static bool apexRepWriteAll(fs::FS&, File& f, const uint8_t* p, size_t n) { return f.write(p, n) == n; }

// The writer task: files only, time-bounded.
static void apexReportTask(void*) {
  ApexRepJob* j = s_rep_job;
  bool ok = j != nullptr;
  fs::FS& fs = *mapSdStorage();
  char path[96];
  if (ok) {
    fs.mkdir("/APEX");
    fs.mkdir(apexrep::kDir);
    ok = fs.mkdir(j->dir) || fs.exists(j->dir);
  }
  // core.elf first (the summary then says whether it made it).
  bool core_ok = false;
  if (ok && j->core_bytes) {
    const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, nullptr);
    uint8_t* buf = (uint8_t*)heap_caps_malloc(4096, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    snprintf(path, sizeof path, "%s/core.elf", j->dir);
    File f = (part && buf) ? fs.open(path, "w") : File();
    if (f) {
      size_t size = j->core_bytes > part->size ? part->size : j->core_bytes, off = 0;
      core_ok = true;
      while (off < size) {
        if (millis() - j->t0 > apexrep::kDeadlineMs) { core_ok = false; break; }   // never longer than this
        const size_t n = size - off > 4096 ? 4096 : size - off;
        if (esp_partition_read(part, off, buf, n) != ESP_OK || !apexRepWriteAll(fs, f, buf, n)) { core_ok = false; break; }
        off += n;
      }
      f.close();
      if (!core_ok) fs.remove(path);
    }
    if (buf) heap_caps_free(buf);
  }
  if (ok) {
    snprintf(path, sizeof path, "%s/summary.txt", j->dir);
    File f = fs.open(path, "w");
    ok = f && f.write((const uint8_t*)j->text, j->text_len) == j->text_len;
    if (f && j->core_bytes && !core_ok) f.print("\n(core.elf could not be copied: it stays in the T-Deck, Settings > Diagnostics > Export crash report)\n");
    if (f) f.close();
  }
  // index.txt: oldest first; drop the oldest folders past 10.
  if (ok) {
    static char idx[apexrep::kKeep * 64 + 64];
    size_t n = 0;
    snprintf(path, sizeof path, "%s/index.txt", apexrep::kDir);
    if (File r = fs.open(path, "r")) { n = r.read((uint8_t*)idx, sizeof idx - 1); r.close(); }
    idx[n] = 0;
    const char* lines[apexrep::kKeep + 8]; int ln = 0;
    for (char* p = idx; *p && ln < (int)(sizeof lines / sizeof *lines); ) {
      char* e = strchr(p, '\n');
      if (e) *e = 0;
      if (*p && strcmp(p, j->dir)) lines[ln++] = p;
      if (!e) break;
      p = e + 1;
    }
    const int drop = apexrep::toDrop(ln);
    for (int k = 0; k < drop && millis() - j->t0 < apexrep::kDeadlineMs; ++k) {
      char sub[112];
      for (const char* name : {"core.elf", "summary.txt"}) { snprintf(sub, sizeof sub, "%s/%s", lines[k], name); fs.remove(sub); }
      fs.rmdir(lines[k]);
    }
    if (File w = fs.open(path, "w")) {
      for (int k = drop; k < ln; ++k) { w.print(lines[k]); w.print("\n"); }
      w.print(j->dir); w.print("\n");
      w.close();
    }
  }
  if (ok && core_ok) { esp_core_dump_image_erase(); s_crash_dump_size = 0; }   // the card has it now
  if (j) { strlcpy(s_rep_path, j->dir, sizeof s_rep_path); heap_caps_free(j); }
  s_rep_job = nullptr;
  s_rep_state = ok ? 2 : -1;
  vTaskDelete(nullptr);
}
#endif

// From the APEX tick (loop task, once a second).
static void apexReportTick() {
  apexReportNoteState();
  static bool tried = false;
  if (s_rep_state == 2 || s_rep_state == -1) {
    const bool ok = s_rep_state == 2;
    s_rep_state = 0;
    if (g_lv.task) {
      char b[120];
      if (ok) snprintf(b, sizeof b, "Crash report saved on the SD card:\n%s", s_rep_path);
      else snprintf(b, sizeof b, "Crash report: could not write to the SD card");
      g_lv.task->showAlert(b, 4000);
    }
    apexSdFileEvent(ok ? "report" : "report err", ok ? 0 : -1, ok ? 0 : EIO, 0, 0, 0, 0);
  }
  if (tried || millis() < apexrep::kStartAfterMs) return;
  tried = true;
#if defined(ESP32) && !defined(WADA_WEB)
  const char* hang = apexHangLastPhase();
  const apexrep::Trigger t = { apexBootCrashCount() > 0, s_crash_dump_size > 0, hang != nullptr, apexBootSafeMode() };
  if (!apexrep::wanted(t) || !mapSdStorageMounted()) return;
  ApexRepJob* j = (ApexRepJob*)heap_caps_calloc(1, sizeof(ApexRepJob), MALLOC_CAP_SPIRAM);
  if (!j) return;
  // The folder: local date and time when the clock is set, else a running number.
  const time_t now = time(nullptr);
  struct tm l;
  const bool dated = wallClockIsCurrent() && now > (time_t)ClockFloorRTC::MIN_VALID_EPOCH && localtime_r(&now, &l);
  uint32_t seq = 0;
  { Preferences p; if (p.begin("apex", false)) { seq = p.getUInt("rep_n", 0) + 1; p.putUInt("rep_n", seq); p.end(); } }
  char name[48];
  apexrep::folderName(name, sizeof name, dated ? &l : nullptr, seq, APEX_VERSION);
  snprintf(j->dir, sizeof j->dir, "%s/%s", apexrep::kDir, name);
  // The text, gathered here (RAM only).
  static char build[96];
  { esp_app_desc_t const* d = esp_ota_get_app_description(); char h[17]; esp_ota_get_app_elf_sha256(h, sizeof h);
    snprintf(build, sizeof build, "%s %s, ELF sha256 %s", d ? d->date : "?", d ? d->time : "?", h); }
  esp_core_dump_summary_t* cs = (esp_core_dump_summary_t*)heap_caps_calloc(1, sizeof *cs, MALLOC_CAP_SPIRAM);
  const bool have_cs = cs && s_crash_dump_size && esp_core_dump_get_summary(cs) == ESP_OK;
  static apexsdlog::Ring ring;
  apexSdLogCopy(&ring);
  static char lines[apexrep::kLogLines][112];
  const char* lp[apexrep::kLogLines];
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  const uint32_t now_ep = rtc ? rtc->getCurrentTime() : 0, now_ms = millis();
  int ln = 0;
  for (; ln < ring.size() && ln < apexrep::kLogLines; ++ln) {
    const apexsdlog::Event& ev = ring.newest(ln);
    uint32_t age = UINT32_MAX;
    if (ev.epoch && now_ep >= ev.epoch) age = now_ep - ev.epoch;
    else if (!ev.epoch && ev.ms && now_ms >= ev.ms) age = (now_ms - ev.ms) / 1000;
    apexsdlog::line(ev, age, lines[ln], sizeof lines[ln]);
    lp[ln] = lines[ln];
  }
  const ApexPrevRun pr = apexHangPrevRun();
  apexrep::Info in = {};
  in.product = APEX_PRODUCT_NAME; in.version = APEX_VERSION; in.build = build;
  in.reset = resetReasonString(bootResetReason());
  in.boot_summary = apexBootLastSummary(); in.hang_phase = hang ? hang : ""; in.wdt = s_crash_wdt_str;
  in.crash_count = apexBootCrashCount(); in.safe_mode = apexBootSafeMode();
  if (have_cs) {
    in.task = cs->exc_task; in.pc = cs->exc_pc; in.bt = cs->exc_bt_info.bt;
    in.bt_n = (int)cs->exc_bt_info.depth; in.bt_corrupt = cs->exc_bt_info.corrupted;
  }
  in.prev_valid = pr.valid; in.prev_up_s = pr.uptime_s; in.prev_heap_int = pr.heap_int;
  in.prev_largest_int = pr.largest_int; in.prev_psram = pr.heap_psram; in.prev_state = pr.state;
  in.heap_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
  in.largest_int = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
  in.heap_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  in.log = lp; in.log_n = ln;
  in.core_saved = s_crash_dump_size > 0; in.core_bytes = (uint32_t)s_crash_dump_size;
  j->text_len = apexrep::summary(in, j->text, sizeof j->text);
  if (cs) heap_caps_free(cs);
  j->core_bytes = s_crash_dump_size;
  j->t0 = millis();
  s_rep_job = j;
  s_rep_state = 1;
  // Core 0, low priority, its own stack: the loop task never waits for the card.
  if (xTaskCreatePinnedToCore(apexReportTask, "apex_report", 6144, nullptr, 1, nullptr, 0) != pdPASS) {
    heap_caps_free(j); s_rep_job = nullptr; s_rep_state = -1;
  }
#endif
}
