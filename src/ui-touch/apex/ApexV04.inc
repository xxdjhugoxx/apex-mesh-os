// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors.
//
// APEX Mesh OS 0.4 (MIT; the combined firmware is GPL-3.0 with wadamesh). Included once
// from UITask.cpp right after apex/ApexV03.inc.
//
//   - Offline-first map: tiles come from the SD card only. Fetching missing tiles while
//     browsing is a setting, off by default; with it on, tiles land on the card. The zoom
//     stops at the deepest level installed where the map is centred; past a region's edge
//     the last level is enlarged ("max detail for this area"), and a tile nobody has is a
//     calm grid with "Not downloaded" instead of white.
//   - Offline maps by region (City / County / State / Country): ONE PMTiles file per region
//     at /MAPS/<id>/<id>.pmtiles, downloaded as one resumable HTTP stream (Range), several
//     regions side by side, each listed with its size and date, Update and Delete.
//   - Storage: the card's physical size next to the volume the device can use, the real
//     cluster size from FatFs, and the "old partitions" warning (ApexSdLayout.h).
//   - Time: DST Auto / On / Off and a +/- 1 hour quick fix over the zone's POSIX rule, the
//     time source, a zone suggested from GPS (ApexTime.h).
//   - First-boot wizard: "Time and zone" and "Offline maps" steps.
//
// Nothing here changes MeshCore's crypto, packet format, ACK or routing.

#include "../ApexCatalog.h"
#include "../ApexSdLayout.h"
#include "../ApexSdWrite.h"
#include "../ApexSdHook.h"
#include "../ApexFetch.h"
#include "../ApexUsbDrive.h"
#include <unistd.h>
#include "../ApexBootGuard.h"   // 0.4.8.1: safe mode, the download power-save rule
#if APEX_HW
#include <esp_coexist.h>
#include <esp_bt.h>     // esp_bt_controller_get_status (0.4.8.1, B24)
#include <esp_wifi.h>   // esp_wifi_get_ps / esp_wifi_set_ps
#endif
#include "../../helpers/ApexTime.h"
#include "../../helpers/TimeZones.h"

bool apexSdVolumeInfo(uint8_t drive, uint32_t* cluster_bytes, uint8_t* fs_type, uint64_t* free_bytes);   // ApexSdInfo.cpp

#include "../ApexCatalogLimits.h"
// 0.4.8 (B22): 512 regions (0.4.7: 128; the live catalog has 142). test_apex_catalog_size.
static constexpr int kAxQMax = 8, kAxCatMax = apex::kCatalogMax, kAxInstMax = 16;

// ======================================================================
// 0.4 prefs (namespace "apex")
// ======================================================================
struct ApexCfg4 {
  bool fetch_browse = false;   // "Fetch missing tiles while browsing" (off: SD only)
  bool keep_awake = false;     // keep the screen on while a region downloads
  bool dl_paused = false;      // the user paused the queue
  uint8_t nq = 0;              // download queue (resumes after a reboot)
  apex::Region q[kAxQMax];
};
static ApexCfg4 s_c4;

static void apexCfg4Load() {
  Preferences p;
  if (!p.begin("apex", true)) return;
  s_c4.fetch_browse = p.getUChar("fetch_br", 0) != 0;
  s_c4.keep_awake = p.getUChar("keep_aw", 0) != 0;
  s_c4.dl_paused = p.getUChar("dl_pause", 0) != 0;
  const size_t n = p.getBytesLength("dl_q");
  if (n && n % sizeof(apex::Region) == 0 && n / sizeof(apex::Region) <= kAxQMax) {
    p.getBytes("dl_q", s_c4.q, n);
    s_c4.nq = (uint8_t)(n / sizeof(apex::Region));
  }
  p.end();
}
static void apexCfg4Save() {
  Preferences p;
  if (!p.begin("apex", false)) return;
  p.putUChar("fetch_br", s_c4.fetch_browse ? 1 : 0);
  p.putUChar("keep_aw", s_c4.keep_awake ? 1 : 0);
  p.putUChar("dl_pause", s_c4.dl_paused ? 1 : 0);
  if (s_c4.nq) p.putBytes("dl_q", s_c4.q, sizeof(apex::Region) * s_c4.nq);
  else p.remove("dl_q");
  p.end();
}

static bool apexFetchWhileBrowsing() {
#if defined(WADA_WEB)
  if (getenv("APEX_SIM_TILES")) return true;   // simulator pictures: the "installed" region's tiles come from a local test server
#endif
  return s_c4.fetch_browse;
}
#if defined(WADA_WEB)
// Simulator pictures: APEX_SIM_AT=lat,lon moves the demo fix (default: downtown Orlando, the test spot).
// Returns false when it is not set and `dflt` is false.
static bool apexSimAt(double& la, double& lo, bool dflt = true) {
  la = 28.5383; lo = -81.3792;
  const char* s = getenv("APEX_SIM_AT");
  if (s && sscanf(s, "%lf,%lf", &la, &lo) == 2) return true;
  la = 28.5383; lo = -81.3792;
  return dflt;
}
#endif

// ======================================================================
// SD card: sizes, cluster, layout, installed regions (worker-filled)
// ======================================================================
struct ApexSd4 {
  volatile bool valid = false, busy = false;
  bool present = false;
  uint8_t fs_type = 0;             // 1 FAT12, 2 FAT16, 3 FAT32, 4 exFAT
  uint32_t cluster = 0;            // bytes, from FatFs (the mounted volume)
  uint64_t card = 0;               // the card's own size (CSD)
  uint64_t total = 0, used = 0, free = 0;
  apex::sdlayout::Layout layout;
  bool layout_read = false;
  uint32_t hist_files = 0; uint64_t hist_bytes = 0;
  uint64_t maps_bytes = 0;
};
static ApexSd4 s_sd4;
static int s_ax_inst_bad = 0;   // 0.4.5: map files cut short (a copy that was interrupted)
static char s_ax_inst_bad_names[3][40];   // 0.4.8.1: which ones (folder names), for a clear line in Storage
static apex::Region s_ax_inst[kAxInstMax];   // installed regions (region.txt on the card)
static uint64_t s_ax_inst_size[kAxInstMax];  // their .pmtiles size on the card
static volatile int s_ax_inst_n = 0;
static volatile uint32_t s_ax_inst_gen = 0;  // bumped when the list changed

static uint64_t apexSdFree() { return s_sd4.free ? s_sd4.free : (s_sd4.total > s_sd4.used ? s_sd4.total - s_sd4.used : 0); }

// "south-carolina-state" -> "South Carolina" (the line in Storage names the map, not the folder).
static void apexPrettyId(const char* id, char* out, size_t cap) {
  size_t n = 0; bool up = true;
  const char* end = id + strlen(id);
  for (const char* suf : {"-state", "-county", "-city"}) { const size_t l = strlen(suf); if ((size_t)(end - id) > l && !strcmp(end - l, suf)) { end -= l; break; } }
  for (const char* p = id; p < end && n + 1 < cap; ++p) { const char ch = *p == '-' ? ' ' : *p; out[n++] = up && ch >= 'a' && ch <= 'z' ? ch - 32 : ch; up = *p == '-'; }
  if (cap) out[n < cap ? n : cap - 1] = 0;
}
#if APEX_HW && CAP_MAP_PMTILES
static portMUX_TYPE s_ax_mux = portMUX_INITIALIZER_UNLOCKED;

static void apexScanInstalled(uint64_t* maps_bytes) {
  static apex::Region tmp[kAxInstMax];
  static uint64_t tmp_sz[kAxInstMax];
  static char bad_names[3][40];
  int n = 0, bad = 0;
  *maps_bytes = 0;
  File d = SD.open("/MAPS");
  if (d && d.isDirectory()) {
    for (int guard = 0; guard < 64 && n < kAxInstMax; ++guard) {
      bool is_dir = false;
      String e = d.getNextFileName(&is_dir);
      if (!e.length()) break;
      if (!is_dir) continue;
      const char* base = strrchr(e.c_str(), '/');
      base = base ? base + 1 : e.c_str();
      if (!apex::idOk(base)) continue;
      // 0.4.5: the map file decides (a computer may have copied it, with or without region.txt).
      char p[96];
      snprintf(p, sizeof p, "/MAPS/%s/%s.pmtiles", base, base);
      int64_t pm_size = -1;
      bool header_ok = false;
      PmTiles::Header hd{};
      {
        File m = SD.open(p, FILE_READ);
        if (m) {   // a download that never finished is still a .part: no file of this name
          pm_size = (int64_t)m.size();
          uint8_t h[PmTiles::kHeaderBytes];
          header_ok = m.read(h, sizeof h) == sizeof h && PmTiles::checkArchive(h, sizeof h, (uint64_t)pm_size, hd) == PmTiles::kCheckOk;
          m.close();
        }
      }
      uint64_t region_bytes = 0;
      bool have_line = false;
      snprintf(p, sizeof p, "/MAPS/%s/region.txt", base);
      {
        File f = SD.open(p, FILE_READ);
        if (f) {
          char line[256] = {0};
          f.read((uint8_t*)line, sizeof line - 1);
          f.close();
          if (apex::parseRegion(line, tmp[n]) && !strcmp(tmp[n].id, base)) { have_line = true; region_bytes = tmp[n].bytes; }
        }
      }
      const apexusb::Folder k = apexusb::classify(pm_size, header_ok, region_bytes);
      if (k == apexusb::kIncomplete) {   // 0.4.8.1: skipped, and named in Storage
        if (bad < 3) snprintf(bad_names[bad], sizeof bad_names[bad], "%s", base);
        ++bad; continue;
      }
      if (k != apexusb::kInstalled) continue;
      if (!have_line) {
        char line[256];
        apexusb::syntheticLine(base, (uint64_t)pm_size, hd.min_lon_e7 / 1e7f, hd.min_lat_e7 / 1e7f, hd.max_lon_e7 / 1e7f,
                               hd.max_lat_e7 / 1e7f, hd.min_zoom, hd.max_zoom, line, sizeof line);
        if (!apex::parseRegion(line, tmp[n])) {   // no usable bounds in the header: the whole world
          apexusb::syntheticLine(base, (uint64_t)pm_size, -180, -85, 180, 85, hd.min_zoom, hd.max_zoom, line, sizeof line);
          if (!apex::parseRegion(line, tmp[n])) continue;
        }
      }
      tmp_sz[n] = (uint64_t)pm_size;
      *maps_bytes += tmp_sz[n];
      ++n;
    }
  }
  if (d) d.close();
  portENTER_CRITICAL(&s_ax_mux);
  memcpy(s_ax_inst, tmp, sizeof(apex::Region) * n);
  memcpy(s_ax_inst_size, tmp_sz, sizeof(uint64_t) * n);
  s_ax_inst_n = n;
  s_ax_inst_bad = bad;
  memcpy(s_ax_inst_bad_names, bad_names, sizeof bad_names);
  ++s_ax_inst_gen;
  portEXIT_CRITICAL(&s_ax_mux);
}

static void apexDirBytes4(const char* path, uint32_t& files, uint64_t& bytes, int depth) {
  File d = SD.open(path);
  if (!d || !d.isDirectory()) return;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    if (f.isDirectory()) { if (depth < 3) { char p[96]; snprintf(p, sizeof p, "%s/%s", path, f.name()); apexDirBytes4(p, files, bytes, depth + 1); } }
    else { ++files; bytes += f.size(); }
    f.close();
  }
}

static void apexSdStat4Worker() {
  ApexSd4 st;
  st.present = mapSdStorageMounted();
  if (st.present) {
    st.card = SD.cardSize();
    st.total = SD.totalBytes();
    st.used = SD.usedBytes();
    // The volume FatFs mounted: its cluster size and type (exact, from the mount itself).
    uint32_t cl = 0; uint8_t ft = 0; uint64_t fr = 0;
    if (apexSdVolumeInfo(sdDriveNumber(), &cl, &ft, &fr)) { st.cluster = cl; st.fs_type = ft; st.free = fr; }
    // The card's partitions (to explain a volume much smaller than the card).
    st.layout = apex::sdlayout::parse([](uint64_t lba, uint8_t* buf) {
      if (lba > 0xFFFFFFFFull) return false;
      for (int i = 0; i < 3; ++i) { if (SD.readRAW(buf, (uint32_t)lba)) return true; vTaskDelay(pdMS_TO_TICKS(20)); }
      return false;
    });
    st.layout_read = st.layout.scheme != apex::sdlayout::kUnknown;
    if (!st.cluster && st.layout.vol()) { st.cluster = st.layout.vol()->cluster; st.fs_type = (uint8_t)st.layout.vol()->fs; }
    apexDirBytes4("/meshcomod/history", st.hist_files, st.hist_bytes, 0);
    apexScanInstalled(&st.maps_bytes);
  } else {
    portENTER_CRITICAL(&s_ax_mux); s_ax_inst_n = 0; ++s_ax_inst_gen; portEXIT_CRITICAL(&s_ax_mux);
  }
  st.valid = true;
  st.busy = false;
  s_sd4 = st;
}
#endif

// ======================================================================
// Catalog + region downloads (worker task on core 0, beside Wi-Fi)
// ======================================================================
static apex::Region* s_ax_cat = nullptr;     // PSRAM, kAxCatMax
static volatile int s_ax_cat_n = 0;
static volatile int s_ax_cat_err = 0;        // 0 ok, HTTP code, or <0
static volatile bool s_ax_cat_done = false;
static volatile uint32_t s_ax_cat_bytes = 0;  // 0.4.8: received so far (the screen shows it)
static volatile int s_ax_cat_dropped = 0;     // 0.4.8: regions past kAxCatMax (said on screen, never silent)

enum : uint8_t { AXD_IDLE, AXD_WAIT_WIFI, AXD_RUN };
struct ApexDl {
  volatile uint8_t state = AXD_IDLE;
  volatile bool stop = false;
  volatile bool req_stat = false, req_cat = false, req_dl = false, req_del = false;
  volatile bool finished = false, installed = false;
  volatile uint64_t have = 0, total = 0, run_start_have = 0;
  volatile uint32_t run_start_ms = 0;
  char del_id[40] = "";
  char msg[72] = "";
  bool we_turned_wifi_on = false;
  uint32_t next_try_ms = 0, wait_until_ms = 0;
  bool cat_after_wifi = false;
  // 0.4.3: what the last run's card write failure was (apexsd::Fail), and how many in a row.
  volatile uint8_t fail = 0;
  int fails = 0;
  bool err_stop = false;          // 3 automatic retries used up: the user taps Retry
  volatile bool req_test = false; // Storage > Test card write
  // 0.4.4: silent recovery after a failed write (apexsdlog::Recovery), per region.
  apexsdlog::Recovery rec;
  char rec_id[40] = "";
  volatile uint8_t action = 0;     // apexsdlog::Action for the supervisor (UI task)
  volatile bool recover = false;   // next run: reopen, true size, truncate to 8 KB, resume
  volatile bool quarantine = false;// next run: set the .part aside (bad spot) and start the region again
};
static ApexDl s_dl;
static bool s_ax4_dl_rebuild = false;
static volatile bool s_ax_sd_busy = false;   // a download or the card test owns the card (see apexSdBusy)
static bool apexSdBusy() { return s_ax_sd_busy || apexUsbOwnsCard() || apexTwBusy(); }   // 0.4.5: the computer has the card; 0.4.8.3: the map tile worker reads
static char s_ax_test_msg[320] = "";
static volatile bool s_ax_test_stress = false, s_ax_test_stop = false, s_ax_test_running = false;
static volatile bool s_ax_test_speed = false;   // 0.4.5: the download speed test instead of the card test
static volatile bool s_ax_test_done = false;   // the Download card's Pause/Resume/Retry row changed

// The fallback server (a build option, e.g. a home server) is used after the configured one did not answer.
static volatile bool s_ax_use_fb = false;
static bool apexFallbackAvail() {
  return APEX_MAP_SERVER_FALLBACK[0] && strcmp(APEX_MAP_SERVER_FALLBACK, s_cfg_apex.map_srv) != 0;
}
static void apexServerUrl4(char* out, size_t cap, const char* path) {
  const char* s = (s_ax_use_fb && apexFallbackAvail()) ? APEX_MAP_SERVER_FALLBACK : s_cfg_apex.map_srv;
  snprintf(out, cap, "%s%s%s", strncmp(s, "http://", 7) ? "http://" : "", s, path);
}

#if APEX_HW && CAP_MAP_PMTILES
static TaskHandle_t s_ax_worker4 = nullptr;

static void apexFetchCatalog1(HTTPClient& http, WiFiClient& cl) {
  if (!s_ax_cat) { s_ax_cat_err = -2; return; }
  char url[128];
  apexServerUrl4(url, sizeof url, "/catalog.txt");
  http.setReuse(false);
  if (!http.begin(cl, url)) { s_ax_cat_err = -1; return; }
  http.setConnectTimeout(4000);
  http.setTimeout(6000);
  http.setUserAgent(APEX_HTTP_UA);
  const int code = http.GET();
  if (code != 200) { http.end(); s_ax_cat_err = code ? code : -1; return; }
  // 0.4.8 (B22): read in blocks (0.4.7 read one byte per call: ~28 000 calls for today's catalog)
  // into a line reader; nothing but one line is kept. 20 s in all, then what arrived is used.
  WiFiClient* st = http.getStreamPtr();
  static apex::CatalogReader rd;   // static: the worker's stack is small
  static char blk[1024];
  rd.begin(s_ax_cat, kAxCatMax);
  s_ax_cat_bytes = 0;
  const int total = http.getSize();   // -1 when the server does not say
  const uint32_t t0 = millis();
  uint32_t last = millis();
  bool timed_out = false;
  while (st) {
    if (millis() - t0 > 20000 || millis() - last > 8000) { timed_out = true; break; }
    const int a = st->available();
    if (a <= 0) {
      if (!http.connected()) break;
      if (total > 0 && (int)rd.bytes >= total) break;
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    const int got = st->read((uint8_t*)blk, (size_t)(a < (int)sizeof blk ? a : (int)sizeof blk));
    if (got <= 0) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
    rd.feed(blk, (size_t)got);
    s_ax_cat_bytes = rd.bytes;
    last = millis();
  }
  rd.finish();
  http.end();
  s_ax_cat_n = rd.n;
  s_ax_cat_dropped = rd.dropped;
  s_ax_cat_err = rd.n ? 0 : (timed_out ? -5 : -3);
  Serial.printf("[apex-maps] catalog: %d regions (%d over the limit, %d bad lines), %lu bytes%s\n", rd.n, rd.dropped,
                rd.bad, (unsigned long)rd.bytes, timed_out ? ", timed out" : "");
}

// The configured server first; if it does not answer and the build has a fallback, that one (and the downloads
// follow whichever answered).
static void apexFetchCatalog(HTTPClient& http, WiFiClient& cl) {
  s_ax_use_fb = false;
  apexFetchCatalog1(http, cl);
  if (s_ax_cat_err && apexFallbackAvail()) {
    s_ax_use_fb = true;
    apexFetchCatalog1(http, cl);
    if (s_ax_cat_err) s_ax_use_fb = false;
  }
}

// 0.4.8 (B22): a catalog request is answered within seconds even while a region downloads (the
// download used to hold the worker for the whole file: "Asking the map server..." for an hour).
// Its own HTTP client, so the download's connection is untouched.
static void apexCatalogService() {
  if (!s_dl.req_cat) return;
  s_dl.req_cat = false;
  static HTTPClient* h = nullptr;
  static WiFiClient* c = nullptr;
  if (!h) h = new HTTPClient();
  if (!c) c = new WiFiClient();
  if (WiFi.status() == WL_CONNECTED) apexFetchCatalog(*h, *c);
  else s_ax_cat_err = -4;
  s_ax_cat_done = true;
}

// ---- 0.4.3: card writes (the map download and "Test card write" share this path) ----
// The card is held busy for sdRuntimeLifecycleBusy(): wadamesh's SD health tick must not
// SD.end() + remount it under our open file (it guards its own firmware and emoji
// downloads the same way, #734 / #831; 0.4.2's map download was missing from that list).
static size_t kAxChunk = 8192;   // one write (0.4.5: 32 KB when internal RAM allows, see apexSdBounceReady)
static uint8_t* s_ax_bounce = nullptr;     // internal RAM (never PSRAM) for the SD driver

static const char* apexErrnoName(int e) {
  switch (e) {
    case EIO: return "EIO=FR_DISK_ERR/FR_INT_ERR";
    case ETIMEDOUT: return "ETIMEDOUT=FR_TIMEOUT";
    case ENOSPC: return "ENOSPC=no free cluster";
    case ENODEV: return "ENODEV=FR_NOT_READY";
    case EBADF: return "EBADF=FR_INVALID_OBJECT";
    case EACCES: return "EACCES=FR_DENIED";
    case ENFILE: return "ENFILE=too many open files";
    case ENOENT: return "ENOENT=no path";
    default: return "?";
  }
}
static void apexSdFileEvent(const char* call, int ret, int err, size_t req, size_t put, uint64_t off, uint8_t retry);
static void apexSdLog(const char* call, int ret, int err, size_t req, size_t put, const char* path, uint64_t off) {
  apexSdFileEvent(call, ret, err, req, put, off, (uint8_t)s_dl.rec.used());
#if !WADA_WEB
  extern uint32_t g_sd_operating_hz;
  Serial.printf("[apex-sd] %s failed ret=%d errno=%d (%s) req=%u wrote=%u path=%s off=%llu heap=%u int_largest=%u sd_hz=%lu\n",
                call, ret, err, apexErrnoName(err), (unsigned)req, (unsigned)put, path ? path : "-", (unsigned long long)off,
                (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                (unsigned long)g_sd_operating_hz);
#endif
}

struct ApexSdW {
  File f;
  const char* path = nullptr;
  uint64_t off = 0;   // file offset of the bounce buffer's first byte
  size_t n = 0;       // bytes waiting in the bounce buffer
  int err = 0;
};
static bool apexSdFlush(ApexSdW& w) {
  if (!w.n) return true;
  errno = 0;
  const size_t put = w.f.write(s_ax_bounce, w.n);
  if (put != w.n) {
    w.err = errno ? errno : EIO;
    apexSdLog("File.write", (int)put, w.err, w.n, put, w.path, w.off);
    return false;
  }
  w.off += put;
  w.n = 0;
  return true;
}
// Copy into the bounce buffer; write whenever the file offset reaches a chunk boundary, so
// FatFs sends whole sectors straight to the card (multi-block writes) and the bus lock is
// released between chunks (radio RX/TX and the display get the bus every ~20 ms).
static bool apexSdPut(ApexSdW& w, const uint8_t* p, size_t len) {
  while (len) {
    const size_t want = apexsd::alignedTake(w.off, kAxChunk);
    const size_t k = LV_MIN(want - w.n, len);
    memcpy(s_ax_bounce + w.n, p, k);
    w.n += k; p += k; len -= k;
    if (w.n == want) {
      if (!apexSdFlush(w)) return false;
      vTaskDelay(1);
    }
  }
  return true;
}
static bool apexSdBounceReady() {
  if (!s_ax_bounce) {
    // 32 KB (64 sectors, one CMD25) only with plenty of internal RAM left for Wi-Fi/BLE; else 16, else 8.
    const size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    for (size_t c : { (size_t)32768, (size_t)16384, (size_t)8192 }) {
      if (c > 8192 && big < c + 48 * 1024) continue;
      s_ax_bounce = (uint8_t*)heap_caps_malloc(c, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      if (s_ax_bounce) { kAxChunk = c; break; }
    }
  }
  if (!s_ax_bounce) apexSdLog("bounce alloc", 0, ENOMEM, kAxChunk, 0, nullptr, 0);
  return s_ax_bounce != nullptr;
}
static uint64_t apexSdFreeNow(uint32_t* cluster) {
  uint32_t cl = 0; uint8_t ft = 0; uint64_t fr = 0;
  if (!apexSdVolumeInfo(sdDriveNumber(), &cl, &ft, &fr)) return apexsd::kUnknown;
  if (cluster) *cluster = cl;
  return fr;
}
// Which SPI controller drives SCLK (GPIO40) / MOSI (GPIO41): logged once, so a serial
// log shows the display, the radio and the card are on one controller (one bus lock).
static void apexSdLogBus() {
#if !WADA_WEB && defined(LILYGO_TDECK) && CONFIG_IDF_TARGET_ESP32S3
  static bool done = false;
  if (done) return;
  done = true;
  const unsigned s40 = GPIO.func_out_sel_cfg[40].func_sel, s41 = GPIO.func_out_sel_cfg[41].func_sel;
  Serial.printf("[apex-sd] GPIO40 out=%u GPIO41 out=%u (SPI3/HSPI clk=%u d=%u, SPI2/FSPI clk=%u d=%u)\n",
                s40, s41, (unsigned)SPI3_CLK_OUT_IDX, (unsigned)SPI3_D_OUT_IDX, (unsigned)FSPICLK_OUT_IDX, (unsigned)FSPID_OUT_IDX);
#endif
}
static void apexSdFileEvent(const char* call, int ret, int err, size_t req, size_t put, uint64_t off, uint8_t retry) {
  apexsdlog::Event e{};
  e.ms = millis();
  snprintf(e.call, sizeof e.call, "%s", call);
  e.ret = (int16_t)ret; e.err = (int16_t)err;
  e.req = (uint32_t)req; e.put = (uint32_t)put;
  e.off_kb = (uint32_t)(off / 1024);
  e.retry = retry;
#if !WADA_WEB
  extern uint32_t g_sd_operating_hz;
  e.sd_khz = (uint16_t)(g_sd_operating_hz / 1000);
  e.heap_kb = (uint16_t)(ESP.getFreeHeap() / 1024);
  e.largest_kb = (uint16_t)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  e.epoch = rtc ? rtc->getCurrentTime() : 0;
#endif
  apexSdLogPush(e);
}
static void apexDlFail(uint8_t why, int err, uint64_t need) {
  uint32_t cl = 0;
  const uint64_t fr = apexSdFreeNow(&cl);
  const apexsd::Fail f = (apexsd::Fail)(why ? why : apexsd::classify(err, fr, need, mapSdStorageMounted(), cl ? cl : 32768));
  s_dl.fail = f;
  s_dl.recover = true;   // the automatic or manual retry starts from the last whole 8 KB on the card
  snprintf(s_dl.msg, sizeof s_dl.msg, "%s (E%d)", apexsd::message(f), err);
#if !WADA_WEB
  Serial.printf("[apex-sd] classified: %s free=%lld need=%llu\n", apexsd::message(f),
                fr == apexsd::kUnknown ? -1LL : (long long)fr, (unsigned long long)need);
#endif
}

// Download the region at the head of the queue into /MAPS/<id>/<id>.pmtiles(.part).
// ---- 0.4.5: parallel download (ApexFetch.h explains why) ----
// The worker runs the network side: 2-3 keep-alive connections, each fetching one 512 KB piece
// (HTTP Range) into a PSRAM slot, never blocking. A writer task puts finished pieces on the card
// in order through the same apexSdPut path (bounce buffer, write hook, recovery) as before.
static constexpr uint32_t kAxSeg = 512u * 1024u;
static constexpr int kAxSlotMax = 4, kAxConnMax = 3;
static volatile bool s_ax_par_off = false;   // a server answered a Range with 200: single stream from now on
enum : uint8_t { AXS_FREE = 0, AXS_FETCH, AXS_READY };
struct ApexSlot { uint8_t* buf = nullptr; volatile uint8_t st = AXS_FREE; volatile int piece = -1; volatile uint32_t len = 0; };
struct ApexPar {
  ApexSlot slot[kAxSlotMax];
  int nslot = 0;
  volatile int next_write = 0;        // the piece the writer needs next
  volatile int npieces = 0;
  volatile bool quit = false, werr = false, wdone = false;
  ApexSdW* w = nullptr;
  volatile uint64_t written = 0;      // bytes the writer has put on the card (from the run's start)
};
static ApexPar s_par;

static void apexParWriter(void*) {
  ApexPar& p = s_par;
  while (!p.quit && !p.werr && p.next_write < p.npieces) {
    ApexSlot* s = nullptr;
    for (int i = 0; i < p.nslot; ++i) if (p.slot[i].st == AXS_READY && p.slot[i].piece == p.next_write) { s = &p.slot[i]; break; }
    if (!s) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
    __sync_synchronize();
    uint32_t done = 0;
    while (done < s->len && !p.werr) {   // 32 KB at a time: the bus is released between them
      const uint32_t k = LV_MIN(s->len - done, (uint32_t)(32 * 1024));
      if (p.w && !apexSdPut(*p.w, s->buf + done, k)) { p.werr = true; break; }   // no file: speed test, discard
      done += k;
      p.written += k;
      if (p.w) s_dl.rec.onProgress(p.w->off);
    }
    if (p.werr) break;
    s->piece = -1;
    __sync_synchronize();
    s->st = AXS_FREE;
    ++p.next_write;
    if (p.w && !(p.next_write & 1)) p.w->f.flush();   // the directory entry follows every MB: a resume loses little
  }
  p.wdone = true;
  vTaskDelete(nullptr);
}

struct ApexConn {
  WiFiClient c;
  int piece = -1, slot = -1;
  uint32_t got = 0;
  uint32_t last_ms = 0;
  bool in_body = false;
  char hdr[512];
  int hl = 0;
};

// Returns 0 (done, stopped or a network break: the caller resumes from what is on the card),
// 1 (card write failed), -1 (the server ignores Range: nothing was written, use one stream).
// [have, end) of a `total`-byte file. w == nullptr: discard (the speed test's network-only run).
static int apexDlParallel(const char* url, uint64_t total, uint64_t end, ApexSdW* w, uint64_t& have, int conns, int slots) {
  const bool dl = w != nullptr && end == total;   // the real download: keep s_dl.have current
  apexfetch::Url u;
  if (!apexfetch::parseUrl(url, u)) return -1;
  ApexPar& p = s_par;
  p.~ApexPar(); new (&p) ApexPar();
  p.nslot = slots;
  for (int i = 0; i < slots; ++i) {
    p.slot[i].buf = (uint8_t*)heap_caps_malloc(kAxSeg, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p.slot[i].buf) { for (int k = 0; k < i; ++k) heap_caps_free(p.slot[k].buf); return -1; }
  }
  apexfetch::Pieces pc;
  pc.init(have, end, kAxSeg);
  p.npieces = pc.count();
  p.w = w;
  static ApexConn* cs = nullptr;   // WiFiClient objects live across runs (PSRAM, made once)
  if (!cs) { void* m = heap_caps_malloc(sizeof(ApexConn) * kAxConnMax, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); if (m) cs = new (m) ApexConn[kAxConnMax]; }
  if (!cs) { for (int i = 0; i < slots; ++i) heap_caps_free(p.slot[i].buf); return -1; }
  for (int i = 0; i < conns; ++i) { cs[i].piece = -1; cs[i].in_body = false; cs[i].hl = 0; }
  TaskHandle_t wt = nullptr;
  xTaskCreatePinnedToCore(apexParWriter, "axsdw", 4096, nullptr, uxTaskPriorityGet(nullptr), &wt, 1);
  if (!wt) { for (int i = 0; i < slots; ++i) heap_caps_free(p.slot[i].buf); return -1; }
  const uint64_t start = have;
  int result = 0, net_fails = 0;
  bool no_range = false;
  while (!p.wdone) {
    have = start + p.written;
    if (dl) s_dl.have = have;
    if (s_dl.stop || p.werr || no_range) break;
    if (WiFi.status() != WL_CONNECTED) { snprintf(s_dl.msg, sizeof s_dl.msg, "Wi-Fi lost, will resume"); break; }
    if (!mapSdStorageMounted()) { snprintf(s_dl.msg, sizeof s_dl.msg, "SD card removed, will resume"); break; }
    if (net_fails > 12) { snprintf(s_dl.msg, sizeof s_dl.msg, "server stopped sending, will resume"); break; }
    bool busy = false;
    for (int ci = 0; ci < conns; ++ci) {
      ApexConn& k = cs[ci];
      if (k.piece < 0) {   // idle: a free slot and a piece left -> ask for it
        if (pc.allTaken()) continue;
        int sl = -1;
        for (int i = 0; i < slots; ++i) if (p.slot[i].st == AXS_FREE) { sl = i; break; }
        if (sl < 0) continue;
        const int pi = pc.take();
        if (pi < 0) continue;
        if (!k.c.connected()) {
          k.c.stop();
          if (!k.c.connect(u.host, u.port, 5000)) { pc.giveBack(pi); ++net_fails; continue; }
          k.c.setNoDelay(true);
        }
        char req[300];
        const int n = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: %s\r\nRange: bytes=%llu-%llu\r\nConnection: keep-alive\r\n\r\n",
                               u.path, u.host, APEX_HTTP_UA, (unsigned long long)pc.from(pi), (unsigned long long)pc.to(pi));
        if (k.c.write((const uint8_t*)req, n) != (size_t)n) { k.c.stop(); pc.giveBack(pi); ++net_fails; continue; }
        p.slot[sl].st = AXS_FETCH; p.slot[sl].piece = pi; p.slot[sl].len = pc.len(pi);
        k.piece = pi; k.slot = sl; k.got = 0; k.hl = 0; k.in_body = false; k.last_ms = millis();
        busy = true;
        continue;
      }
      ApexSlot& s = p.slot[k.slot];
      int a = k.c.available();
      if (a <= 0) {
        if (!k.c.connected() || millis() - k.last_ms > 15000) {   // dropped or silent: ask again later
          k.c.stop(); s.st = AXS_FREE; s.piece = -1; pc.giveBack(k.piece); k.piece = -1; ++net_fails;
        }
        continue;
      }
      busy = true;
      k.last_ms = millis();
      if (!k.in_body) {
        const int room = (int)sizeof k.hdr - 1 - k.hl;
        const int got = k.c.read((uint8_t*)k.hdr + k.hl, LV_MIN(a, room));
        if (got <= 0) continue;
        k.hl += got;
        k.hdr[k.hl] = 0;
        const int he = apexfetch::headEnd(k.hdr, k.hl);
        if (he < 0) { if (k.hl >= (int)sizeof k.hdr - 1) { k.c.stop(); s.st = AXS_FREE; pc.giveBack(k.piece); k.piece = -1; ++net_fails; } continue; }
        apexfetch::Head h;
        const char save = k.hdr[he]; k.hdr[he] = 0;
        const bool parsed = apexfetch::parseHead(k.hdr, h);
        k.hdr[he] = save;
        if (!parsed || !apexfetch::rangeOk(h, pc.from(k.piece), pc.to(k.piece), total)) {
          if (parsed && h.status == 200) no_range = true;   // the server sends whole files only
          if (parsed && h.status == 404) snprintf(s_dl.msg, sizeof s_dl.msg, "not on the server (yet)");
          k.c.stop(); s.st = AXS_FREE; s.piece = -1; pc.giveBack(k.piece); k.piece = -1; ++net_fails;
          continue;
        }
        k.in_body = true;
        const int extra = k.hl - he;   // body bytes that came with the header
        if (extra > 0) { memcpy(s.buf, k.hdr + he, LV_MIN((uint32_t)extra, s.len)); k.got = LV_MIN((uint32_t)extra, s.len); }
      } else {
        const int got = k.c.read(s.buf + k.got, LV_MIN((uint32_t)a, s.len - k.got));
        if (got > 0) k.got += got;
      }
      if (k.in_body && k.got >= s.len) {
        __sync_synchronize();
        s.st = AXS_READY;
        k.piece = -1;
        net_fails = 0;
      }
    }
    if (!busy) vTaskDelay(pdMS_TO_TICKS(2));
  }
  p.quit = true;
  while (!p.wdone) vTaskDelay(pdMS_TO_TICKS(5));
  for (int ci = 0; ci < conns; ++ci) { if (cs[ci].piece >= 0) cs[ci].c.stop(); cs[ci].piece = -1; }
  if (s_dl.stop || no_range) for (int ci = 0; ci < conns; ++ci) cs[ci].c.stop();
  for (int i = 0; i < slots; ++i) heap_caps_free(p.slot[i].buf);
  have = start + p.written;
  if (dl) s_dl.have = have;
  if (p.werr) result = 1;
  else if (no_range && p.written == 0) result = -1;
  return result;
}

// Wi-Fi gets the radio first while a download runs (Bluetooth would share it evenly); restored afterwards.
// 0.4.8.1 (B24): NEVER WIFI_PS_NONE (WiFi.setSleep(false)) while the Bluetooth controller runs: the Wi-Fi
// library aborts in pm_set_sleep_type (decoded from Hugo's 0.4.8 crash report; main.cpp notes the same rule).
// Power save is left as it is unless Bluetooth is off (apexboot::downloadPowerSave).
struct ApexWifiFast {
  wifi_ps_type_t was = WIFI_PS_MIN_MODEM;
  bool changed = false;
  ApexWifiFast() {
    const bool bt_on = esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED;
    const wifi_ps_type_t want = (wifi_ps_type_t)apexboot::downloadPowerSave(bt_on);
    if (esp_wifi_get_ps(&was) == ESP_OK && was != want && want == WIFI_PS_NONE) changed = esp_wifi_set_ps(want) == ESP_OK;
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
  }
  ~ApexWifiFast() {
    esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
    // Back to what it was, unless Bluetooth came on meanwhile and "was" is none (never set none with BT on).
    if (changed && !(was == WIFI_PS_NONE && esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED)) esp_wifi_set_ps(was);
  }
};

static void apexDlRun(HTTPClient& http, WiFiClient& cl) {
  if (!s_c4.nq) return;
  const apex::Region r = s_c4.q[0];
  char dir[64], part[112], fin[112], txt[96], url[160];
  snprintf(dir, sizeof dir, "/MAPS/%s", r.id);
  snprintf(part, sizeof part, "%s/%s.pmtiles.part", dir, r.id);
  snprintf(fin, sizeof fin, "%s/%s.pmtiles", dir, r.id);
  snprintf(txt, sizeof txt, "%s/region.txt", dir);
  SD.mkdir("/MAPS");
  SD.mkdir(dir);
  apexSdHookInstall(sdDriveNumber());   // 0.4.4: the write hook (re-registered after any remount)
  if (strcmp(s_dl.rec_id, r.id)) { snprintf(s_dl.rec_id, sizeof s_dl.rec_id, "%s", r.id); s_dl.rec.reset(); }
  if (s_dl.quarantine) {
    // Same spot failed after a remount: the cluster FatFs keeps linking to this file is bad.
    // Keep that file (and so that cluster) out of use, and fetch the region again.
    s_dl.quarantine = false;
    char bad[120];
    snprintf(bad, sizeof bad, "%s/bad-%lu.part", dir, (unsigned long)millis());
    const bool ok = SD.rename(part, bad);
    apexSdFileEvent(ok ? "set aside" : "rename", ok, ok ? 0 : errno, 0, 0, 0, (uint8_t)s_dl.rec.used());
    if (!ok) SD.remove(part);
  }
  uint64_t have = 0;
  {
    errno = 0;
    File t = SD.open(part, FILE_READ);
    if (t) { have = t.size(); t.close(); }
    else if (SD.exists(part)) {   // there but cannot be opened: the card needs a remount
      const int e = errno ? errno : EIO;
      apexSdFileEvent("reopen", 0, e, 0, 0, 0, (uint8_t)s_dl.rec.used());
      if (s_dl.rec.onFail(0) == apexsdlog::kShowError) { apexDlFail(0, e, r.bytes); return; }
      s_dl.action = apexsdlog::kRemountResume; s_dl.recover = true;
      return;
    }
  }
  if (have > r.bytes) { SD.remove(part); have = 0; }
  if (s_dl.recover && have) {
    // After a failed write: the true size on the card, cut back to the last whole 8 KB.
    s_dl.recover = false;
    const uint64_t keep = apexsdlog::truncateTo(have);
    if (keep != have) {
      char full[128];
      snprintf(full, sizeof full, "/sd%s", part);
      errno = 0;
      const int tr = truncate(full, (off_t)keep);
      apexSdFileEvent("truncate", tr, tr ? errno : 0, (size_t)(have - keep), 0, keep, (uint8_t)s_dl.rec.used());
      if (tr == 0) have = keep;
      else {
        if (s_dl.rec.onFail(have) == apexsdlog::kShowError) { apexDlFail(0, errno ? errno : EIO, r.bytes - have); return; }
        s_dl.action = apexsdlog::kRemountResume; s_dl.recover = true; return;
      }
    }
  }
  s_dl.recover = false;
  s_dl.total = r.bytes;
  s_dl.have = have;
  s_dl.run_start_have = have;
  s_dl.run_start_ms = millis();
  if (have < r.bytes) {
    char path[80];
    snprintf(path, sizeof path, "/packs/%s.pmtiles", r.id);
    apexServerUrl4(url, sizeof url, path);
    ApexWifiFast fast_wifi;   // 0.4.5: no Wi-Fi power save while this runs
    const apexfetch::Budget bud = s_ax_par_off ? apexfetch::Budget{0, 0}
                                               : apexfetch::budget(heap_caps_get_free_size(MALLOC_CAP_SPIRAM), kAxSeg);
    const bool par = bud.conns > 0;
    if (!par) {
    http.setReuse(false);
    http.useHTTP10(true);   // a plain stream with a Content-Length, never chunked
    if (!http.begin(cl, url)) { snprintf(s_dl.msg, sizeof s_dl.msg, "bad server address"); return; }
    http.setConnectTimeout(5000);
    http.setTimeout(10000);
    http.setUserAgent(APEX_HTTP_UA);
    char range[48];
    if (have) { snprintf(range, sizeof range, "bytes=%llu-", (unsigned long long)have); http.addHeader("Range", range); }
    const int code = http.GET();
    if (code == 200 && have) { have = 0; SD.remove(part); s_dl.have = 0; s_dl.run_start_have = 0; }   // the server ignored the range
    if (code != 200 && code != 206) {
      http.end();
      if (code <= 0 && apexFallbackAvail()) s_ax_use_fb = !s_ax_use_fb;   // no answer: the next try uses the other server
      snprintf(s_dl.msg, sizeof s_dl.msg, code == 404 ? "not on the server (yet)" : "server error %d", code);
      return;
    }
    const int64_t len = http.getSize();
    if (len >= 0 && (uint64_t)len != r.bytes - have) {
      http.end();
      snprintf(s_dl.msg, sizeof s_dl.msg, "size mismatch: catalog is out of date, check the server again");
      return;
    }
    }   // !par
    if (!apexSdBounceReady()) { http.end(); snprintf(s_dl.msg, sizeof s_dl.msg, "out of memory"); return; }
    ApexSdW w;
    w.path = part;
    w.off = have;
    errno = 0;
    w.f = SD.open(part, have ? FILE_APPEND : FILE_WRITE);
    if (!w.f) {
      const int e = errno ? errno : EIO;
      apexSdLog("SD.open", 0, e, 0, 0, part, have);
      http.end();
      const apexsdlog::Action act = s_dl.rec.onFail(have);
      if (act == apexsdlog::kShowError) apexDlFail(0, e, r.bytes - have);
      else { s_dl.action = apexsdlog::kRemountResume; s_dl.recover = true; }
      return;
    }
    const size_t cap = 32 * 1024;
    uint8_t* buf = par ? nullptr : (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!par && !buf) { w.f.close(); http.end(); snprintf(s_dl.msg, sizeof s_dl.msg, "out of memory"); return; }
    WiFiClient* st = http.getStreamPtr();
    uint32_t last_data = millis();
    uint64_t synced = have;
    bool wfail = false;
    snprintf(s_dl.msg, sizeof s_dl.msg, "downloading");
    if (par) {
      const int pr = apexDlParallel(url, r.bytes, r.bytes, &w, have, bud.conns, bud.slots);
      if (pr == 1) wfail = true;
      else if (pr < 0) {   // the server sends whole files only: one stream from now on
        s_ax_par_off = true;
        w.f.close();
        s_dl.recover = true;
        return;
      }
    } else
    while (have < r.bytes && !s_dl.stop) {
      apexCatalogService();   // 0.4.8 (B22): the picker asked for the catalog in the middle of a download
      if (WiFi.status() != WL_CONNECTED) { snprintf(s_dl.msg, sizeof s_dl.msg, "Wi-Fi lost, will resume"); break; }
      if (!mapSdStorageMounted()) { snprintf(s_dl.msg, sizeof s_dl.msg, "SD card removed, will resume"); break; }
      const int a = st ? st->available() : 0;
      if (a <= 0) {
        if (millis() - last_data > 20000) { snprintf(s_dl.msg, sizeof s_dl.msg, "server stopped sending, will resume"); break; }
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      const size_t want = (size_t)LV_MIN((uint64_t)cap, LV_MIN((uint64_t)a, r.bytes - have));
      const int got = st->read(buf, want);
      if (got <= 0) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
      if (!apexSdPut(w, buf, (size_t)got)) { wfail = true; break; }
      s_dl.rec.onProgress(w.off);
      have += (uint64_t)got;
      s_dl.have = have;
      last_data = millis();
      if (w.off - synced >= 1024u * 1024u) {   // the directory entry follows every MB: a resume loses little
        synced = w.off;
        w.f.flush();
      }
    }
    if (!wfail && !apexSdFlush(w)) wfail = true;   // the tail (the last partial chunk)
    w.f.close();
    heap_caps_free(buf);
    http.end();
    if (wfail) {
      // Resume from what the card really holds (the size FatFs last committed).
      uint64_t on_card = 0;
      { File t = SD.open(part, FILE_READ); if (t) { on_card = t.size(); t.close(); } }
      s_dl.have = on_card;
      const apexsdlog::Action act = s_dl.rec.onFail(w.off);
      apexSdFileEvent(act == apexsdlog::kShowError ? "give up" : act == apexsdlog::kRemountResume ? "->remount" : act == apexsdlog::kQuarantineRestart ? "->set aside" : "->resume",
                      0, w.err, 0, 0, on_card, (uint8_t)s_dl.rec.used());
      if (act == apexsdlog::kShowError) { apexDlFail(0, w.err, r.bytes - on_card); return; }
      s_dl.action = act;               // silent: the supervisor resumes at once
      s_dl.recover = true;
      if (act == apexsdlog::kQuarantineRestart) s_dl.quarantine = true;
      snprintf(s_dl.msg, sizeof s_dl.msg, "downloading");
      return;
    }
    if (have < r.bytes) return;   // stopped or interrupted: the .part keeps what came
  }
  // Complete: check the header, then make it the region.
  {
    File t = SD.open(part, FILE_READ);
    uint8_t h[PmTiles::kHeaderBytes];
    const bool ok = t && t.read(h, sizeof h) == sizeof h && t.size() == r.bytes;
    if (t) t.close();
    PmTiles::Header hd{};
    if (!ok || PmTiles::checkArchive(h, sizeof h, r.bytes, hd) != PmTiles::kCheckOk) {
      SD.remove(part);
      snprintf(s_dl.msg, sizeof s_dl.msg, "the file was damaged; downloading it again");
      return;
    }
  }
  SD.remove(txt);
  SD.remove(fin);
  if (!SD.rename(part, fin)) { snprintf(s_dl.msg, sizeof s_dl.msg, "could not finish on the card"); return; }
  {
    File t = SD.open(txt, FILE_WRITE);
    if (t) { char line[256]; apex::formatRegion(r, line, sizeof line); t.print(line); t.print('\n'); t.close(); }
  }
  s_dl.installed = true;
  snprintf(s_dl.msg, sizeof s_dl.msg, "%s installed", r.name);
}

// Storage > Download speed test (0.4.5): where the time goes. 1) Wi-Fi alone, one connection,
// 8 MB to RAM; 2) Wi-Fi alone, the download's 2-3 connections, 16 MB; 3) the card alone, 16 MB
// through the downloader's write path; 4) both: 16 MB downloaded to a test file on the card.
// Each line: KB/s and MB/min. The test file is deleted.
static inline uint8_t apexTestByte(uint32_t i) { return (uint8_t)(i * 31u + (i >> 9) + 0x5A); }
static void apexSpeedLine(char* out, size_t cap, const char* what, uint64_t bytes, uint32_t ms, bool ok) {
  const size_t n = strlen(out);
  if (!ok) { snprintf(out + n, cap - n, "%s: failed\n", what); return; }
  const uint32_t bps = ms ? (uint32_t)(bytes * 1000ull / ms) : 0;
  char m[20]; apexfetch::mbPerMin(bps, m, sizeof m);
  snprintf(out + n, cap - n, "%s: %lu KB/s (%s)\n", what, (unsigned long)(bps / 1024), m);
}
static void apexSpeedTestRun() {
  static char res[sizeof s_ax_test_msg];
  res[0] = 0;
  auto fin = [&](const char* why) {
    if (why) snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%s", why);
    else snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%s", res);
    Serial.printf("[apex-speed] %s\n", s_ax_test_msg);
    s_ax_test_speed = false;
    s_ax_test_done = true;
  };
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i) vTaskDelay(pdMS_TO_TICKS(1000));
  if (WiFi.status() != WL_CONNECTED) return fin("Speed test: Wi-Fi did not connect");
  if (!s_ax_cat_n) { HTTPClient h; WiFiClient c; apexFetchCatalog(h, c); }
  int pick = -1;   // a pack of at least 16 MB, the smallest such
  for (int i = 0; i < s_ax_cat_n; ++i)
    if (s_ax_cat[i].bytes >= 16ull * 1024 * 1024 && (pick < 0 || s_ax_cat[i].bytes < s_ax_cat[pick].bytes)) pick = i;
  if (pick < 0) return fin("Speed test: the map server did not answer");
  const apex::Region r = s_ax_cat[pick];
  char url[160], path[80];
  snprintf(path, sizeof path, "/packs/%s.pmtiles", r.id);
  apexServerUrl4(url, sizeof url, path);
  ApexWifiFast fast_wifi;
  const uint64_t k8 = 8ull << 20, k16 = 16ull << 20;
  uint64_t have;
  uint32_t t0;
  int rc;
  // 1) one connection
  snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "Speed test 1/4: Wi-Fi, one connection...");
  have = 0; t0 = millis(); rc = apexDlParallel(url, r.bytes, k8, nullptr, have, 1, 2);
  apexSpeedLine(res, sizeof res, "Wi-Fi, 1 conn", have, millis() - t0, rc == 0 && have == k8);
  // 2) the download's connections
  const apexfetch::Budget bud = apexfetch::budget(heap_caps_get_free_size(MALLOC_CAP_SPIRAM), kAxSeg);
  const int conns = bud.conns ? bud.conns : 1, slots = bud.conns ? bud.slots : 2;
  snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%sSpeed test 2/4: Wi-Fi, %d connections...", res, conns);
  have = 0; t0 = millis(); rc = apexDlParallel(url, r.bytes, k16, nullptr, have, conns, slots);
  char what[32]; snprintf(what, sizeof what, "Wi-Fi, %d conn", conns);
  apexSpeedLine(res, sizeof res, what, have, millis() - t0, rc == 0 && have == k16);
  // 3) the card alone
  if (!mapSdStorageMounted() || !apexSdBounceReady()) return fin(strcat(res, "Card: no SD card"));
  static const char* kTmp = "/MAPS/apex-speed.bin";
  snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%sSpeed test 3/4: card...", res);
  apexSdHookInstall(sdDriveNumber());
  {
    ApexSdW w; w.path = kTmp; w.f = SD.open(kTmp, FILE_WRITE);
    bool ok = (bool)w.f;
    uint8_t* pat = (uint8_t*)heap_caps_malloc(32768, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ok = ok && pat;
    if (pat) for (int i = 0; i < 32768; ++i) pat[i] = apexTestByte(i);
    t0 = millis();
    for (uint64_t o = 0; ok && o < k16; o += 32768) ok = apexSdPut(w, pat, 32768);
    if (ok) ok = apexSdFlush(w);
    if (w.f) w.f.close();
    const uint32_t ms = millis() - t0;
    if (pat) heap_caps_free(pat);
    char cw[40]; snprintf(cw, sizeof cw, "Card (%lu MHz, %u KB)", (unsigned long)(g_sd_operating_hz / 1000000), (unsigned)(kAxChunk / 1024));
    apexSpeedLine(res, sizeof res, cw, k16, ms, ok);
    SD.remove(kTmp);
  }
  // 4) both
  snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%sSpeed test 4/4: download to the card...", res);
  {
    ApexSdW w; w.path = kTmp; w.f = SD.open(kTmp, FILE_WRITE);
    have = 0; t0 = millis();
    rc = w.f ? apexDlParallel(url, r.bytes, k16, &w, have, conns, slots) : 1;
    bool ok = rc == 0 && have == k16 && apexSdFlush(w);
    if (w.f) w.f.close();
    apexSpeedLine(res, sizeof res, "Both", have, millis() - t0, ok);
    SD.remove(kTmp);
    if (ok) {
      const uint32_t bps = (uint32_t)(have * 1000ull / LV_MAX(1u, millis() - t0));
      const size_t n = strlen(res);
      if (bps) snprintf(res + n, sizeof res - n, "Florida (166 MB): about %lu min", (unsigned long)((174000000ull / bps + 59) / 60));
    }
  }
  fin(nullptr);
}

// Storage > Test card write: 1 MB through the downloader's own path (same bounce buffer,
// chunking, bus use and busy flag), read back, compared, deleted. Runs on the worker.
static void apexCardTestRun() {
  static const char* kPath = "/MAPS/apex-card-test.bin";
  // 1 MB quick test, or the stress test: up to 2 GB through the same path (0.4.4).
  const bool stress = s_ax_test_stress;
  s_ax_test_stop = false;
  uint64_t want_bytes = stress ? 2048ull * 1024 * 1024 : 1024u * 1024u;
  s_ax_test_msg[0] = 0;
  if (!mapSdStorageMounted()) { snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "No SD card"); s_ax_test_done = true; return; }
  if (!apexSdBounceReady()) { snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "Test failed: out of memory"); s_ax_test_done = true; return; }
  SD.mkdir("/MAPS");
  apexSdHookInstall(sdDriveNumber());
  if (stress) {
    const uint64_t fr = apexSdFreeNow(nullptr);
    if (fr != apexsd::kUnknown && fr < want_bytes + 64ull * 1024 * 1024)
      want_bytes = fr > 128ull * 1024 * 1024 ? (fr - 64ull * 1024 * 1024) & ~(uint64_t)(kAxChunk - 1) : 0;
    if (!want_bytes) { snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "Stress test: not enough free space"); s_ax_test_done = true; return; }
  }
  const uint64_t kBytes = want_bytes;
  uint8_t pat[512];
  ApexSdW w;
  w.path = kPath;
  errno = 0;
  w.f = SD.open(kPath, FILE_WRITE);
  bool ok = (bool)w.f;
  if (!ok) { w.err = errno ? errno : EIO; apexSdLog("SD.open", 0, w.err, 0, 0, kPath, 0); }
  const uint32_t t0 = millis();
  uint32_t shown = 0;
  for (uint64_t o = 0; ok && o < kBytes && !s_ax_test_stop; o += sizeof pat) {
    for (uint32_t i = 0; i < sizeof pat; ++i) pat[i] = apexTestByte((uint32_t)o + i);
    ok = apexSdPut(w, pat, sizeof pat);
    if (stress && millis() - shown > 1000) {
      shown = millis();
      snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "Stress test: writing %lu of %lu MB (%lu KB/s)", (unsigned long)(o >> 20),
               (unsigned long)(kBytes >> 20), (unsigned long)apexsd::kbPerSec(o, millis() - t0));
    }
  }
  if (ok) ok = apexSdFlush(w);
  if (w.f) w.f.close();
  const uint32_t tw = millis() - t0;
  char res[96] = "";
  if (!ok) {
    uint32_t cl = 0;
    const apexsd::Fail f = apexsd::classify(w.err, apexSdFreeNow(&cl), kBytes, mapSdStorageMounted(), cl ? cl : 32768);
    snprintf(res, sizeof res, "Write failed at %lu MB: %s (E%d) - see SD error log", (unsigned long)(w.off >> 20), apexsd::message(f), w.err);
  } else {
    const uint32_t t1 = millis();
    const uint64_t wrote = w.off;   // less than kBytes if the stress test was stopped
    File t = SD.open(kPath, FILE_READ);
    uint64_t o = 0;
    uint32_t shown = 0;
    bool same = (bool)t && (uint64_t)t.size() == wrote;
    while (same && o < wrote) {
      const int n = t.read(s_ax_bounce, kAxChunk);
      if (n <= 0) { same = false; apexSdLog("File.read", n, errno, kAxChunk, 0, kPath, o); break; }
      for (int i = 0; i < n; ++i) if (s_ax_bounce[i] != apexTestByte((uint32_t)o + (uint32_t)i)) { same = false; break; }
      if (!same) apexSdLog("compare", 0, EIO, (size_t)n, 0, kPath, o);
      o += (uint32_t)n;
      if (stress && millis() - shown > 1000) {
        shown = millis();
        snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "Stress test: checking %lu of %lu MB", (unsigned long)(o >> 20), (unsigned long)(wrote >> 20));
      }
      vTaskDelay(1);
    }
    if (t) t.close();
    const uint32_t tr = millis() - t1;
    if (same) snprintf(res, sizeof res, "%s%lu MB OK - write %lu KB/s, read %lu KB/s", s_ax_test_stop ? "Stopped: " : "Card OK: ",
                       (unsigned long)(wrote >> 20), (unsigned long)apexsd::kbPerSec(wrote, tw), (unsigned long)apexsd::kbPerSec(wrote, tr));
    else snprintf(res, sizeof res, "Read-back failed at %lu KB: the card returned other data", (unsigned long)(o / 1024));
  }
  if (SD.exists(kPath) && !SD.remove(kPath)) apexSdLog("SD.remove", 0, errno, 0, 0, kPath, 0);
#if !WADA_WEB
  Serial.printf("[apex-sd] card test: %s\n", res);
#endif
  snprintf(s_ax_test_msg, sizeof s_ax_test_msg, "%s", res);
  s_ax_test_done = true;
}

static void apexDeleteRegion(const char* id) {
  char p[112];
  snprintf(p, sizeof p, "/MAPS/%s/region.txt", id); SD.remove(p);
  snprintf(p, sizeof p, "/MAPS/%s/%s.pmtiles", id, id); SD.remove(p);
  snprintf(p, sizeof p, "/MAPS/%s/%s.pmtiles.part", id, id); SD.remove(p);
  snprintf(p, sizeof p, "/MAPS/%s", id); SD.rmdir(p);
}

static void apexChDirWorker(HTTPClient& http, WiFiClient& cl);   // 0.4.7 (ApexChannels.inc)
static void apexWorker4Fn(void*) {
  WiFiClient cl;
  HTTPClient http;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    if (s_dl.req_del) { s_dl.req_del = false; apexDeleteRegion(s_dl.del_id); s_dl.req_stat = true; }
    if (s_dl.req_stat) { s_dl.req_stat = false; apexSdStat4Worker(); }
    if (s_dl.req_test) { s_dl.req_test = false; s_ax_sd_busy = true; if (s_ax_test_speed) apexSpeedTestRun(); else apexCardTestRun(); s_ax_sd_busy = false; }
    apexCatalogService();   // 0.4.8: also answered between download chunks
    apexChDirWorker(http, cl);   // 0.4.7: channel lists for the installed states
    if (s_dl.req_dl) {
      s_dl.req_dl = false;
      s_dl.installed = false;
      s_dl.fail = apexsd::kNone;
      s_dl.action = apexsdlog::kResume;
      apexSdLogBus();
      s_ax_sd_busy = true;
      apexDlRun(http, cl);
      s_ax_sd_busy = false;
      if (s_dl.installed) apexSdStat4Worker();
      s_dl.finished = true;
    }
  }
}
static bool apexWorker4Kick() {
  if (!s_ax_worker4) {
    xTaskCreatePinnedToCore(apexWorker4Fn, "apexmaps", 8192, nullptr, 1, &s_ax_worker4, 0);
    if (!s_ax_worker4) return false;
  }
  xTaskNotifyGive(s_ax_worker4);
  return true;
}
#endif

static void apexSd4Request() {
#if APEX_HW && CAP_MAP_PMTILES
  if (s_sd4.busy) return;
  s_sd4.busy = true;
  s_dl.req_stat = true;
  apexWorker4Kick();
#endif
}

static bool apexBattery4Ok() {
#if APEX_HW && CAP_BATTERY
  const uint16_t mv = g_lv.task ? g_lv.task->getBattMilliVolts() : 0;
  if (!mv) return true;
  return batteryIsCharging(mv) || batteryPercentFromMv(mv) >= 20;
#else
  return true;
#endif
}

// After a region was installed or deleted: the map reads the new set of files.
static void apexMapsChanged() {
#if CAP_MAP_PMTILES
  resetPmTilesArchiveCache();
#endif
  if (s_map_canvas) { freeMapTiles(); renderMapTiles(); }
}

// Point the map at the card (Map options > "Tiles: microSD"), so it reads the regions and
// any tile fetched while browsing lands on the card, never in the internal flash cache.
static void apexMapUseSd4() {
#if CAP_MICROSD && defined(MULTI_TRANSPORT_COMPANION)
  if (s_tiles_from_sd || !mapSdStorageReady()) return;
  const bool owned_elsewhere = tileBackendSwapRequested();
  if (owned_elsewhere || !tileBackendSwapTryBegin()) { if (!owned_elsewhere) tileBackendSwapFinish(); return; }
  touchPrefsSetTilesFromSd(true);
  s_tiles_from_sd = true;
  s_tile_fs = mapSdStorage();
  s_tile_root[0] = '\0';
  s_tiles_fs_ready = true;
  if (!s_tile_fs_default) { s_tile_fs_default = mapSdStorage(); s_tile_root_default[0] = '\0'; }
  freeMapTiles();
  renderMapTiles();
  tileBackendSwapFinish();
#endif
}

// 0.4.4: unmount + mount the card again (UI task; only when no other SD user holds a file).
// False: busy right now, try again on the next tick.
static bool apexSdRemount() {
#if APEX_HW && defined(HAS_TDECK_GT911)
  if (sdRuntimeLifecycleBusy()) return false;
  fmSdUnmount();
  const bool ok = fmSdTryMount();
  mapNoteStorageChanged();
  apexSdFileEvent(ok ? "remount ok" : "remount", ok, ok ? 0 : ENODEV, 0, 0, 0, (uint8_t)s_dl.rec.used());
  if (ok) apexSdHookInstall(sdDriveNumber());
#endif
  return true;
}

// 0.4.8: the card mounted when it can be. The boot check, the wizard's maps step and USB drive
// mode used to read the "mounted" flag only, and on a fresh setup nothing had mounted the card
// yet: "No SD card" with a card in the slot. This runs the mount ladder (refused while the
// computer has the card: fmSdTryMount checks apexUsbOwnsCard). UI task only.
#if defined(WADA_WEB)
static bool mapSdStorageMounted();   // the simulator stub (ApexUsb.inc)
#endif
static bool apexSdEnsureMounted() {
  if (mapSdStorageMounted()) return true;
#if APEX_HW && defined(HAS_TDECK_GT911)
  apexHangPhase("sd mount");
  const bool ok = mapSdStorageReady() && mapSdStorageMounted();
  apexHangPhase(nullptr);
  if (ok) { mapNoteStorageChanged(); apexSdHookInstall(sdDriveNumber()); }
  return ok;
#else
  return false;
#endif
}

// Supervisor (UI thread, ~1 s): joins home Wi-Fi when needed, runs the queue, pauses on a
// low battery, keeps the screen on if asked, turns Wi-Fi back off if it turned it on.
static void apexDlTick() {
#if APEX_HW && CAP_MAP_PMTILES
  // 0.4.8.1: no download at all in safe mode, with the card skipped, or while Wi-Fi downloads are hidden.
  // (A queued download used to resume on every boot: B25.)
  if (apexBootSafeMode() || s_ax_skip_sd || !APEX_WIFI_MAP_DL) return;
  const uint32_t now = millis();
  ApexCfg& c = s_cfg_apex;
  auto release_wifi = [&]() { if (s_dl.we_turned_wifi_on) { wifiRadioSwitch(false); s_dl.we_turned_wifi_on = false; } };
  if (s_dl.installed && s_dl.finished) {}   // handled below
  switch (s_dl.state) {
    case AXD_IDLE: {
      if (!s_c4.nq || s_c4.dl_paused || !c.map_srv[0] || !mapSdStorageMounted()) { release_wifi(); break; }
      if ((int32_t)(now - s_dl.next_try_ms) < 0) break;
      if (!apexBattery4Ok()) { snprintf(s_dl.msg, sizeof s_dl.msg, "paused: battery below 20%%, charge to resume"); s_dl.next_try_ms = now + 60000; break; }
      if (WiFi.status() == WL_CONNECTED) {
        s_dl.stop = false; s_dl.finished = false; s_dl.req_dl = true;
        s_dl.state = AXD_RUN;
        apexWorker4Kick();
        break;
      }
      if (!c.map_ssid[0]) { snprintf(s_dl.msg, sizeof s_dl.msg, "waiting for Wi-Fi"); s_dl.next_try_ms = now + 10000; break; }
      const int idx = touchPrefsFindWifiNet(c.map_ssid);
      if (idx < 0) { snprintf(s_dl.msg, sizeof s_dl.msg, "waiting for Wi-Fi"); s_dl.next_try_ms = now + 10000; break; }
      if (!wifiConfigGetRadioEnabled()) {
        if (!wifiPrepareEnable()) { s_dl.next_try_ms = now + 60000; break; }
        wifiRadioSwitch(true);
        s_dl.we_turned_wifi_on = true;
      }
      touchPrefsConnectWifiNet(idx);
      snprintf(s_dl.msg, sizeof s_dl.msg, "joining %s", c.map_ssid);
      s_dl.wait_until_ms = now + 90000;
      s_dl.state = AXD_WAIT_WIFI;
      break;
    }
    case AXD_WAIT_WIFI:
      if (WiFi.status() == WL_CONNECTED) { s_dl.state = AXD_IDLE; s_dl.next_try_ms = now; break; }
      if ((int32_t)(now - s_dl.wait_until_ms) >= 0) {
        snprintf(s_dl.msg, sizeof s_dl.msg, "Wi-Fi not in range, retrying in 10 min");
        release_wifi();
        s_dl.state = AXD_IDLE;
        s_dl.next_try_ms = now + 600000;
      }
      break;
    case AXD_RUN:
      if (s_c4.dl_paused || !apexBattery4Ok()) s_dl.stop = true;
      if (s_c4.keep_awake && g_lv.task) g_lv.task->noteUserInput();
      if (s_dl.finished) {
        s_dl.finished = false;
        s_dl.state = AXD_IDLE;
        if (s_dl.installed) {
          s_dl.installed = false;
          s_dl.fails = 0; s_dl.err_stop = false;
          if (s_c4.nq) apexLastRegionSet(s_c4.q[0].id);   // 0.4.5: the map opens here without GPS
          if (s_c4.nq) { memmove(&s_c4.q[0], &s_c4.q[1], sizeof(apex::Region) * (s_c4.nq - 1)); --s_c4.nq; }
          apexCfg4Save();
          apexMapUseSd4();
          apexMapsChanged();
          if (g_lv.task) g_lv.task->showAlert(s_dl.msg, 2000);
          apexNoteMapDone(s_dl.msg);   // the lock screen's list
          s_dl.next_try_ms = now + 1000;
          if (!s_c4.nq) { release_wifi(); snprintf(s_dl.msg, sizeof s_dl.msg, "all downloads done"); }
        } else if (!s_dl.fail && s_dl.recover) {
          // 0.4.4 silent recovery: no message, resume at once (after a remount if asked).
          if (s_dl.action == apexsdlog::kRemountResume && !apexSdRemount()) s_dl.next_try_ms = now + 1500;   // card busy: next tick
          else { s_dl.action = apexsdlog::kResume; s_dl.next_try_ms = now + 300; }
        } else if (s_dl.fail) {
          // A card write failed: 3 automatic retries (5 s, 15 s, 45 s), each resuming from the
          // last byte on the card; then stop and let the user tap Retry. A full card is not retried.
          ++s_dl.fails;
          mapSdWriteFailed();   // let wadamesh's health tick probe (and remount a wedged card) now
          if (apexsd::autoRetry((apexsd::Fail)s_dl.fail, s_dl.fails)) {
            s_dl.next_try_ms = now + apexsd::retryDelayMs(s_dl.fails);
          } else {
            s_dl.err_stop = true;
            s_c4.dl_paused = true;
            apexCfg4Save();
            if (g_lv.task) g_lv.task->showAlert(s_dl.msg, 3000);
          }
          s_ax4_dl_rebuild = true;
        } else {
          s_dl.next_try_ms = now + (s_dl.stop ? 2000 : 30000);   // interrupted: try again shortly
        }
      }
      break;
  }
#endif
}

static int apexInstalledIndex(const char* id);
static void apexQueueRegion(const apex::Region& r) {
  for (int i = 0; i < s_c4.nq; ++i) if (!strcmp(s_c4.q[i].id, r.id)) return;
  if (s_c4.nq >= kAxQMax) { if (g_lv.task) g_lv.task->showAlert("The download list is full (8)", 1800); return; }
  s_c4.q[s_c4.nq++] = r;
  // 0.4.5: the overview (world + USA, a few MB) comes with any region, so the map can always zoom out.
  if (strcmp(r.id, "overview") && s_c4.nq < kAxQMax && apexInstalledIndex("overview") < 0) {
    bool q = false;
    for (int i = 0; i < s_c4.nq; ++i) if (!strcmp(s_c4.q[i].id, "overview")) q = true;
    for (int i = 0; !q && i < s_ax_cat_n; ++i) if (!strcmp(s_ax_cat[i].id, "overview")) { s_c4.q[s_c4.nq++] = s_ax_cat[i]; q = true; }
  }
  s_c4.dl_paused = false;
  apexCfg4Save();
  s_dl.next_try_ms = millis();
  s_dl.msg[0] = 0;
}

// ======================================================================
// Map: several regions at once (PMTiles), area zoom cap, placeholders
// ======================================================================
#if CAP_MAP_PMTILES
struct ApexPmSlot { uint32_t key = 0; uint32_t used = 0; PmTiles::DirCache cache; };
static constexpr int kAxPmSlots = 6;
static ApexPmSlot* s_ax_pm_slots = nullptr;   // PSRAM-free: the entries they hold are PSRAM
static uint32_t s_ax_pm_clock = 0;

static uint32_t apexHash(const char* s) { uint32_t h = 2166136261u; while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; } return h ? h : 1; }

static PmTiles::DirCache& apexPmCache(const char* path) {
  if (!s_ax_pm_slots) s_ax_pm_slots = new ApexPmSlot[kAxPmSlots];
  const uint32_t key = apexHash(path);
  ApexPmSlot* lru = &s_ax_pm_slots[0];
  for (int i = 0; i < kAxPmSlots; ++i) {
    ApexPmSlot& s = s_ax_pm_slots[i];
    if (s.key == key) { s.used = ++s_ax_pm_clock; return s.cache; }
    if (s.used < lru->used) lru = &s;
  }
  lru->cache.clear();
  lru->key = key;
  lru->used = ++s_ax_pm_clock;
  return lru->cache;
}

static bool apexHeaderHasBounds(const PmTiles::Header& h) { return h.min_lon_e7 || h.max_lon_e7 || h.min_lat_e7 || h.max_lat_e7; }

// Does the archive's box touch tile z/x/y?
static bool apexTileInBounds(const PmTiles::Header& h, uint8_t z, int32_t x, int32_t y) {
  if (!apexHeaderHasBounds(h)) return true;
  const double n = (double)(1u << z);
  const double lon_w = x / n * 360.0 - 180.0, lon_e = (x + 1) / n * 360.0 - 180.0;
  const double lat_n = atan(sinh(M_PI * (1 - 2 * y / n))) * 180.0 / M_PI;
  const double lat_s = atan(sinh(M_PI * (1 - 2 * (y + 1) / n))) * 180.0 / M_PI;
  return lon_e >= h.min_lon_e7 / 1e7 && lon_w <= h.max_lon_e7 / 1e7 && lat_n >= h.min_lat_e7 / 1e7 && lat_s <= h.max_lat_e7 / 1e7;
}

// 0.4.6: the world + USA overview archive (/MAPS/overview/...), drawn gray.
static bool apexPmIsOverview(int i) {
  return i >= 0 && i < s_pmtiles_count && strstr(s_pmtiles[i].path, "/overview/") != nullptr;
}
// Is tile z/x/y entirely inside the archive's bounds?
static bool apexTileInside(const PmTiles::Header& h, uint8_t z, int32_t x, int32_t y) {
  if (!apexHeaderHasBounds(h)) return false;
  const double n = (double)(1u << z);
  const double lon_w = x / n * 360.0 - 180.0, lon_e = (x + 1) / n * 360.0 - 180.0;
  const double lat_n = atan(sinh(M_PI * (1 - 2 * y / n))) * 180.0 / M_PI;
  const double lat_s = atan(sinh(M_PI * (1 - 2 * (y + 1) / n))) * 180.0 / M_PI;
  return lon_w >= h.min_lon_e7 / 1e7 && lon_e <= h.max_lon_e7 / 1e7 && lat_s >= h.min_lat_e7 / 1e7 && lat_n <= h.max_lat_e7 / 1e7;
}
// Archives that may hold z/x/y, the most detailed first (deepest zoom, then smallest box).
static int apexPmCandidates(uint8_t z, int32_t x, int32_t y, int* out, int cap) {
  if (!s_pmtiles_scanned) pmTilesScan();
  int k = 0;
  for (int i = 0; i < s_pmtiles_count && k < cap; ++i) {
    const PmTiles::Header& h = s_pmtiles[i].header;
    if (z < h.min_zoom || z > h.max_zoom || !apexTileInBounds(h, z, x, y)) continue;
    out[k++] = i;
  }
  auto area = [](const PmTiles::Header& h) { return (double)(h.max_lon_e7 - h.min_lon_e7) * (double)(h.max_lat_e7 - h.min_lat_e7); };
  for (int i = 1; i < k; ++i)
    for (int j = i; j > 0; --j) {
      const PmTiles::Header& a = s_pmtiles[out[j - 1]].header;
      const PmTiles::Header& b = s_pmtiles[out[j]].header;
      if (b.max_zoom > a.max_zoom || (b.max_zoom == a.max_zoom && area(b) < area(a))) { const int t = out[j]; out[j] = out[j - 1]; out[j - 1] = t; }
      else break;
    }
  // 0.4.6: at the overview's levels the gray overview comes first, unless the tile lies
  // entirely inside a region (a state's z5 tile is mostly blank outside the state).
  if (z <= apexux::kOverviewMax && k > 1) {
    int ov = -1;
    bool inside = false;
    for (int c = 0; c < k; ++c) {
      if (apexPmIsOverview(out[c])) { ov = c; continue; }
      if (apexTileInside(s_pmtiles[out[c]].header, z, x, y)) inside = true;
    }
    if (ov > 0 && apexux::overviewFirst(z, inside)) {
      const int t = out[ov];
      for (int c = ov; c > 0; --c) out[c] = out[c - 1];
      out[0] = t;
    }
  }
  return k;
}

// 0.4.8.3: callable from the map tile worker: the gray flag comes back in *gray (no global),
// and the pack list + directory caches are held under the pack lock.
static bool apexPmFindEx(uint8_t z, int32_t x, int32_t y, bool want_data, uint8_t** out, size_t* out_len, bool* gray) {
  ApexPmLock pm_lock;
  if (gray) *gray = false;
  if (x < 0 || y < 0) return false;
  int cand[kPmTilesMax];
  const int k = apexPmCandidates(z, x, y, cand, kPmTilesMax);
  for (int c = 0; c < k; ++c) {
    const PmTilesArchive& a = s_pmtiles[cand[c]];
    PmTilesCard::Archive* file = pmTilesOpenPath(a.path);
    if (!file) continue;
    uint64_t off = 0; uint32_t len = 0;
    const PmTiles::Lookup r = PmTiles::locateTile(a.header, pmTilesFileRead, file, apexPmCache(a.path), z,
                                                  (uint32_t)x, (uint32_t)y, off, len);
    if (r != PmTiles::kFound) { PmTilesCard::close(file); continue; }
    if (!want_data) { PmTilesCard::close(file); return true; }
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (len < sizeof sig || len > 256u * 1024u) { PmTilesCard::close(file); continue; }
    uint8_t* data = (uint8_t*)lvglPsramAlloc(len);
    if (!data) { PmTilesCard::close(file); return false; }
    const bool ok = PmTilesCard::read(file, off, data, len);
    PmTilesCard::close(file);
    if (!ok || memcmp(data, sig, sizeof sig)) { lvglPsramFree(data); continue; }
    *out = data; *out_len = len;
    if (gray) *gray = apexPmIsOverview(cand[c]);   // 0.4.6: the overview is drawn gray
    return true;
  }
  return false;
}
static bool apexPmFind(uint8_t z, int32_t x, int32_t y, bool want_data, uint8_t** out, size_t* out_len) {
  bool gray = false;
  const bool r = apexPmFindEx(z, x, y, want_data, out, out_len, &gray);
  if (want_data) s_ax_pm_gray = gray;
  return r;
}
static bool apexPmLoad(uint8_t z, int32_t x, int32_t y, uint8_t** out, size_t* out_len) { return apexPmFind(z, x, y, true, out, out_len); }
static bool apexPmHas(uint8_t z, int32_t x, int32_t y) { return apexPmFind(z, x, y, false, nullptr, nullptr); }

// The deepest zoom of any region whose box holds the point; 0 when none does.
static uint8_t apexPmMaxZoomAt(double lat, double lon) {
  if (!s_tiles_from_sd || s_tile_fs != mapSdStorage() || s_map_style != 0 || !mapSdStorageMounted()) return 0;
  if (!s_pmtiles_scanned) pmTilesScan();
  return apexux::deepestAt(s_pmtiles_count, (int32_t)(lat * 1e7), (int32_t)(lon * 1e7), [](int i, apexux::PackBox& b) {
    const PmTiles::Header& h = s_pmtiles[i].header;
    b = { h.min_lat_e7, h.max_lat_e7, h.min_lon_e7, h.max_lon_e7, h.max_zoom, apexHeaderHasBounds(h) };
  });
}
#else
static bool apexPmLoad(uint8_t, int32_t, int32_t, uint8_t**, size_t*) { return false; }
static bool apexPmHas(uint8_t, int32_t, int32_t) { return false; }
static uint8_t apexPmMaxZoomAt(double, double) { return 0; }
#endif

#if defined(WADA_WEB)
static uint8_t s_ax_sim_maxz = 0;   // simulator: the "installed" depth around Miami
#endif

// The deepest installed level at the map's centre, 0 = nothing installed there.
static uint8_t apexAreaMaxZoom() {
#if defined(WADA_WEB)
  if (s_ax_sim_maxz) return s_ax_sim_maxz;
#endif
  return apexPmMaxZoomAt(s_map_center_lat, s_map_center_lon);
}

// Zoom levels the controls may use: everything up to the deepest installed level here.
// With nothing installed here: every level (the map shows "Not downloaded" tiles).
static uint32_t apexZoomLevels() {
  if (s_c4.fetch_browse) return 0;   // browsing online: wadamesh's own rules
  return apexux::zoomLevels(apexAreaMaxZoom());   // 0.4.8.3: to the deepest pack here, 7 outside (never enlarged)
}

// A missing tile: a light gray square with a faint grid (0.4.6: matches the gray overview).
static void apexPlaceholderTile(uint8_t* rgb565, size_t cap) {
  if (!rgb565 || cap < 256u * 256u * sizeof(lv_color_t)) return;
  lv_color_t* px = (lv_color_t*)rgb565;
  const lv_color_t bg = lv_color_hex(0xDADDE1), grid = lv_color_hex(0xCDD1D6), edge = lv_color_hex(0xC4C9CF);   // 0.4.6: light, like the gray overview
  for (int y = 0; y < 256; ++y)
    for (int x = 0; x < 256; ++x)
      px[y * 256 + x] = (x == 0 || y == 0) ? edge : ((x % 32 == 0 || y % 32 == 0) ? grid : bg);
}

// The small hint on the map and the "Download maps" button.
static lv_obj_t* s_ax_map_hint = nullptr;
static lv_obj_t* s_ax_map_btn = nullptr;
static int s_ax_map_ph = 0;   // "not downloaded" tiles on screen at the last render
static bool apexAnyMapsInstalled() {
#if defined(WADA_WEB)
  if (s_ax_sim_maxz) return true;
#endif
#if CAP_MAP_PMTILES
  if (s_tiles_from_sd && mapSdStorageMounted()) {
    if (!s_pmtiles_scanned) pmTilesScan();
    for (int i = 0; i < s_pmtiles_count; ++i) if (strcmp(s_pmtiles[i].name, "overview")) return true;   // 0.4.5: not the overview alone
  }
#endif
  for (int i = 0; i < s_ax_inst_n; ++i) if (strcmp(s_ax_inst[i].id, "overview")) return true;
  return false;
}
static void apexDownloadMapsCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  openSettingsCategory(CAT_APEX_MAPS);
}
static void apexMapAfterRender(int n_placeholder, int n_overzoom) {
  s_ax_map_ph = n_placeholder;
  if (!s_map_canvas) return;
  if (s_ax_map_hint && (!lv_obj_is_valid(s_ax_map_hint) || lv_obj_get_parent(s_ax_map_hint) != s_map_canvas)) s_ax_map_hint = nullptr;
  // The button lives in the Map tab page, like the zoom buttons: the canvas sits BEHIND the
  // tabview and the tab's transparent pan catcher takes every touch meant for it (0.4.1 field
  // bug: "Download maps does nothing"). In the tab it gets taps and the trackball focus.
  lv_obj_t* btn_parent = (s_map_info_lbl && lv_obj_is_valid(s_map_info_lbl)) ? lv_obj_get_parent(s_map_info_lbl) : s_map_canvas;
  if (s_ax_map_btn && (!lv_obj_is_valid(s_ax_map_btn) || lv_obj_get_parent(s_ax_map_btn) != btn_parent)) {
    if (lv_obj_is_valid(s_ax_map_btn)) lv_obj_del(s_ax_map_btn);
    s_ax_map_btn = nullptr;
  }
  if (!s_ax_map_hint) {
    s_ax_map_hint = lv_label_create(s_map_canvas);
    lv_obj_set_style_text_font(s_ax_map_hint, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ax_map_hint, lv_color_hex(0xE6EDF3), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ax_map_hint, lv_color_hex(0x0B1118), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_ax_map_hint, 200, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(s_ax_map_hint, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(s_ax_map_hint, 2, LV_PART_MAIN);
    lv_obj_set_style_radius(s_ax_map_hint, 6, LV_PART_MAIN);
    lv_obj_clear_flag(s_ax_map_hint, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(s_ax_map_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_ax_map_hint, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
  }
  const bool installed = apexAnyMapsInstalled();
  const uint8_t hi = apexAreaMaxZoom();
  const char* t = nullptr;
  char b[64];
  if (s_dl.state == AXD_RUN && s_dl.total) {
    snprintf(b, sizeof b, "Downloading %s: %u%%", s_c4.nq ? s_c4.q[0].name : "map", (unsigned)(s_dl.have * 100 / s_dl.total));
    t = b;
  } else if (n_placeholder > 0 && installed) {
    t = "Not downloaded here";
  }
  (void)hi;   // 0.4.8.3: no "Detail limit: enlarged" badge (the map never enlarges)
#if defined(WADA_WEB)
  // Robot: no screen may render past the zoom the installed packs hold here, nor enlarged tiles.
  if (getenv("APEX_ROBOT") && !s_c4.fetch_browse) {
    const uint8_t cap = apexux::zoomCap(apexAreaMaxZoom());
    if (s_map_zoom > cap) printf("[robot] FAIL zoom %u rendered above the available %u\n", (unsigned)s_map_zoom, (unsigned)cap);
    if (n_overzoom > 0) printf("[robot] FAIL %d enlarged tiles at zoom %u\n", n_overzoom, (unsigned)s_map_zoom);
  }
#endif
  apexZoomBtnsSync();
  if (t && !(n_placeholder > 0 && !installed)) {
    lv_label_set_text(s_ax_map_hint, t);
    lv_obj_set_width(s_ax_map_hint, LV_SIZE_CONTENT);
    lv_obj_update_layout(s_ax_map_hint);
    // 0.4.5: right of the Go to / Mark me here pills, left of the right-hand buttons
    const lv_coord_t maxw = k_map_canvas_w - 40 - 112;
    if (lv_obj_get_width(s_ax_map_hint) > maxw) lv_obj_set_width(s_ax_map_hint, maxw);
    lv_obj_align(s_ax_map_hint, LV_ALIGN_TOP_RIGHT, -40, STATUSBAR_H + 4);
    lv_obj_clear_flag(s_ax_map_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ax_map_hint);
  } else {
    lv_obj_add_flag(s_ax_map_hint, LV_OBJ_FLAG_HIDDEN);
  }
  // Nothing installed at all: one clear way forward.
  // 0.4.8.1: with Wi-Fi downloads hidden the button opens the Offline maps page, which says how to copy them.
  if (!installed && !s_c4.fetch_browse) {
    if (!s_ax_map_btn) {
      s_ax_map_btn = lv_btn_create(btn_parent);
      styleButton(s_ax_map_btn);
      lv_obj_set_style_bg_color(s_ax_map_btn, lv_color_hex(0x0E7490), LV_PART_MAIN);
      lv_obj_add_event_cb(s_ax_map_btn, apexDownloadMapsCb, LV_EVENT_CLICKED, nullptr);
      lv_obj_t* l = lv_label_create(s_ax_map_btn);
      lv_label_set_text(l, APEX_WIFI_MAP_DL ? LV_SYMBOL_DOWNLOAD "  Download maps" : LV_SYMBOL_SD_CARD "  How to add maps");
      lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
      lv_obj_set_style_text_color(l, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
      lv_obj_center(l);
      lv_obj_set_size(s_ax_map_btn, 190, 40);
    }
    lv_obj_align(s_ax_map_btn, LV_ALIGN_CENTER, 0, -6);
    if (lv_obj_has_flag(s_ax_map_btn, LV_OBJ_FLAG_HIDDEN)) navMarkDirty();   // the trackball can reach it
    lv_obj_clear_flag(s_ax_map_btn, LV_OBJ_FLAG_HIDDEN);
    // First in the keypad/trackball order (right after the pan catcher), so the first Enter on
    // the Map tab lands on it; nothing else is drawn in the middle of the tab.
    if (btn_parent != s_map_canvas) { if (lv_obj_get_index(s_ax_map_btn) != 1) lv_obj_move_to_index(s_ax_map_btn, 1); }
    else lv_obj_move_foreground(s_ax_map_btn);
    if (s_map_status_lbl) lv_obj_add_flag(s_map_status_lbl, LV_OBJ_FLAG_HIDDEN);
  } else if (s_ax_map_btn) {
    lv_obj_add_flag(s_ax_map_btn, LV_OBJ_FLAG_HIDDEN);
  }
  apexMapControls(btn_parent);   // 0.4.5: GPS chip, Mark me here, Go to
}

// The map's bottom line: say what the gaps are, never "Wi-Fi off".
static bool apexMapInfoTail(char* tail, size_t cap) {
  if (s_dl.state == AXD_RUN && s_dl.total) {
    snprintf(tail, cap, "\xe2\x86\x93 map %u%%", (unsigned)(s_dl.have * 100 / s_dl.total));
    return true;
  }
  if (!s_c4.fetch_browse && s_ax_map_ph > 0) { snprintf(tail, cap, "not downloaded"); return true; }
  return false;
}

static const char* apexMapNoTilesText4() {
  return "No offline map here.\n\nSettings > APEX > Offline maps";
}

// ======================================================================
// Settings > APEX > Storage
// ======================================================================
static lv_obj_t* s_ax4_sd_lbl = nullptr;
static uint32_t s_ax4_sd_shown_gen = 0;

static const char* kApexNoCard4 =
    "APEX Mesh OS keeps maps and message history on a microSD card. Use one FAT32 card "
    "(SanDisk Ultra or Industrial, 16-32 GB), formatted as ONE volume with SD Card Formatter.";

static void apexSd4Text(char* b, size_t cap) {
  const ApexSd4& s = s_sd4;
  if (!s.valid) { snprintf(b, cap, "Reading the card..."); return; }
  if (!s.present) { snprintf(b, cap, "No SD card.\n%s", kApexNoCard4); return; }
  char card[16], vol[16], fre[16], mp[16], hb[16];
  apexFmtBytes(card, sizeof card, s.card);
  apexFmtBytes(vol, sizeof vol, s.total);
  apexFmtBytes(fre, sizeof fre, apexSdFree());
  apexFmtBytes(mp, sizeof mp, s.maps_bytes);
  apexFmtBytes(hb, sizeof hb, s.hist_bytes);
  char cl[24];
  if (s.cluster >= 1024) snprintf(cl, sizeof cl, "%u KB", (unsigned)(s.cluster / 1024));
  else if (s.cluster) snprintf(cl, sizeof cl, "%u bytes", (unsigned)s.cluster);
  else snprintf(cl, sizeof cl, "unknown");
  const char* fsn = s.fs_type == 3 ? "FAT32" : s.fs_type == 4 ? "exFAT" : s.fs_type == 2 ? "FAT16" : s.fs_type == 1 ? "FAT12" : "unknown";
  int n = snprintf(b, cap, "Card size: %s\nUsable volume: %s (%s%s)\nFree: %s\nCluster: %s\nOffline maps: %s in %d region%s\nHistory: %s in %lu files",
                   card, vol, fsn, s.fs_type == 3 ? ", OK" : s.fs_type == 4 ? ", works" : "", fre, cl, mp, (int)s_ax_inst_n,
                   s_ax_inst_n == 1 ? "" : "s", hb, (unsigned long)s.hist_files);
  if (s.layout_read && s.layout.nparts > 1 && n > 0 && (size_t)n < cap) {
    n += snprintf(b + n, cap - n, "\nPartitions:");
    for (int i = 0; i < s.layout.nparts && (size_t)n < cap; ++i) {
      const auto& p = s.layout.parts[i];
      char ps[16]; apexFmtBytes(ps, sizeof ps, p.sectors * 512ull);
      n += snprintf(b + n, cap - n, "  %d) %s %s%s", i + 1, apex::sdlayout::typeName(p.type), ps, i == s.layout.mounted ? " (used)" : "");
    }
  }
}
static bool apexSdWastes() { return s_sd4.valid && s_sd4.present && apex::sdlayout::wastesSpace(s_sd4.card, s_sd4.total); }

static void apexStorage4RefreshCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
#if APEX_HW && defined(HAS_TDECK_GT911)
  // 0.4.8: a real retry. A card that does not answer gets a full unmount + mount (the same
  // ladder as boot), not just a new reading of the old state.
  if (apexUsbOwnsCard()) { if (g_lv.task) g_lv.task->showAlert("The computer has the card: tap Done in USB drive mode first", 2500); return; }
  s_sd_retry_after_ms = 0;
  const bool alive = mapSdStorageMounted() && sdProbeAlive();
  if (!alive) {
    if (!apexSdRemount()) { if (g_lv.task) g_lv.task->showAlert("The card is busy: try again in a moment", 1800); return; }
    if (mapSdStorageMounted()) { apexMapUseSd4(); apexMapsChanged(); }
    if (g_lv.task) g_lv.task->showAlert(mapSdStorageMounted() ? "Card mounted" : "No card found: push it in until it clicks", 2200);
  }
#endif
  s_sd4.valid = false;
  apexSd4Request();
}
static void apexOpenMaps4Cb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  openSettingsCategory(CAT_APEX_MAPS);
}

// ---- 0.4.3: Storage tools ---------------------------------------------------------
static lv_obj_t* s_ax4_test_lbl = nullptr;
static apexsd::FormatGate s_ax_fmt_gate;

static void apexStorageTestTick() {
#if APEX_HW && CAP_MAP_PMTILES
  if (!s_ax_test_done) {
    if (s_ax_test_running && (s_ax_test_stress || s_ax_test_speed) && s_ax_test_msg[0] && s_ax4_test_lbl && lv_obj_is_valid(s_ax4_test_lbl)) {
      static uint32_t t = 0;
      if (millis() - t > 1000) { t = millis(); lv_label_set_text(s_ax4_test_lbl, s_ax_test_msg); }
    }
    return;
  }
  s_ax_test_done = false;
  s_ax_test_running = false;
  if (s_ax4_test_lbl && lv_obj_is_valid(s_ax4_test_lbl)) lv_label_set_text(s_ax4_test_lbl, s_ax_test_msg);
  else s_ax4_test_lbl = nullptr;
  if (g_lv.task) g_lv.task->showAlert(s_ax_test_msg, 3500);
#endif
}
static void apexCardTestCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
#if APEX_HW && CAP_MAP_PMTILES
  if (s_dl.state == AXD_RUN) { if (g_lv.task) g_lv.task->showAlert("Pause the map download first", 2200); return; }
  if (!mapSdStorageMounted()) { if (g_lv.task) g_lv.task->showAlert("No SD card", 1600); return; }
  const int kind = (int)(intptr_t)lv_event_get_user_data(e);   // 0 card test, 1 stress, 2 download speed
  const bool stress = kind == 1;
  if (s_ax_test_running) {   // the same row stops a running stress test
    if (s_ax_test_stress) s_ax_test_stop = true;
    return;
  }
  if (kind == 2) {
    if (WiFi.status() != WL_CONNECTED) {
      const int idx = s_cfg_apex.map_ssid[0] ? touchPrefsFindWifiNet(s_cfg_apex.map_ssid) : -1;
      if (idx < 0) { if (g_lv.task) g_lv.task->showAlert("Set up Wi-Fi for maps first (Offline maps)", 2500); return; }
      if (!wifiConfigGetRadioEnabled()) { if (!wifiPrepareEnable()) return; wifiRadioSwitch(true); }
      touchPrefsConnectWifiNet(idx);
    }
    s_ax_test_speed = true;
    s_ax_test_stress = false;
    s_ax_test_running = true;
    if (s_ax4_test_lbl && lv_obj_is_valid(s_ax4_test_lbl)) lv_label_set_text(s_ax4_test_lbl, "Speed test: joining Wi-Fi...");
    s_dl.req_test = true;
    apexWorker4Kick();
    return;
  }
  s_ax_test_speed = false;
  s_ax_test_stress = stress;
  s_ax_test_running = true;
  if (s_ax4_test_lbl && lv_obj_is_valid(s_ax4_test_lbl))
    lv_label_set_text(s_ax4_test_lbl, stress ? "Stress test: 2 GB written, read back, deleted (about 2 hours). Tap again to stop."
                                             : "Testing: writing 1 MB, then reading it back...");
  s_dl.req_test = true;
  apexWorker4Kick();
#else
  if (g_lv.task) g_lv.task->showAlert("Card OK - write 412 KB/s, read 905 KB/s (simulator)", 2500);
#endif
}

#if APEX_HW && defined(HAS_TDECK_GT911)
static void apexFmtStep2() {
  if (!s_ax_fmt_gate.confirm() || !s_ax_fmt_gate.take()) return;
  if (s_ax_sd_busy || s_dl.state == AXD_RUN) {
    if (g_lv.task) g_lv.task->showAlert("Pause the map download first", 2200);
    return;
  }
  s_sd_format_au = apexsd::formatClusterBytes(s_sd4.card);   // 32 KB clusters (<= 32 GB)
  apexHangPause(120000);   // 0.4.8: a big card can take a while: not a hang
  fmSdDoFormat();   // wadamesh's formatter: waits for the card to be idle, unmounts, f_mkfs FAT32,
                    // remounts, re-creates the folders (MAPS included); the internal flash is never touched
}
static void apexFmtStep1() {
  if (s_ax_fmt_gate.confirm()) return;   // (cannot happen: step 1 never grants)
  s_confirm_owner_next = true;
  showConfirm("Really format the microSD card now?\n\nCard only. Contacts, keys and settings in the T-Deck's own memory are not touched.",
              "Format now", apexFmtStep2);
}
#endif
static void apexFormatCardCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
#if APEX_HW && defined(HAS_TDECK_GT911)
  if (!s_sd4.valid || !s_sd4.present) { if (g_lv.task) g_lv.task->showAlert("No SD card", 1600); return; }
  if (!s_ax_fmt_gate.start(s_sd4.card)) {
    showConfirm("This card is larger than 32 GB. Format it on a PC (SD Card Formatter); the T-Deck formats FAT32 cards up to 32 GB.", "OK", nullptr);
    return;
  }
  s_confirm_owner_next = true;
  showConfirm("This erases EVERYTHING on the microSD card (maps, history).\n\nFAT32, 32 KB clusters.", "Continue", apexFmtStep1);
#else
  if (g_lv.task) g_lv.task->showAlert("Format card: on the device only", 1800);
#endif
}
// After wadamesh's formatter remounted the card.
static void apexAfterFormat() {
  s_sd4.valid = false;
  apexSd4Request();
  apexMapsChanged();
}

// ---- 0.4.4: SD error log (Settings > APEX > Storage) ----
static void apexSdLogSave() {
  static uint8_t blob[apexsdlog::kBlobBytes];
  apexsdlog::Ring r;
  apexSdLogCopy(&r);
  const size_t n = r.save(blob, sizeof blob);
  Preferences p;
  if (n && p.begin("apex", false)) { p.putBytes("sdlog", blob, n); p.end(); }
}
static void apexSdLogLoad() {
  static uint8_t blob[apexsdlog::kBlobBytes];
  Preferences p;
  if (!p.begin("apex", true)) return;
  const size_t n = p.getBytesLength("sdlog") == sizeof blob ? p.getBytes("sdlog", blob, sizeof blob) : 0;
  p.end();
  if (n) apexSdLogRestore(blob, (unsigned)n);
}
static lv_obj_t* s_ax_sdlog_page = nullptr;
static void apexSdLogClose() {
  if (s_ax_sdlog_page) popupClose(&s_ax_sdlog_page);
  settingsSubPageClose(apexSdLogClose);
}
static void apexSdLogOpen();
static void apexSdLogClearCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexSdLogClear();
  apexSdLogSave();
  lv_async_call([](void*) { apexSdLogOpen(); }, nullptr);   // rebuild, not from inside this button
}
// Settings > Storage > SD error log: a scrolling page, newest first, with Clear log.
static void apexSdLogOpen() {
  apexSdLogClose();
  static apexsdlog::Ring r;
  apexSdLogCopy(&r);
  s_ax_sdlog_page = settingsSubPageOpen("SD error log", apexSdLogClose);
  const lv_coord_t sw = lv_disp_get_hor_res(nullptr);
  lv_obj_t* list = lv_obj_create(s_ax_sdlog_page);
  lv_obj_remove_style_all(list);
  lv_obj_set_size(list, sw - 12, lv_obj_get_height(s_ax_sdlog_page) - 12);
  lv_obj_set_pos(list, 6, 6);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 6, LV_PART_MAIN);
  lv_obj_set_scroll_dir(list, LV_DIR_VER);
  const uint32_t now_ms = millis();
  mesh::RTCClock* rtc = the_mesh.getRTCClock();
  uint32_t now_ep = rtc ? rtc->getCurrentTime() : 0;
#if defined(WADA_WEB)
  now_ep = (uint32_t)time(nullptr);
#endif
  char ln[112];
  snprintf(ln, sizeof ln, r.size() ? "Last %d SD events, newest first. Kept in the T-Deck, not on the card." : "No SD errors recorded.", r.size());
  lv_obj_t* h = lv_label_create(list);
  lv_label_set_long_mode(h, LV_LABEL_LONG_WRAP);
  lv_obj_set_width(h, sw - 20);
  lv_label_set_text(h, ln);
  lv_obj_set_style_text_color(h, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  for (int i = 0; i < r.size(); ++i) {
    const apexsdlog::Event& ev = r.newest(i);
    uint32_t age = UINT32_MAX;
    if (ev.epoch && now_ep >= ev.epoch) age = now_ep - ev.epoch;
    else if (!ev.epoch && ev.ms && now_ms >= ev.ms) age = (now_ms - ev.ms) / 1000;
    apexsdlog::line(ev, age, ln, sizeof ln);
    lv_obj_t* l = lv_label_create(list);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, sw - 20);
    lv_label_set_text(l, ln);
    lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
  }
  if (r.size()) {
    lv_obj_t* b = lv_btn_create(list);
    lv_obj_set_size(b, sw - 20, SC(36));
    styleButton(b);
    lv_obj_add_event_cb(b, apexSdLogClearCb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* t = lv_label_create(b);
    lv_label_set_text(t, "Clear log");
    lv_obj_center(t);
  }
}
static void apexSdLogCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  lv_async_call([](void*) { apexSdLogOpen(); }, nullptr);
}

static void apexBuildStorageSettings() {
  if (!s_sd4.valid) apexSd4Request();
  if (apexSdWastes()) {
    lv_obj_t* w = setCard("Card not fully usable");
    setNote(w, "This card has more space than the T-Deck can use (old partitions). Format the whole card "
               "FAT32 with SD Card Formatter on a PC (sdcard.org, \"Overwrite format\"), then put it back.", SET_TONE_WARN);
  } else if (s_sd4.valid && s_sd4.present && s_sd4.layout.scheme == apex::sdlayout::kGpt) {
    lv_obj_t* w = setCard("Card layout");
    setNote(w, "This card uses GPT partitions, which the T-Deck cannot read. Format it FAT32 with SD Card Formatter on a PC.", SET_TONE_WARN);
  }
  lv_obj_t* c = setCard("microSD card");
  s_ax4_sd_lbl = setNote(c, "");
  char b[600]; apexSd4Text(b, sizeof b);
  lv_label_set_text(s_ax4_sd_lbl, b);
  s_ax4_sd_shown_gen = s_ax_inst_gen;
  setActionRow(c, UI_ICON_REFRESH_CW, "Check the card again", nullptr, apexStorage4RefreshCb);
  {
    lv_obj_t* cu = setCard("Copy maps from a computer");
#if APEX_SHOW_USB_DRIVE
    setNote(cu, s_usb_serial_gone ? "The T-Deck was a USB drive since the last restart: its USB serial port comes back after a restart."
                                  : "USB drive mode: the computer sees the SD card as a drive named APEX. Copy maps into its MAPS folder, eject it, tap Done.");
    if (s_ax_inst_bad) setNote(cu, "A map file in MAPS is incomplete (a copy was interrupted): copy it again.", SET_TONE_WARN);
    setActionRow(cu, UI_ICON_USB, "USB drive mode", nullptr, apexUsbStartCb);
#else
    // 0.4.8.1: USB drive mode hidden until B23 is fixed on hardware (the code stays; APEX_SHOW_USB_DRIVE=1 brings it back).
    setNote(cu, "Switch the T-Deck off, take the card out and put it in your computer. Copy the MAPS folder from the "
                "installer page onto it, eject it, put it back.");
    if (s_ax_inst_bad) setNote(cu, "A map file in MAPS is incomplete (a copy was interrupted): copy it again.", SET_TONE_WARN);
#endif
    // 0.4.8.1: name them ("Florida map is damaged: delete and copy it again"); the map never opens them.
    for (int i = 0; i < s_ax_inst_bad && i < 3; ++i) {
      char nm[40], m[120];
      apexPrettyId(s_ax_inst_bad_names[i], nm, sizeof nm);
      snprintf(m, sizeof m, "%s map is damaged or incomplete: delete /MAPS/%s and copy it again.", nm, s_ax_inst_bad_names[i]);
      setNote(cu, m, SET_TONE_WARN);
    }
  }
  lv_obj_t* ct = setCard("Card tools");
  s_ax4_test_lbl = setNote(ct, s_ax_test_msg[0] ? s_ax_test_msg : "Test card write: 1 MB written, read back and deleted, using the map download's own path.\nFormat card: FAT32, erases the card.");
  setActionRow(ct, UI_ICON_REFRESH_CW, "Test card write", nullptr, apexCardTestCb, (void*)(intptr_t)0);
  setActionRow(ct, UI_ICON_TIMER, "Card stress test (2 GB)", "About 2 hours; tap again to stop", apexCardTestCb, (void*)(intptr_t)1);
  setActionRow(ct, UI_ICON_REFRESH_CW, "Download speed test", "Wi-Fi alone, card alone, both", apexCardTestCb, (void*)(intptr_t)2);
  setActionRow(ct, UI_ICON_FILE_TEXT, "SD error log", nullptr, apexSdLogCb);
  setActionRow(ct, UI_ICON_X, "Format card", nullptr, apexFormatCardCb, nullptr, SET_DANGER, false);
  lv_obj_t* c2 = setCard("What the card holds");
  setNote(c2, "Offline maps: /MAPS/<region>/<region>.pmtiles, one file per region.\n"
              "Message history and data: the T-Deck's own data folder (Settings > Chats > Storage).\n"
              "Best card: SanDisk Ultra or Industrial, 16 or 32 GB, FAT32, one volume.");
  setActionRow(c2, UI_ICON_MAP, "Offline maps", nullptr, apexOpenMaps4Cb);
}

// ======================================================================
// Settings > APEX > Offline maps
// ======================================================================
static lv_obj_t* s_ax4_dl_lbl = nullptr;
static lv_obj_t* s_ax4_srv_ta = nullptr;
static lv_obj_t* s_ax4_ssid_ta = nullptr;
static lv_obj_t* s_ax4_pwd_ta = nullptr;
static lv_obj_t* s_ax4_picker = nullptr;
static int s_ax4_pick_level = -1;            // -1 = around me
static bool s_ax4_cat_wait = false;
static uint32_t s_ax4_cat_t0 = 0;   // 0.4.8: when we asked (the wait ends after 30 s, with a message)
static int s_ax4_pending = -1;               // catalog index awaiting confirm
static uint32_t s_ax4_page_gen = 0;

static int apexInstalledIndex(const char* id) {
  for (int i = 0; i < s_ax_inst_n; ++i) if (!strcmp(s_ax_inst[i].id, id)) return i;
  return -1;
}
static bool apexQueued(const char* id) {
  for (int i = 0; i < s_c4.nq; ++i) if (!strcmp(s_c4.q[i].id, id)) return true;
  return false;
}
// Bytes the queue still needs on the card (minus the head's part already there).
static uint64_t apexQueueNeed() {
  uint64_t n = 0;
  for (int i = 0; i < s_c4.nq; ++i) n += apex::regionOnCard(s_c4.q[i].bytes, s_sd4.cluster);
  if (s_c4.nq && s_dl.total == s_c4.q[0].bytes) n -= LV_MIN(n, (uint64_t)s_dl.have);
  return n;
}

static void apexDl4Text(char* b, size_t cap) {
  if (!s_c4.nq) { snprintf(b, cap, "%s", s_dl.msg[0] ? s_dl.msg : "No download in progress."); return; }
  const apex::Region& r = s_c4.q[0];
  const uint64_t have = s_dl.total == r.bytes ? s_dl.have : 0;
  const unsigned pct = r.bytes ? (unsigned)(have * 100 / r.bytes) : 0;
  char h[16], t[16], left[24] = "", rate[24] = "";
  apexFmtBytes(h, sizeof h, have);
  apexFmtBytes(t, sizeof t, r.bytes);
  if (s_dl.state == AXD_RUN && s_dl.run_start_ms) {
    // 0.4.5: speed over the last ~10 s (not since the start), and the time left at that speed.
    static apexfetch::Rate rm;
    static uint32_t rm_run = 0;
    if (rm_run != s_dl.run_start_ms) { rm_run = s_dl.run_start_ms; rm.reset(millis(), have); }
    rm.push(millis(), have);
    const uint32_t bps = rm.bps();
    const uint32_t s = rm.eta(r.bytes - have);
    if (s >= 3600) snprintf(left, sizeof left, ", %luh %02lum left", (unsigned long)(s / 3600), (unsigned long)(s % 3600 / 60));
    else if (s >= 60) snprintf(left, sizeof left, ", %lu min left", (unsigned long)((s + 59) / 60));
    else if (s) snprintf(left, sizeof left, ", %lu s left", (unsigned long)s);
    if (bps) { char m[20]; apexfetch::mbPerMin(bps, m, sizeof m); snprintf(rate, sizeof rate, " at %s", m); }
  }
  const char* st = s_c4.dl_paused ? "paused" : s_dl.state == AXD_RUN ? "downloading" : s_dl.state == AXD_WAIT_WIFI ? "joining Wi-Fi" : "waiting";
  int n = snprintf(b, cap, "%s: %u%%\n%s of %s%s%s\n%s%s%s", r.name, pct, h, t, rate, left, st,
                   s_dl.msg[0] && strcmp(s_dl.msg, st) ? " - " : "", s_dl.msg[0] && strcmp(s_dl.msg, st) ? s_dl.msg : "");
  if (s_dl.fail && n > 0 && (size_t)n < cap) {
    const apexsdlog::DlUi u = apexsdlog::dlUi(true, s_c4.dl_paused, s_dl.next_try_ms, millis());
    if (u.countdown_s) n += snprintf(b + n, cap - n, "\nRetrying in %lu s", (unsigned long)u.countdown_s);
  }
  if (s_c4.nq > 1 && n > 0 && (size_t)n < cap) snprintf(b + n, cap - n, "\nThen: %d more region%s", s_c4.nq - 1, s_c4.nq > 2 ? "s" : "");
}

static void apexMapsPageRebuild() {
  if (getActiveTab() == SETTINGS_TAB_INDEX) openSettingsCategory(CAT_APEX_MAPS);
}

static void apexSrv4SaveCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_ax4_srv_ta && lv_obj_is_valid(s_ax4_srv_ta)) {
    snprintf(s_cfg_apex.map_srv, sizeof s_cfg_apex.map_srv, "%s", lv_textarea_get_text(s_ax4_srv_ta));
    apexCfgSave();
    if (g_lv.task) g_lv.task->showAlert("Map server saved", 1200);
  }
}
static void apexWifi4SaveCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (!s_ax4_ssid_ta || !lv_obj_is_valid(s_ax4_ssid_ta)) return;
  kbMirrorSyncToReal();
  const char* ssid = lv_textarea_get_text(s_ax4_ssid_ta);
  const char* pwd = (s_ax4_pwd_ta && lv_obj_is_valid(s_ax4_pwd_ta)) ? lv_textarea_get_text(s_ax4_pwd_ta) : "";
  if (!ssid || !ssid[0]) return;
#if APEX_HW
  touchPrefsSaveWifiNet(ssid, pwd, false);
#endif
  snprintf(s_cfg_apex.map_ssid, sizeof s_cfg_apex.map_ssid, "%s", ssid);
  apexCfgSave();
  if (g_lv.task) g_lv.task->showAlert("Home Wi-Fi saved", 1200);
}

static void apexCatalogRequest() {
#if APEX_HW && CAP_MAP_PMTILES
  if (!s_cfg_apex.map_srv[0]) { if (g_lv.task) g_lv.task->showAlert("Set the map server first", 1800); return; }
  if (WiFi.status() != WL_CONNECTED) { if (g_lv.task) g_lv.task->showAlert("Connect to Wi-Fi first", 1800); return; }
  if (!s_ax_cat) s_ax_cat = (apex::Region*)psAlloc(sizeof(apex::Region) * kAxCatMax);
  if (!s_ax_cat) { if (g_lv.task) g_lv.task->showAlert("Not enough memory for the map list: restart the T-Deck", 2500); return; }
  s_ax_cat_done = false;
  s_ax_cat_bytes = 0;
  s_dl.req_cat = true;
  s_ax4_cat_wait = true;
  s_ax4_cat_t0 = millis();
  if (!apexWorker4Kick()) {   // 0.4.8: the worker could not start (low memory): say so now, not never
    s_dl.req_cat = false;
    s_ax_cat_err = -6;
    s_ax_cat_done = true;
  }
  if (g_lv.task) g_lv.task->showAlert("Asking the map server...", 1200);
#endif
}
static void apexCheckServer4Cb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexSrv4SaveCb(e);
  apexCatalogRequest();
}

static void apexFetchBrowseCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  s_c4.fetch_browse = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  apexCfg4Save();
  if (s_c4.fetch_browse) apexMapUseSd4();   // what it fetches goes to the card
  if (s_map_canvas) { freeMapTiles(); renderMapTiles(); }
}
static void apexKeepAwakeCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  s_c4.keep_awake = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  apexCfg4Save();
}
static void apexDlPauseCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_c4.dl_paused = !s_c4.dl_paused;
  if (s_c4.dl_paused) s_dl.stop = true;
  else { s_dl.fails = 0; s_dl.err_stop = false; s_dl.msg[0] = 0; }   // Retry / Resume: three fresh automatic retries
  s_dl.next_try_ms = millis();
  apexCfg4Save();
  apexMapsPageRebuild();
}
// "Retry now": any error on screen has this button (0.4.4); a fresh set of silent recoveries.
static void apexDlRetryNowCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_c4.dl_paused = false;
  s_dl.err_stop = false;
  s_dl.fails = 0;
  s_dl.fail = 0;
  s_dl.rec.reset();
  s_dl.recover = true;
  snprintf(s_dl.msg, sizeof s_dl.msg, "retrying");
  s_dl.next_try_ms = millis();
  apexCfg4Save();
  apexMapsPageRebuild();
}
static void apexDlCancelDo() {
  if (!s_c4.nq) return;
  s_dl.stop = true;
#if APEX_HW && CAP_MAP_PMTILES
  if (s_dl.state != AXD_RUN) { snprintf(s_dl.del_id, sizeof s_dl.del_id, "%s", s_c4.q[0].id); if (apexInstalledIndex(s_c4.q[0].id) < 0) { s_dl.req_del = true; apexWorker4Kick(); } }
#endif
  memmove(&s_c4.q[0], &s_c4.q[1], sizeof(apex::Region) * (s_c4.nq - 1));
  --s_c4.nq;
  s_dl.total = s_dl.have = 0;
  apexCfg4Save();
  apexMapsPageRebuild();
}
static void apexDlCancelCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  showConfirm("Cancel this download? What came so far stays on the card until it is removed.", "Cancel it", apexDlCancelDo);
}

static int s_ax4_del_idx = -1;
static void apexDeleteDo() {
  if (s_ax4_del_idx < 0 || s_ax4_del_idx >= s_ax_inst_n) return;
#if CAP_MAP_PMTILES
  resetPmTilesArchiveCache();   // nothing holds the file while it goes
#endif
#if APEX_HW && CAP_MAP_PMTILES
  snprintf(s_dl.del_id, sizeof s_dl.del_id, "%s", s_ax_inst[s_ax4_del_idx].id);
  s_dl.req_del = true;
  apexWorker4Kick();
#endif
  if (g_lv.task) g_lv.task->showAlert("Removing it from the card...", 1500);
  s_ax4_del_idx = -1;
}
static void apexInstalledRowCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  if (i < 0 || i >= s_ax_inst_n) return;
  s_ax4_del_idx = i;
  static char m[200];
  char sz[16]; apexFmtBytes(sz, sizeof sz, s_ax_inst_size[i]);
  snprintf(m, sizeof m, "%s\n%s, zoom %u-%u, built %s\n\nDelete it from the card?", s_ax_inst[i].name, sz,
           s_ax_inst[i].zmin, s_ax_inst[i].zmax, s_ax_inst[i].built);
  showConfirm(m, "Delete", apexDeleteDo);
}
// Update: queue every installed region the server has a newer build of.
static void apexUpdateAllCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (!s_ax_cat_n) { apexCatalogRequest(); return; }
  int k = 0;
  for (int i = 0; i < s_ax_inst_n; ++i)
    for (int j = 0; j < s_ax_cat_n; ++j)
      if (!strcmp(s_ax_cat[j].id, s_ax_inst[i].id) && (strcmp(s_ax_cat[j].built, s_ax_inst[i].built) || s_ax_cat[j].bytes != s_ax_inst[i].bytes)) {
        apexQueueRegion(s_ax_cat[j]);
        ++k;
      }
  if (g_lv.task) g_lv.task->showAlert(k ? "Updates queued" : "All maps are up to date", 1600);
  if (k) apexMapsPageRebuild();
}

// ---- region picker (sub-page) ----
static void apexPickerClose() {
  if (s_ax4_picker) popupClose(&s_ax4_picker);
  settingsSubPageClose(apexPickerClose);
}
static void apexQueuePendingDo() {
  if (s_ax4_pending < 0 || s_ax4_pending >= s_ax_cat_n) return;
  apexQueueRegion(s_ax_cat[s_ax4_pending]);
  s_ax4_pending = -1;
  apexPickerClose();
  if (g_lv.task) g_lv.task->showAlert("Download queued", 1400);
  apexMapsPageRebuild();
}
// Size vs free space; blocks a region that does not fit and says what would.
static bool apexCheckFits(const apex::Region& r, char* msg, size_t cap) {
  const uint64_t need = apex::regionOnCard(r.bytes, s_sd4.cluster);
  const uint64_t fre = apexSdFree();
  const uint64_t queued = apexQueueNeed();
  char n1[16], n2[16], cl[16];
  apexFmtBytes(n1, sizeof n1, need);
  apexFmtBytes(n2, sizeof n2, fre > queued ? fre - queued : 0);
  if (s_sd4.cluster >= 1024) snprintf(cl, sizeof cl, "%u KB", (unsigned)(s_sd4.cluster / 1024)); else snprintf(cl, sizeof cl, "unknown");
  if (!s_sd4.valid || !s_sd4.present) { snprintf(msg, cap, "No SD card: put one in first."); return false; }
  if (!apex::fits(need + queued, fre, s_sd4.total)) {
    snprintf(msg, cap, "Not enough space for %s: it needs %s on this card, %s free.\n\nTry a smaller level (%s).", r.name, n1, n2,
             r.level == apex::kLevelCountry ? "State" : r.level == apex::kLevelState ? "County or City" : "City");
    return false;
  }
  snprintf(msg, cap, "Download %s?\n\n%lu tiles, zoom %u-%u\n%s on this card (%s clusters), %s free.", r.name, (unsigned long)r.tiles,
           r.zmin, r.zmax, n1, cl, n2);
  return true;
}
static void apexPickRowCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  if (i < 0 || i >= s_ax_cat_n) return;
  static char m[260];
  s_ax4_pending = i;
  if (apexCheckFits(s_ax_cat[i], m, sizeof m)) showConfirm(m, "Download", apexQueuePendingDo);
  else showConfirm(m, nullptr, nullptr);
}
static void apexPickerOpen(int level) {
  apexPickerClose();
  s_ax4_pick_level = level;
  static const char* titles[] = {"City (15 mi)", "County", "State", "Country"};
  s_ax4_picker = settingsSubPageOpen(level < 0 ? "Around me" : titles[level], apexPickerClose);
  const lv_coord_t sw = lv_disp_get_hor_res(nullptr);
  lv_obj_t* list = lv_obj_create(s_ax4_picker);
  lv_obj_remove_style_all(list);
  lv_obj_set_size(list, sw - 12, lv_obj_get_height(s_ax4_picker) - 12);
  lv_obj_set_pos(list, 6, 6);
  lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(list, 5, LV_PART_MAIN);
  lv_obj_set_scroll_dir(list, LV_DIR_VER);
  if (level >= 0) {
    lv_obj_t* h = lv_label_create(list);
    lv_label_set_long_mode(h, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(h, sw - 20);
    lv_label_set_text(h, apex::levelHelp((apex::Level)level));
    lv_obj_set_style_text_font(h, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(h, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  }
  // 0.4.8: kAxCatMax is 512 now: the index lives in PSRAM (not the small UI stack, not internal RAM).
  static int* idx = nullptr;
  if (!idx) idx = (int*)psAlloc(sizeof(int) * kAxCatMax);
  if (!idx) {   // the page (with its Back) stays, and says why it is empty
    lv_obj_t* l = lv_label_create(list);
    lv_label_set_text(l, "Not enough memory for the list. Restart the T-Deck, then try again.");
    return;
  }
  int k = 0;
  bool no_pos = false;
  if (level < 0) {
    // GPS fix, else a hand-set position, else the last fix (0.4.4). Never the map's default centre.
    double la = 0, lo = 0;
    if (apexMyPosition(&la, &lo)) k = apex::aroundMe(s_ax_cat, s_ax_cat_n, la, lo, idx, kAxCatMax);
    else no_pos = true;
  } else {
    for (int i = 0; i < s_ax_cat_n; ++i) if (s_ax_cat[i].level == level) idx[k++] = i;
  }
  if (no_pos) {
    lv_obj_t* l = lv_label_create(list);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, sw - 20);
    lv_label_set_text(l, apexsdlog::aroundMeNoPosText());
    lv_obj_set_style_text_color(l, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
    static const char* kAlt[] = { "Pick a County instead", "Pick a State instead" };
    for (int a = 0; a < 2; ++a) {
      lv_obj_t* b = lv_btn_create(list);
      lv_obj_set_size(b, sw - 20, SC(36));
      styleButton(b);
      lv_obj_add_event_cb(b, [](lv_event_t* ev) {
        if (lv_event_get_code(ev) != LV_EVENT_CLICKED) return;
        // The picker page is rebuilt: never from inside this button's own event.
        lv_async_call([](void* u) { apexPickerOpen((int)(intptr_t)u); }, lv_event_get_user_data(ev));
      }, LV_EVENT_CLICKED, (void*)(intptr_t)(1 + a));
      lv_obj_t* t = lv_label_create(b);
      lv_label_set_text(t, kAlt[a]);
      lv_obj_center(t);
    }
  } else if (!k) {
    lv_obj_t* l = lv_label_create(list);
    lv_label_set_text(l, s_ax_cat_n ? "Nothing on the server for this yet." : "Tap Check server first.");
    lv_obj_set_style_text_color(l, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  }
  const uint64_t fre = apexSdFree();
  for (int c = 0; c < k; ++c) {
    const apex::Region& r = s_ax_cat[idx[c]];
    lv_obj_t* row = lv_btn_create(list);
    lv_obj_set_size(row, sw - 20, SC(42));
    styleButton(row);
    lv_obj_set_style_pad_ver(row, 3, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(row, 6, LV_PART_MAIN);
    lv_obj_add_event_cb(row, apexPickRowCb, LV_EVENT_CLICKED, (void*)(intptr_t)idx[c]);
    const uint64_t need = apex::regionOnCard(r.bytes, s_sd4.cluster);
    const bool fits = apex::fits(need + apexQueueNeed(), fre, s_sd4.total);
    const int inst = apexInstalledIndex(r.id);
    char sz[16]; apexFmtBytes(sz, sizeof sz, need);
    char sub[80];
    snprintf(sub, sizeof sub, "%s%s  z%u-%u  %s%s", level < 0 ? apex::levelName(r.level) : "", level < 0 ? "  " : "", r.zmin, r.zmax, sz,
             inst >= 0 ? "  installed" : apexQueued(r.id) ? "  queued" : !fits ? "  too big" : "");
    lv_obj_t* n = lv_label_create(row);
    lv_label_set_text(n, r.name);
    lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
    lv_obj_set_width(n, sw - 40);
    lv_obj_set_style_text_font(n, &g_font_14, LV_PART_MAIN);
    lv_obj_align(n, LV_ALIGN_TOP_LEFT, 4, 2);
    lv_obj_t* s = lv_label_create(row);
    lv_label_set_text(s, sub);
    lv_obj_set_style_text_font(s, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s, lv_color_hex(!fits && inst < 0 ? 0xE5534B : COLOR_SUB), LV_PART_MAIN);
    lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 4, -2);
  }
  lv_obj_move_foreground(s_ax4_picker);
}
static void apexPickLevelCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int lv = (int)(intptr_t)lv_event_get_user_data(e) - 1;
  if (!s_ax_cat_n) { apexCatalogRequest(); s_ax4_pick_level = lv; return; }
  apexPickerOpen(lv);
}

static void apexBuildMapsSettings() {
  if (!s_sd4.valid) apexSd4Request();
  s_ax4_page_gen = s_ax_inst_gen;
  // Downloads
  if (s_c4.nq || s_dl.msg[0]) {
    lv_obj_t* c = setCard("Download");
    s_ax4_dl_lbl = setNote(c, "");
    char b[300]; apexDl4Text(b, sizeof b);
    lv_label_set_text(s_ax4_dl_lbl, b);
    if (s_c4.nq) {
      if (apexsdlog::dlUi(s_dl.fail != 0, s_c4.dl_paused, s_dl.next_try_ms, millis()).retry_now)
        setActionRow(c, UI_ICON_REFRESH_CW, "Retry now", nullptr, apexDlRetryNowCb, nullptr, SET_NORMAL, false);
      setActionRow(c, s_c4.dl_paused ? UI_ICON_REFRESH_CW : UI_ICON_TIMER, s_c4.dl_paused ? "Resume" : "Pause", nullptr, apexDlPauseCb, nullptr, SET_NORMAL, false);
      setActionRow(c, UI_ICON_X, "Cancel this download", nullptr, apexDlCancelCb, nullptr, SET_DANGER, false);
      setSwitchRow(c, "Keep the screen on", "While a region downloads. Downloads pause below 20% battery unless charging, and resume by themselves.",
                   s_c4.keep_awake, apexKeepAwakeCb);
    }
  } else {
    s_ax4_dl_lbl = nullptr;
  }
  // 0.4.6: the map's own settings
  {
    lv_obj_t* c = setCard("Map");
    apexLocateZoomRow(c);
  }
  // Installed
  {
    lv_obj_t* c = setCard("On this card");
    if (!s_ax_inst_n) {
      setNote(c, s_sd4.valid && !s_sd4.present ? "No SD card." : "No offline maps yet. Add a region below.");
    } else {
      for (int i = 0; i < s_ax_inst_n; ++i) {
        char v[48], sz[16];
        apexFmtBytes(sz, sizeof sz, s_ax_inst_size[i]);
        snprintf(v, sizeof v, "%s  %s", sz, s_ax_inst[i].built);
        setActionRowRaw(c, UI_ICON_MAP, s_ax_inst[i].name, v, apexInstalledRowCb, (void*)(intptr_t)i, SET_NORMAL, false);
      }
      setActionRow(c, UI_ICON_REFRESH_CW, "Update", "newer builds from the server", apexUpdateAllCb, nullptr, SET_NORMAL, false);
      setNote(c, "Tap a region to delete it.");
    }
  }
  // Add
#if !APEX_WIFI_MAP_DL
  {
    lv_obj_t* c = setCard("Add maps");
    setNote(c, "Maps go on from your computer: open the APEX installer page, Step 5. Pick your states and click "
               "\"Put maps on my SD card\" with this T-Deck's card in the computer's card reader. Then put the card back.");
    if (s_ax_inst_bad) setNote(c, "A map on this card is damaged or incomplete (see Storage): copy it again.", SET_TONE_WARN);
  }
  if (false)
#endif
  {
    lv_obj_t* c = setCard("Add a region");
    char fre[16]; apexFmtBytes(fre, sizeof fre, apexSdFree());
    char v[40]; snprintf(v, sizeof v, "%s free", s_sd4.present ? fre : "no card");
    setActionRow(c, UI_ICON_MAP_PIN, "Around me", v, apexPickLevelCb, (void*)(intptr_t)0);
    setActionRow(c, UI_ICON_HOUSE, "City", "15 mi, z8-17", apexPickLevelCb, (void*)(intptr_t)1);
    setActionRow(c, UI_ICON_MAP, "County", "z8-16", apexPickLevelCb, (void*)(intptr_t)2);
    setActionRow(c, UI_ICON_COMPASS, "State", "z5-13", apexPickLevelCb, (void*)(intptr_t)3);
    setActionRow(c, UI_ICON_GLOBE, "Country", "z3-10", apexPickLevelCb, (void*)(intptr_t)4);
    setNote(c, "City: house level. County: street level. State: towns and main roads (add a county or city for street detail). "
               "Country: overview. Regions can overlap; the map uses the most detailed one.");
#if APEX_SHOW_USB_DRIVE
    setActionRow(c, UI_ICON_USB, "Copy from a computer (USB)", nullptr, apexUsbStartCb);
#else
    setNote(c, "From a computer: take the card out and copy the MAPS folder from the installer page onto it.");
#endif
  }
  // Browsing
#if !APEX_WIFI_MAP_DL
  if (false)   // 0.4.8.1: no network map use while Wi-Fi downloads are hidden
#endif
  {
    lv_obj_t* c = setCard("While browsing");
    setSwitchRow(c, "Fetch missing tiles while browsing",
                 "Off: the map uses only what is on the SD card, never the network. On: with Wi-Fi, tiles you look at that are "
                 "missing come from the map server and are saved on the card.", s_c4.fetch_browse, apexFetchBrowseCb);
  }
  // Server + Wi-Fi
#if !APEX_WIFI_MAP_DL
  if (false)
#endif
  {
    lv_obj_t* c = setCard("APEX map server");
    s_ax4_srv_ta = setField(c, "Server address (host:port)", nullptr, 63);
    taSetPlaceholder(s_ax4_srv_ta, "maps.example.org or 192.168.x.x:8097");
    lv_textarea_set_text(s_ax4_srv_ta, s_cfg_apex.map_srv);
    setButton(c, UI_ICON_REFRESH_CW, "Check server", apexCheckServer4Cb, nullptr, SET_PRIMARY);
    char st[64];
    snprintf(st, sizeof st, s_ax_cat_n ? "%d regions on the server" : "Not checked yet", (int)s_ax_cat_n);
    setNote(c, st);
  }
#if !APEX_WIFI_MAP_DL
  if (false)
#endif
  {
    lv_obj_t* c = setCard("Home Wi-Fi for downloads");
    s_ax4_ssid_ta = setField(c, "Network name (SSID)", nullptr, 32);
    lv_textarea_set_text(s_ax4_ssid_ta, s_cfg_apex.map_ssid);
    s_ax4_pwd_ta = setField(c, "Password", nullptr, 63);
    lv_textarea_set_password_mode(s_ax4_pwd_ta, true);
    setButton(c, UI_ICON_WIFI, "Save home Wi-Fi", apexWifi4SaveCb, nullptr);
    setNote(c, "Downloads join this network by themselves and turn Wi-Fi off again afterwards if it was off.");
  }
  {
    lv_obj_t* c = setCard("Copy from a PC instead");
    setNote(c, "Copy <region>.pmtiles from the map server's page to the card as /MAPS/<region>/<region>.pmtiles "
               "(one folder per region, named like the file).");
  }
}

// ======================================================================
// Settings > Clock: time source, DST, quick fix
// ======================================================================
static lv_obj_t* s_ax4_time_lbl = nullptr;
static lv_obj_t* s_ax4_adj_lbl = nullptr;
static void apexTimeText(char* b, size_t cap) {
  const time_t now = (time_t)the_mesh.getRTCClock()->getCurrentTime();
  struct tm l; localtime_r(&now, &l);
  char tb[40]; strftime(tb, sizeof tb, "%a %d %b %H:%M %Z", &l);
  const uint8_t src = g_apex_time_src;
  const char* sn = src == APEX_TS_GPS ? "GPS" : src == APEX_TS_WIFI ? "Wi-Fi (internet time)" : src == APEX_TS_MANUAL ? "set by hand"
                 : src == APEX_TS_PHONE ? "phone app" : "clock chip (not synced since start)";
  char ago[24] = "";
  if (src != APEX_TS_NONE && g_apex_time_src_ms) {
    const uint32_t m = (millis() - g_apex_time_src_ms) / 60000;
    if (m < 1) snprintf(ago, sizeof ago, ", just now");
    else if (m < 120) snprintf(ago, sizeof ago, ", %lu min ago", (unsigned long)m);
    else snprintf(ago, sizeof ago, ", %lu h ago", (unsigned long)(m / 60));
  }
  snprintf(b, cap, "Now: %s\nTime source: %s%s\nThe clock sets itself from Wi-Fi when online and from GPS off-grid.", tb, sn, ago);
}
static void apexAdjLabelRefresh() {
  if (!s_ax4_adj_lbl || !lv_obj_is_valid(s_ax4_adj_lbl)) return;
  char b[8]; const int a = apexTzAdjust();
  if (a) snprintf(b, sizeof b, "%+d h", a); else snprintf(b, sizeof b, "0 h");
  lv_label_set_text(s_ax4_adj_lbl, b);
}
static void apexTimeRefreshLabels() {
  if (s_ax4_time_lbl && lv_obj_is_valid(s_ax4_time_lbl)) { char b[200]; apexTimeText(b, sizeof b); lv_label_set_text(s_ax4_time_lbl, b); }
  apexAdjLabelRefresh();
}
static void apexDstCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = setChoiceIndex(e);
  if (i < 0 || i > 2) return;
  apexTzSetDstMode((uint8_t)i);
  setChoicePick(lv_obj_get_parent(lv_event_get_current_target(e)), i);
  applyTimeOffsetNow();
  apexTimeRefreshLabels();
}
static void apexAdjStep(int d) {
  apexTzSetAdjust(apexTzAdjust() + d);
  applyTimeOffsetNow();
  apexTimeRefreshLabels();
}
static void apexAdjMinusCb(lv_event_t* e) { if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexAdjStep(-1); }
static void apexAdjPlusCb(lv_event_t* e) { if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexAdjStep(+1); }

static void apexClockRows() {
  lv_obj_t* c = setCard("Clock");
  s_ax4_time_lbl = setNote(c, "");
  static const char* const dst_opts[] = {"Auto", "On", "Off"};
  setChoiceRow(c, "Daylight saving time", "Auto follows the zone's rules (US: 2nd Sunday of March to 1st Sunday of November).",
               dst_opts, 3, apexTzDstMode(), apexDstCb);
  s_ax4_adj_lbl = setStepperRow(c, "Quick fix", "Clock an hour off? One tap here.", "-1 h", "+1 h", apexAdjMinusCb, apexAdjPlusCb, nullptr, nullptr);
  apexTimeRefreshLabels();
}

// 0.4.0's silent zone from GPS. 0.4.1 asks instead (apexTzGpsAskTick in ApexV041.inc).
[[maybe_unused]] static void apexTzAutoTick() {
  static uint32_t last = 0;
  if (millis() - last < 15000) return;
  last = millis();
  if (apexTzConfirmed() || !g_lv.task || !g_lv.task->getGpsFix()) return;
  const double la = g_lv.task->getNodeLat(), lo = g_lv.task->getNodeLon();
  if (la == 0.0 && lo == 0.0) return;
  bool exact = false;
  const uint8_t z = ApexTime::suggest(la, lo, &exact);
  apexTzSetConfirmed(true);
  if (!exact || z == touchPrefsGetTimezone()) return;
  touchPrefsSetTimezone(z);
  applyTimeOffsetNow();
  char m[80]; snprintf(m, sizeof m, "Time zone set from GPS: %s (Settings > Clock)", TimeZones::label(z));
  g_lv.task->showAlert(m, 2600);
}

// ======================================================================
// First-boot wizard: "Time and zone" (step 3) and "Offline maps" (step 4)
// ======================================================================
static lv_obj_t* setupBtn(const char* txt, lv_event_cb_t cb, bool primary, lv_coord_t x, lv_coord_t y, lv_coord_t w);
static int setupHeader(const char* title, const char* blurb, const char* step_tag);
static void setupShowStep(int step);

static int s_ax_wz_zone = -1;          // picked zone id
static bool s_ax_wz_time_only = false; // Skip on the welcome page: only the zone, then done
static void setupWizardClose();
static bool apexTzNeedsChoice();
static int s_ax_wz_sub = 0;            // maps step: 0 Wi-Fi, 1 region
static int s_ax_wz_region = -1;        // picked catalog index
static lv_obj_t* s_ax_wz_list = nullptr;
static lv_obj_t* s_ax_wz_ssid = nullptr;
static lv_obj_t* s_ax_wz_pwd = nullptr;
static lv_obj_t* s_ax_wz_time_ta = nullptr;
static lv_obj_t* s_ax_wz_status = nullptr;

static lv_obj_t* apexWzList(lv_coord_t y, lv_coord_t h) {
  const lv_coord_t sw = lv_disp_get_hor_res(nullptr);
  lv_obj_t* l = lv_obj_create(s_setup_root);
  lv_obj_remove_style_all(l);
  lv_obj_set_size(l, sw - 24, h);
  lv_obj_set_pos(l, 12, y);
  lv_obj_set_flex_flow(l, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(l, 4, LV_PART_MAIN);
  lv_obj_set_scroll_dir(l, LV_DIR_VER);
  lv_obj_set_scrollbar_mode(l, LV_SCROLLBAR_MODE_AUTO);
  return l;
}
static lv_obj_t* apexWzRow(lv_obj_t* list, const char* text, const char* sub, bool sel, lv_event_cb_t cb, int ud) {
  const lv_coord_t rw = lv_disp_get_hor_res(nullptr) - 24 - 12;
  lv_obj_t* r = lv_btn_create(list);
  lv_obj_set_size(r, rw, sub ? 40 : 30);
  styleButton(r);
  lv_obj_set_style_pad_ver(r, 2, LV_PART_MAIN);
  lv_obj_set_style_pad_hor(r, 4, LV_PART_MAIN);
  lv_obj_set_style_bg_color(r, lv_color_hex(sel ? COLOR_STATUS_OK : COLOR_CONTROL), LV_PART_MAIN);
  lv_obj_set_style_text_color(r, lv_color_hex(sel ? COLOR_ON_STATUS_OK : COLOR_TEXT), LV_PART_MAIN);
  lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, (void*)(intptr_t)ud);
  lv_obj_t* l = lv_label_create(r);
  lv_label_set_text(l, text);
  lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
  lv_obj_set_width(l, rw - 16);
  lv_obj_set_style_text_font(l, &g_font_14, LV_PART_MAIN);
  lv_obj_align(l, sub ? LV_ALIGN_TOP_LEFT : LV_ALIGN_LEFT_MID, 6, sub ? 1 : 0);
  if (sub) {
    lv_obj_t* s = lv_label_create(r);
    lv_label_set_text(s, sub);
    lv_obj_set_style_text_font(s, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s, lv_color_hex(sel ? COLOR_ON_STATUS_OK : COLOR_SUB), LV_PART_MAIN);
    lv_obj_align(s, LV_ALIGN_BOTTOM_LEFT, 6, -1);
  }
  return r;
}

// ---- step 3: time and zone ----
static bool apexClockValid() {
  return the_mesh.getRTCClock()->getCurrentTime() > ClockFloorRTC::MIN_VALID_EPOCH + 86400;
}
static void apexWzZoneCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax_wz_zone = (int)(intptr_t)lv_event_get_user_data(e);
  touchPrefsSetTimezone((uint8_t)s_ax_wz_zone);
  applyTimeOffsetNow();
  setupShowStep(3);
}
static void apexWzTimeNextCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_ax_wz_zone < 0) {   // 0.4.1: an explicit choice, no silent default
    if (g_lv.task) g_lv.task->showAlert("Tap your time zone first", 1600);
    return;
  }
  if (s_ax_wz_time_ta && lv_obj_is_valid(s_ax_wz_time_ta)) {
    kbMirrorSyncToReal();
    int Y = 0, Mo = 0, D = 0, h = 0, mi = 0;
    const char* t = lv_textarea_get_text(s_ax_wz_time_ta);
    if (t && t[0]) {
      if (sscanf(t, "%d-%d-%d %d:%d", &Y, &Mo, &D, &h, &mi) != 5 || Y < 2024 || Y > 2099 || Mo < 1 || Mo > 12 || D < 1 || D > 31 || h > 23 || mi > 59) {
        if (g_lv.task) g_lv.task->showAlert("Use YYYY-MM-DD HH:MM", 1600);
        return;
      }
      struct tm v = {}; v.tm_year = Y - 1900; v.tm_mon = Mo - 1; v.tm_mday = D; v.tm_hour = h; v.tm_min = mi; v.tm_isdst = -1;
      const time_t tt = mktime(&v);
      if (tt > (time_t)ClockFloorRTC::MIN_VALID_EPOCH) {
        the_mesh.getRTCClock()->setCurrentTime((uint32_t)tt);
        apexNoteTimeSource(APEX_TS_MANUAL, millis());
      }
    }
  }
  apexTzSetConfirmed(true);
  if (s_ax_wz_time_only) {   // came here from Skip: the zone was all that was left
    s_ax_wz_time_only = false;
    touchPrefsSetSetupDone(true);
    setupWizardClose();
    if (g_lv.task) g_lv.task->showAlert("You can run setup later in Settings \xE2\x86\x92 Device", 2200);
    return;
  }
  s_ax_wz_sub = 0;
  setupShowStep(4);
}

// 0.4.1 field bug 3: "Skip" on the welcome page skipped the time zone too, and the clock
// stayed on UTC. Skip now leaves out everything but the zone.
static bool apexWzSkipToTime() {
  if (!apexTzNeedsChoice()) return false;
  s_ax_wz_time_only = true;
  setupShowStep(3);
  if (g_lv.task) g_lv.task->showAlert("Pick your time zone, then you're done", 1800);
  return true;
}

static void apexWzTimeStep(lv_coord_t sw, lv_coord_t btn_y) {
  int y = setupHeader("Time and zone", "Your clock and chat times use this zone. Daylight saving switches by itself.", "Step 3 of 5");
  // Suggested from GPS, else the current one.
  int sugg = -1;
  {
    double la = 0, lo = 0;
    if (g_lv.task && g_lv.task->getGpsFix()) { la = g_lv.task->getNodeLat(); lo = g_lv.task->getNodeLon(); }
#if defined(WADA_WEB)
    else { la = s_map_center_lat; lo = s_map_center_lon; }   // the simulator has no GPS: its demo position
#endif
    bool exact = false;
    const uint8_t z = (la || lo) ? ApexTime::suggest(la, lo, &exact) : 0;
    if (exact) sugg = z;
  }
  // 0.4.1: nothing is picked until the user taps a zone (no silent default; Next asks for one).
  const int cur = s_ax_wz_zone;
  const bool need_time = !apexClockValid();
  const lv_coord_t list_h = btn_y - (y + 4) - (need_time ? 44 : 22);
  s_ax_wz_list = apexWzList(y + 4, list_h);
  lv_obj_t* cur_row = nullptr;
  if (sugg >= 0) {
    char t[64]; snprintf(t, sizeof t, "%s  (from GPS)", TimeZones::label(sugg));
    lv_obj_t* r = apexWzRow(s_ax_wz_list, t, nullptr, cur == sugg, apexWzZoneCb, sugg);
    if (cur == sugg) cur_row = r;
  }
  for (int i = 0; i < TimeZones::COUNT; ++i) {
    const int id = TimeZones::idAt(i);
    if (id == TimeZones::CUSTOM || id == sugg) continue;
    lv_obj_t* r = apexWzRow(s_ax_wz_list, TimeZones::label(id), nullptr, id == cur, apexWzZoneCb, id);
    if (id == cur) cur_row = r;
  }
  if (cur_row) lv_obj_scroll_to_view(cur_row, LV_ANIM_OFF);
  lv_obj_t* now = lv_label_create(s_setup_root);
  lv_obj_set_style_text_font(now, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(now, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  lv_obj_set_pos(now, 12, y + 4 + list_h + 3);
  if (need_time) {
    lv_label_set_text(now, "No Wi-Fi or GPS time yet. Set it:");
    s_ax_wz_time_ta = lv_textarea_create(s_setup_root);
    lv_obj_set_size(s_ax_wz_time_ta, 150, 30);
    lv_obj_set_pos(s_ax_wz_time_ta, sw - 12 - 150, y + 4 + list_h + 2);
    lv_textarea_set_one_line(s_ax_wz_time_ta, true);
    taSetPlaceholder(s_ax_wz_time_ta, "2026-12-13 23:25");
    lv_textarea_set_max_length(s_ax_wz_time_ta, 16);
    attachSettingsTaEvents(s_ax_wz_time_ta);
  } else {
    s_ax_wz_time_ta = nullptr;
    const time_t t = (time_t)the_mesh.getRTCClock()->getCurrentTime();
    struct tm l; localtime_r(&t, &l);
    char b[64]; strftime(b, sizeof b, "Now: %a %d %b %H:%M %Z", &l);
    lv_label_set_text(now, b);
  }
  setupBtn("Back", [](lv_event_t* e) { if (lv_event_get_code(e) == LV_EVENT_CLICKED) setupShowStep(2); }, false, 12, btn_y, 72);
  setupBtn("Next", apexWzTimeNextCb, true, sw - 12 - 120, btn_y, 120);
}

// ---- step 4: offline maps, then (0.4.7) channels in your area ----
static void apexWzAfterChannels() { if (s_setup_root) setupShowStep(kApexSetupLast); }
static void apexWzChannels() { apexChDiscoverOpen(true, apexWzAfterChannels); }
static void apexWzLaterCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexWzChannels();
}
static void apexWzScanCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  g_set_modal.wifi_ssid_ta = s_ax_wz_ssid;   // the scan list writes the picked network here
  g_set_modal.wifi_pwd_ta = s_ax_wz_pwd;
  wifiScanStartCb(e);
}
static void apexWzConnectCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  kbMirrorSyncToReal();
  const char* ssid = s_ax_wz_ssid ? lv_textarea_get_text(s_ax_wz_ssid) : "";
  const char* pwd = s_ax_wz_pwd ? lv_textarea_get_text(s_ax_wz_pwd) : "";
  if (!ssid || !ssid[0]) { if (g_lv.task) g_lv.task->showAlert("Pick or type a network", 1400); return; }
#if APEX_HW
  const int idx = touchPrefsSaveWifiNet(ssid, pwd, true);
  snprintf(s_cfg_apex.map_ssid, sizeof s_cfg_apex.map_ssid, "%s", ssid);
  apexCfgSave();
  if (!wifiConfigGetRadioEnabled()) { if (!wifiPrepareEnable()) return; wifiRadioSwitch(true); }
  if (idx >= 0) touchPrefsConnectWifiNet(idx);
#endif
  if (s_ax_wz_status) lv_label_set_text(s_ax_wz_status, "Connecting...");
}
static void apexWzNextCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_ax_wz_sub == 0) {
#if APEX_HW
    if (WiFi.status() != WL_CONNECTED) { if (g_lv.task) g_lv.task->showAlert("Not connected yet (or tap Later)", 1600); return; }
#endif
    s_ax_wz_sub = 1;
    s_ax_wz_region = -1;
    if (!s_ax_cat_n) apexCatalogRequest();
    setupShowStep(4);
    return;
  }
  if (s_ax_wz_region >= 0 && s_ax_wz_region < s_ax_cat_n) {
    char m[260];
    if (!apexCheckFits(s_ax_cat[s_ax_wz_region], m, sizeof m)) { showConfirm(m, nullptr, nullptr); return; }
    apexQueueRegion(s_ax_cat[s_ax_wz_region]);
    if (g_lv.task) g_lv.task->showAlert("Downloading in the background", 1800);
  }
  apexWzChannels();
}
static void apexWzRegionCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax_wz_region = (int)(intptr_t)lv_event_get_user_data(e);
  setupShowStep(4);
}
static void apexWzBackCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_ax_wz_sub == 1) { s_ax_wz_sub = 0; setupShowStep(4); return; }
  setupShowStep(3);
}

static void apexWzMapsStep(lv_coord_t sw, lv_coord_t btn_y) {
#if !APEX_WIFI_MAP_DL
  // 0.4.8.1: maps go on from a computer only (no Wi-Fi download on the T-Deck for now).
  {
    int y = setupHeader("Offline maps", "Maps go on from your computer: see the installer, Step 5.", "Step 4 of 5");
    lv_obj_t* t = lv_label_create(s_setup_root);
    lv_obj_set_width(t, sw - 24);
    lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(t, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(t, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
    lv_obj_set_pos(t, 12, y + 4);
    lv_label_set_text(t, "On a computer, open the APEX installer page, Step 5: pick your states and click "
                         "\"Put maps on my SD card\". Then switch the T-Deck off, put the card back and open Map.");
    setupBtn("Back", apexWzBackCb, false, 12, btn_y, 72);
    setupBtn("Next", apexWzLaterCb, true, 12 + 72 + 8, btn_y, sw - 12 - (12 + 72 + 8));   // covers Later's old spot too
    return;
  }
#endif
  if (s_ax_wz_sub == 0) {
    if (apexSdEnsureMounted() && !s_sd4.valid) apexSd4Request();   // 0.4.8: the card, mounted before we say "No SD card"
    int y = setupHeader("Offline maps", "Maps work offline. Get one on Wi-Fi or copy it from a computer.", "Step 4 of 5");
    s_ax_wz_ssid = lv_textarea_create(s_setup_root);
    lv_obj_set_size(s_ax_wz_ssid, sw - 24 - 78, 34);
    lv_obj_set_pos(s_ax_wz_ssid, 12, y + 4);
    lv_textarea_set_one_line(s_ax_wz_ssid, true);
    taSetPlaceholder(s_ax_wz_ssid, "Wi-Fi network");
    lv_textarea_set_max_length(s_ax_wz_ssid, 32);
    if (s_cfg_apex.map_ssid[0]) lv_textarea_set_text(s_ax_wz_ssid, s_cfg_apex.map_ssid);
    attachSettingsTaEvents(s_ax_wz_ssid);
    setupBtn("Scan", apexWzScanCb, false, sw - 12 - 72, y + 2, 72);
    s_ax_wz_pwd = lv_textarea_create(s_setup_root);
    lv_obj_set_size(s_ax_wz_pwd, sw - 24 - 78, 34);
    lv_obj_set_pos(s_ax_wz_pwd, 12, y + 44);
    lv_textarea_set_one_line(s_ax_wz_pwd, true);
    lv_textarea_set_password_mode(s_ax_wz_pwd, true);
    taSetPlaceholder(s_ax_wz_pwd, "Password");
    lv_textarea_set_max_length(s_ax_wz_pwd, 63);
    attachSettingsTaEvents(s_ax_wz_pwd);
    setupBtn("Join", apexWzConnectCb, false, sw - 12 - 72, y + 42, 72);
    s_ax_wz_status = lv_label_create(s_setup_root);
    lv_obj_set_style_text_font(s_ax_wz_status, &g_font_12, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ax_wz_status, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
    lv_obj_set_pos(s_ax_wz_status, 12, y + 84);
#if APEX_HW
    lv_label_set_text(s_ax_wz_status, WiFi.status() == WL_CONNECTED ? "Connected." : "Not connected.");
#else
    lv_label_set_text(s_ax_wz_status, "Connected.");
#endif
#if APEX_SHOW_USB_DRIVE && (defined(APEX_USB_DRIVE) || defined(WADA_WEB))
    lv_obj_set_height(setupBtn(LV_SYMBOL_USB " From computer", apexUsbStartCb, false, sw - 12 - 150, y + 80, 150), 26);   // 0.4.7: USB drive mode
#endif
    setupBtn("Back", apexWzBackCb, false, 12, btn_y, 72);
    setupBtn("Later", apexWzLaterCb, false, 12 + 72 + 8, btn_y, 80);
    setupBtn("Next", apexWzNextCb, true, sw - 12 - 100, btn_y, 100);
    return;
  }
  // Region choice: what is around me first, with its size against the free space.
  int y = setupHeader("Choose an area", nullptr, "Step 4 of 5");
  char fre[16]; apexFmtBytes(fre, sizeof fre, apexSdFree());
  lv_obj_t* info = lv_label_create(s_setup_root);
  lv_obj_set_style_text_font(info, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(info, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  lv_obj_set_pos(info, 12, y);
  char ib[96];
  if (!s_sd4.present) snprintf(ib, sizeof ib, "No SD card: put one in, or tap Later.");
  else if (s_ax4_cat_wait && !s_ax_cat_done) {
    if (s_ax_cat_bytes) snprintf(ib, sizeof ib, "Asking the map server... %lu KB", (unsigned long)(s_ax_cat_bytes / 1024));
    else snprintf(ib, sizeof ib, "Asking the map server...");
  }
  else if (!s_ax_cat_n) snprintf(ib, sizeof ib, s_cfg_apex.map_srv[0] ? "The map server did not answer. Tap Back, then Next to try again, or Later." : "No map server set: Settings > APEX > Offline maps.");
  else snprintf(ib, sizeof ib, "Free on the card: %s. Larger areas take longer.", fre);
  lv_label_set_text(info, ib);
  s_ax_wz_list = apexWzList(y + 18, btn_y - (y + 18) - 6);
  double la = s_map_center_lat, lo = s_map_center_lon;
  if (g_lv.task && g_lv.task->getGpsFix()) { la = g_lv.task->getNodeLat(); lo = g_lv.task->getNodeLon(); }
  // 0.4.8: kAxCatMax is 512 now: both lists in PSRAM (not the small UI stack, not internal RAM).
  static int* idx = nullptr;
  static bool* shown = nullptr;
  if (!idx) idx = (int*)psAlloc(sizeof(int) * kAxCatMax);
  if (!shown) shown = (bool*)psAlloc(sizeof(bool) * kAxCatMax);
  // (no memory for the lists: no rows, but the buttons below are still built: never a dead end)
  // 0.4.8: at most kWzRows rows (the full catalog is 142+ areas: hundreds of objects for one step).
  // Around me first, then states (the usual first download), the country, cities, counties.
  // Every area is still in Map > Download maps, by level.
  static const int kWzRows = 80;
  int k = 0;
  if (idx && shown) {
    k = (la || lo) ? apex::aroundMe(s_ax_cat, s_ax_cat_n, la, lo, idx, kAxCatMax) : 0;
    if (k > kWzRows) k = kWzRows;
    memset(shown, 0, sizeof(bool) * kAxCatMax);
    for (int c = 0; c < k; ++c) shown[idx[c]] = true;
    static const int kOrder[] = {apex::kLevelState, apex::kLevelCountry, apex::kLevelCity, apex::kLevelCounty};
    for (int lv : kOrder)
      for (int i = 0; i < s_ax_cat_n && k < kWzRows; ++i)
        if (!shown[i] && s_ax_cat[i].level == lv) { idx[k++] = i; shown[i] = true; }
  }
  for (int c = 0; c < k; ++c) {
    const apex::Region& r = s_ax_cat[idx[c]];
    const uint64_t need = apex::regionOnCard(r.bytes, s_sd4.cluster);
    char sz[16]; apexFmtBytes(sz, sizeof sz, need);
    char sub[64];
    snprintf(sub, sizeof sub, "%s  z%u-%u  %s%s", apex::levelName(r.level), r.zmin, r.zmax, sz,
             apex::fits(need, apexSdFree(), s_sd4.total) ? "" : "  too big");
    apexWzRow(s_ax_wz_list, r.name, sub, idx[c] == s_ax_wz_region, apexWzRegionCb, idx[c]);
  }
  setupBtn("Back", apexWzBackCb, false, 12, btn_y, 72);
  setupBtn("Later", apexWzLaterCb, false, 12 + 72 + 8, btn_y, 80);
  setupBtn(s_ax_wz_region >= 0 ? "Download" : "Skip", apexWzNextCb, true, sw - 12 - 110, btn_y, 110);
}

static bool apexSetupStep(int step, lv_coord_t sw, lv_coord_t sh, lv_coord_t btn_y) {
  (void)sh;
  s_ax_wz_list = nullptr; s_ax_wz_ssid = nullptr; s_ax_wz_pwd = nullptr; s_ax_wz_time_ta = nullptr; s_ax_wz_status = nullptr;
  if (step == 3) { apexWzTimeStep(sw, btn_y); return true; }
  if (step == 4) { apexWzMapsStep(sw, btn_y); return true; }
  return false;
}

// ======================================================================
// Simulator (screenshots): APEX_SIM_PAGE = storage4 | maps4 | picker | wizard-time |
// wizard-maps | wizard-area | map-max | map-missing | screensaver
// ======================================================================
#if defined(WADA_WEB)
void wadaHostLocationFix(double lat, double lon, double accuracy_m, double alt_m, double speed_mps, double heading_deg, double epoch_s);
static void ssaverSetEnabled(bool on);   // UITask.cpp
static void apexSim4Seed() {
  if (getenv("APEX_SIM_NO_SAVER")) ssaverSetEnabled(false);   // long picture waits: no screensaver
  static bool done = false;
  if (done) return;
  done = true;
  if (!s_ax_cat) s_ax_cat = (apex::Region*)psAlloc(sizeof(apex::Region) * kAxCatMax);
  static const char* cat[] = {
    "fl-fort-lauderdale-city|city|Fort Lauderdale, FL (15 mi)|-80.39,25.904,-79.904,26.339|8|17|45210|131000000|2026-12-14",
    "fl-miami-city|city|Miami, FL (15 mi)|-80.437,25.556,-79.955,25.991|8|17|41583|122300000|2026-12-14",
    "fl-boca-raton-city|city|Boca Raton, FL (15 mi)|-80.34,26.152,-79.854,26.586|8|17|38120|108400000|2026-12-14",
    "fl-broward-county|county|Broward County, FL|-80.88,25.957,-80.031,26.335|8|16|16256|68600000|2026-12-14",
    "fl-miami-dade-county|county|Miami-Dade County, FL|-80.874,25.137,-80.118,25.979|8|16|28917|121900000|2026-12-14",
    "fl-palm-beach-county|county|Palm Beach County, FL|-80.886,26.32,-80.031,26.971|8|16|29111|122700000|2026-12-14",
    "florida-state|state|Florida (state)|-87.64,24.39,-79.97,31.0|5|13|15740|173700000|2026-12-14",
    "usa-country|country|USA (country overview)|-124.85,24.4,-66.88,49.4|3|10|20591|182900000|2026-12-14",
  };
  int n = 0;
  for (const char* l : cat) if (apex::parseRegion(l, s_ax_cat[n])) ++n;
  // 0.4.8 (B22): APEX_SIM_CATALOG=<file>: the real catalog.txt through the same block reader as the
  // device (test/fixtures/apex/catalog-2026-12-17.txt, or a bigger synthetic one).
  if (const char* cf = getenv("APEX_SIM_CATALOG")) {
    if (FILE* f = fopen(cf, "rb")) {
      apex::CatalogReader rd; rd.begin(s_ax_cat, kAxCatMax);
      char b[700]; size_t got;
      while ((got = fread(b, 1, sizeof b, f)) > 0) rd.feed(b, got);
      fclose(f); rd.finish();
      n = rd.n; s_ax_cat_dropped = rd.dropped;
      printf("[apex-maps] sim catalog %s: %d regions, %d over the limit, %d bad\n", cf, rd.n, rd.dropped, rd.bad);
    }
  }
  s_ax_cat_n = n;
  s_ax_cat_done = true;
  apex::parseRegion(cat[6], s_ax_inst[0]); s_ax_inst_size[0] = 173746089ull;
  apex::parseRegion(cat[3], s_ax_inst[1]); s_ax_inst_size[1] = 68570112ull;
  s_ax_inst_n = 2;
  ApexSd4& sd = s_sd4;
  sd.present = true; sd.valid = true;
  const char* pg = getenv("APEX_SIM_PAGE");
  if (pg && !strcmp(pg, "storage4")) {   // a card that held a Raspberry Pi system
    sd.card = 15931539456ull; sd.total = 528482304ull; sd.used = 250000000ull; sd.free = 278482304ull; sd.cluster = 4096; sd.fs_type = 3;
    sd.layout.scheme = apex::sdlayout::kMbr; sd.layout.nparts = 2; sd.layout.mounted = 0;
    sd.layout.parts[0].type = 0x0C; sd.layout.parts[0].sectors = 1048576; sd.layout.parts[0].fs = apex::sdlayout::kFat32;
    sd.layout.parts[1].type = 0x83; sd.layout.parts[1].sectors = 30064640;
    sd.layout_read = true;
    s_ax_inst_n = 0;
  } else {
    sd.card = 15931539456ull; sd.total = 15923150848ull; sd.used = 1490000000ull; sd.free = 14433150848ull; sd.cluster = 32768; sd.fs_type = 3;
  }
  sd.maps_bytes = s_ax_inst_n ? 173746089ull + 68570112ull : 0;
  sd.hist_files = 14; sd.hist_bytes = 2300000;
  if (const char* sdc = getenv("APEX_SIM_SD")) {   // 0.4.8 robot conditions: none | empty | florida
    if (!strcmp(sdc, "none")) { sd = ApexSd4{}; sd.valid = true; sd.present = false; s_ax_inst_n = 0; }
    else if (!strcmp(sdc, "empty")) { s_ax_inst_n = 0; sd.maps_bytes = 0; sd.hist_files = 0; sd.hist_bytes = 0; }
    // 0.4.8.1 robot conditions: a damaged pack the scan skipped (named in Storage), and a half-written
    // download still queued from an older version (never resumed: Wi-Fi downloads are off).
    else if (!strcmp(sdc, "damaged")) { s_ax_inst_bad = 1; snprintf(s_ax_inst_bad_names[0], sizeof s_ax_inst_bad_names[0], "florida-state"); }
    else if (!strcmp(sdc, "halfdl")) {
      s_c4.nq = 1; s_c4.q[0] = s_ax_cat[0]; s_c4.dl_paused = false;
      s_dl.state = AXD_IDLE; s_dl.total = s_c4.q[0].bytes; s_dl.have = s_c4.q[0].bytes * 74 / 100;
      s_ax_inst_bad = 1; snprintf(s_ax_inst_bad_names[0], sizeof s_ax_inst_bad_names[0], "%s", s_c4.q[0].id);
    }
  }
  if (getenv("APEX_SIM_LISTING")) {   // listing pictures: today's packs (Florida z14 + Miami-Dade) on a 32 GB card
    static const char* fl = "florida-state|state|Florida (state)|-87.635,24.399,-79.974,31.001|5|14|57867|545658738|2026-12-16";
    static const char* md = "fl-miami-dade-county|county|Miami-Dade County, FL|-80.873,25.137,-80.063,25.979|8|16|28917|119055376|2026-12-14";
    apex::parseRegion(fl, s_ax_cat[6]);
    apex::parseRegion(fl, s_ax_inst[0]); s_ax_inst_size[0] = 545658738ull;
    apex::parseRegion(md, s_ax_inst[1]); s_ax_inst_size[1] = 119055376ull;
    s_ax_inst_n = 2;
    sd.card = 31914983424ull; sd.total = 31902400512ull; sd.cluster = 32768; sd.fs_type = 3;
    sd.maps_bytes = 545658738ull + 119055376ull;
    sd.used = sd.maps_bytes + sd.hist_bytes + 4000000ull; sd.free = sd.total - sd.used;
  }
  if (pg && (!strcmp(pg, "maps4") || !strcmp(pg, "map-dl"))) {   // a download in progress
    s_c4.nq = 2; s_c4.q[0] = s_ax_cat[0]; s_c4.q[1] = s_ax_cat[1];
    s_dl.state = AXD_RUN; s_dl.total = s_c4.q[0].bytes; s_dl.have = 59400000ull; s_dl.run_start_have = 0;
    s_dl.run_start_ms = millis() > 52000 ? millis() - 52000 : 1;
    snprintf(s_dl.msg, sizeof s_dl.msg, "downloading");
  }
  if (pg && !strcmp(pg, "map-dl-err")) {   // 0.4.4: an error on screen: countdown + Retry now
    s_c4.nq = 1; s_c4.q[0] = s_ax_cat[0];
    s_dl.state = AXD_IDLE; s_dl.total = s_c4.q[0].bytes; s_dl.have = 123000000ull;
    s_dl.fail = apexsd::kWriteErr; s_dl.fails = 1; s_dl.next_try_ms = millis() + 15000;
    snprintf(s_dl.msg, sizeof s_dl.msg, "%s", apexsd::message(apexsd::kWriteErr));
  }
  if (pg && !strcmp(pg, "sdlog")) {   // 0.4.4: a few logged events
    apexsdlog::Event e{};
    const uint32_t now = (uint32_t)time(nullptr);
    e = {}; e.epoch = now - 340; snprintf(e.call, sizeof e.call, "disk_write"); e.ret = 1; e.lba = 251904; e.req = 16; e.busy_ms = 612; e.status = 0; e.retry = 1; e.sd_khz = 4000; apexSdLogPush(e);
    e = {}; e.epoch = now - 339; snprintf(e.call, sizeof e.call, "dw ok"); e.lba = 251904; e.req = 16; e.retry = 1; e.sd_khz = 4000; apexSdLogPush(e);
    e = {}; e.epoch = now - 120; snprintf(e.call, sizeof e.call, "File.write"); e.err = 5; e.req = 8192; e.put = 0; e.off_kb = 120112; e.retry = 0; e.heap_kb = 61; e.sd_khz = 4000; apexSdLogPush(e);
    e = {}; e.epoch = now - 119; snprintf(e.call, sizeof e.call, "truncate"); e.req = 4096; e.off_kb = 120104; e.retry = 1; apexSdLogPush(e);
  }
  snprintf(s_cfg_apex.map_srv, sizeof s_cfg_apex.map_srv, "192.168.x.x:8097");
  snprintf(s_cfg_apex.map_ssid, sizeof s_cfg_apex.map_ssid, "HomeWiFi");
  if (getenv("APEX_SIM_PLAIN_BG")) {   // installer and listing pictures: US Eastern clock, the US/Canada radio preset
    touchPrefsSetTimezone(3); applyTimeOffsetNow();
    NodePrefs* np = the_mesh.getNodePrefs();
    for (unsigned i = 0; np && i < k_mesh_radio_preset_count; ++i) {
      const MeshRadioPreset& p = k_mesh_radio_presets[i];
      if (strcmp(p.label, "US/Canada")) continue;
      np->freq = p.freq_mhz; np->bw = p.bw_khz; np->sf = p.sf; np->cr = p.cr;
      np->tx_power_dbm = meshPresetTxDbm(p); np->airtime_factor = meshPresetAirtimeFactor(p.airtime_limit_pct);
      rememberMeshRadioPreset(p.label);
    }
  }
  double la, lo;   // APEX_SIM_AT=lat,lon: where the pictures' node is (default: the demo's own)
  if (apexSimAt(la, lo, false) && g_lv.task) {
    g_lv.task->setPosition(la, lo);
    if (getenv("WADA_GPS")) {   // and a live GPS fix there
      if (NodePrefs* np = the_mesh.getNodePrefs()) np->gps_enabled = 1;
      wadaHostLocationFix(la, lo, 4.0, 30.0, 0.0, 60.0, 0);
    }
  }
}
static void apexSim4Tick() {
  static uint32_t t0 = millis();
  static bool opened = false;
  const char* pg = getenv("APEX_SIM_PAGE");
  if (!pg) {   // 0.4.8: the robot runs without a page: the same sample data, no page opened
    static bool seeded = false;
    if (!seeded && getenv("APEX_ROBOT") && millis() - t0 > 4200) { seeded = true; apexSim4Seed(); }
    return;
  }
  if (s_dl.state == AXD_RUN && s_dl.total && s_dl.have < s_dl.total) s_dl.have += 1100000;   // the demo download moves
  if (opened || millis() - t0 < 4200) return;
  opened = true;
  apexSim4Seed();
  if (apexSim41Open(pg)) return;
  if (apexV045SimOpen(pg)) return;
  if (apexV046SimOpen(pg)) return;
  if (apexV047SimOpen(pg)) return;
  if (apexChSimOpen(pg)) return;
#if defined(WADA_WEB)
  if (apexUsbSimOpen(pg)) return;
#endif
  if (!strcmp(pg, "storage4")) { closeAppDrawer(); openSettingsCategory(CAT_APEX_STORAGE); }
  else if (!strcmp(pg, "maps4") || !strcmp(pg, "map-dl-err")) { closeAppDrawer(); openSettingsCategory(CAT_APEX_MAPS); }
  else if (!strcmp(pg, "sdlog")) {
    closeAppDrawer(); openSettingsCategory(CAT_APEX_STORAGE); apexSdLogOpen();
  }
  else if (!strncmp(pg, "picker-", 7)) { closeAppDrawer(); openSettingsCategory(CAT_APEX_MAPS); apexPickerOpen(atoi(pg + 7)); }   // 0.4.8: picker-0..3 = a level
  else if (!strcmp(pg, "picker")) { closeAppDrawer(); openSettingsCategory(CAT_APEX_MAPS); s_map_center_lat = 26.12; s_map_center_lon = -80.14; apexPickerOpen(-1); }
  else if (!strcmp(pg, "clock")) { closeAppDrawer(); openSettingsCategory(CAT_CLOCK); }
#if CAP_SCREENSAVER
  else if (!strcmp(pg, "screensaver")) { closeAppDrawer(); ssaverRequestPreview(); }
#endif
  else if (!strncmp(pg, "wizard-", 7)) {
    closeAppDrawer();
    s_map_center_lat = 26.12; s_map_center_lon = -80.14;
    setupWizardOpen();
    // Installer pictures: real sample data (US/Canada radio preset, US Eastern, HomeWiFi).
    for (int i = 0; i < (int)k_mesh_radio_preset_count; ++i)
      if (!strcmp(k_mesh_radio_presets[i].label, "US/Canada")) s_setup_region_sel = i;
    s_ax_wz_zone = 3;   // TimeZones: US Eastern
    touchPrefsSetTimezone(3); applyTimeOffsetNow();
    if (!strcmp(pg, "wizard-time")) setupShowStep(3);
    else if (!strncmp(pg, "wizard-s", 8)) {   // installer page pictures
      s_ax_wz_sub = 0;
      setupShowStep(atoi(pg + 8));
      if (s_ax_wz_pwd && lv_obj_is_valid(s_ax_wz_pwd)) {   // shows as dots only
        lv_textarea_set_password_show_time(s_ax_wz_pwd, 0);
        lv_textarea_set_text(s_ax_wz_pwd, "example-pass");
      }
    }
    else if (!strcmp(pg, "wizard-maps")) { s_ax_wz_sub = 0; setupShowStep(4); }
    else if (!strcmp(pg, "wizard-channels")) { s_ax_wz_sub = 0; setupShowStep(4); apexWzChannels(); }
    else { s_ax_wz_sub = 1; s_ax_wz_region = 0; setupShowStep(4); }
  } else if (!strncmp(pg, "map-", 4)) {
    s_ax_sim_maxz = 16;
    closeAppDrawer();
    if (const char* ts = getenv("APEX_SIM_TILES")) touchPrefsSetTileServer(ts);
    if (!strcmp(pg, "map-max")) { openMapAtCoords(25.7740, -80.1910); s_map_zoom = 17; }
    else if (!strcmp(pg, "map-missing")) { openMapAtCoords(25.79, -80.332); s_map_zoom = 15; }
    else if (!strcmp(pg, "map-dl")) { openMapAtCoords(25.7740, -80.1910); s_map_zoom = 15; }
    else if (!strcmp(pg, "map-none")) { s_ax_sim_maxz = 0; s_ax_inst_n = 0; openMapAtCoords(25.7740, -80.1910); }
    s_map_location_valid = false;
    freeMapTiles(); renderMapTiles(); renderMapMarkers(); refreshMapInfoLabel();
  }
}
#endif

// ======================================================================
// Tick + init
// ======================================================================
// ---------------------------------------------------------------------------------------------
// 0.4.8.1: SAFE MODE. After 2 crash restarts in a row (ApexBootGuard) the T-Deck starts with no map scan, no
// download and no Wi-Fi, and says so here, with the ways out.
static lv_obj_t* s_safe_scr = nullptr;
static lv_obj_t* s_safe_note = nullptr;
static void apexSafeModeClose() { if (s_safe_scr && lv_obj_is_valid(s_safe_scr)) lv_obj_del(s_safe_scr); s_safe_scr = nullptr; s_safe_note = nullptr; }
static void apexSafeNote(const char* t) { if (s_safe_note && lv_obj_is_valid(s_safe_note)) lv_label_set_text(s_safe_note, t); }
static void apexSafeSkipCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_ax_skip_sd = true;
  apexSafeModeClose();
  if (g_lv.task) g_lv.task->showAlert("Maps on the SD card are skipped until the next restart", 2500);
}
static void apexSafeClearCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int n = s_c4.nq;
  s_c4.nq = 0;
  s_c4.dl_paused = true;
  apexCfg4Save();
#if APEX_HW
  touchPrefsFlush(2000);   // written now: the next boot must not find the queue again
#endif
  char m[96]; snprintf(m, sizeof m, n ? "Cleared %d pending download%s. Half-downloaded files stay as .part (never opened)." : "No pending downloads.", n, n == 1 ? "" : "s");
  apexSafeNote(m);
}
static void apexSafeRestartCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexBootSafeModeLeave();
#if APEX_HW
  touchPrefsFlush(2000);
  ESP.restart();
#else
  apexSafeModeClose();
#endif
}
static void apexSafeContinueCb(lv_event_t* e) { if (lv_event_get_code(e) == LV_EVENT_CLICKED) apexSafeModeClose(); }
static void apexSafeBtn(lv_obj_t* parent, const char* text, lv_event_cb_t cb, bool main) {
  lv_obj_t* b = lv_btn_create(parent);
  lv_obj_set_width(b, LV_PCT(100));
  lv_obj_set_height(b, 30);
  lv_obj_set_style_bg_color(b, lv_color_hex(main ? 0x22d3ee : 0x16303f), LV_PART_MAIN);
  lv_obj_set_style_radius(b, 6, LV_PART_MAIN);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, text);
  lv_obj_set_style_text_font(l, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(l, lv_color_hex(main ? 0x03111a : 0xdbe7ee), LV_PART_MAIN);
  lv_obj_center(l);
}
static void apexSafeModeShow() {
  if (s_safe_scr) return;
  s_safe_scr = lv_obj_create(lv_layer_top());
  lv_obj_set_size(s_safe_scr, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(s_safe_scr, lv_color_hex(0x050b12), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(s_safe_scr, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_border_width(s_safe_scr, 0, LV_PART_MAIN);
  lv_obj_set_style_radius(s_safe_scr, 0, LV_PART_MAIN);
  lv_obj_set_style_pad_all(s_safe_scr, 8, LV_PART_MAIN);
  lv_obj_set_style_pad_row(s_safe_scr, 5, LV_PART_MAIN);
  lv_obj_set_flex_flow(s_safe_scr, LV_FLEX_FLOW_COLUMN);
  lv_obj_add_flag(s_safe_scr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_t* h = lv_label_create(s_safe_scr);
  lv_label_set_text(h, "Safe mode");
  lv_obj_set_style_text_font(h, &g_font_14, LV_PART_MAIN);
  lv_obj_set_style_text_color(h, lv_color_hex(0xfbbf24), LV_PART_MAIN);
  lv_obj_t* t = lv_label_create(s_safe_scr);
  lv_obj_set_width(t, LV_PCT(100));
  lv_label_set_long_mode(t, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(t, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(t, lv_color_hex(0xdbe7ee), LV_PART_MAIN);
  char b[300];
  const char* sm = apexBootLastSummary();
  snprintf(b, sizeof b, "The T-Deck crashed and restarted %u times in a row%s%s%s. To stop the loop it started without "
                        "maps, map downloads and Wi-Fi. Messages and the radio work.",
           (unsigned)apexBootCrashCount(), sm[0] ? " (" : "", sm, sm[0] ? ")" : "");
  lv_label_set_text(t, b);
  apexSafeBtn(s_safe_scr, "Skip the SD card this time", apexSafeSkipCb, true);
  apexSafeBtn(s_safe_scr, "Clear pending downloads", apexSafeClearCb, false);
#if !WADA_WEB
  if (s_crash_dump_size) apexSafeBtn(s_safe_scr, "Export crash report", crashDumpExportCb, false);
#else
  apexSafeBtn(s_safe_scr, "Export crash report", apexSafeContinueCb, false);
#endif
  apexSafeBtn(s_safe_scr, "Restart normally", apexSafeRestartCb, false);
  apexSafeBtn(s_safe_scr, "Continue in safe mode", apexSafeContinueCb, false);
  s_safe_note = lv_label_create(s_safe_scr);
  lv_obj_set_width(s_safe_note, LV_PCT(100));
  lv_label_set_long_mode(s_safe_note, LV_LABEL_LONG_WRAP);
  lv_obj_set_style_text_font(s_safe_note, &g_font_12, LV_PART_MAIN);
  lv_obj_set_style_text_color(s_safe_note, lv_color_hex(COLOR_SUB), LV_PART_MAIN);
  lv_label_set_text(s_safe_note, "Export crash report saves it to the SD card for the developers.");
#if !WADA_WEB
  Serial.println("[apex-boot] safe mode screen shown");
#else
  printf("[apex-boot] safe mode screen shown\n");
#endif
}

static void apexV04Tick() {
#if defined(WADA_WEB)
  apexSim4Tick();
#endif
  AX_PH("apex:download", apexDlTick());
  AX_PH("apex:gps-tz", apexV041Tick());   // 0.4.1: asks before setting a zone from GPS (replaces apexTzAutoTick's silent pick)
  {
    static uint8_t s_fail_shown = 0;
    if (s_dl.fail != s_fail_shown) { s_fail_shown = s_dl.fail; s_ax4_dl_rebuild = true; }   // Retry now row appears/goes
  }
  if (s_ax4_dl_lbl && lv_obj_is_valid(s_ax4_dl_lbl)) {
    char b[300]; apexDl4Text(b, sizeof b); lv_label_set_text(s_ax4_dl_lbl, b);
    if (s_ax4_dl_rebuild) { s_ax4_dl_rebuild = false; apexMapsPageRebuild(); }
  } else { s_ax4_dl_lbl = nullptr; s_ax4_dl_rebuild = false; }
  AX_PH("apex:cardtest", apexStorageTestTick());
  AX_PH("apex:v045", apexV045Tick());
  AX_PH("apex:v046", apexV046Tick());
  AX_PH("apex:gnss", apexV047Tick());
  AX_PH("apex:usb", apexUsbTick());
  AX_PH("apex:newmaps", apexUsbNewMapsTick());
  if (apexSdLogTakeDirty()) AX_PH("apex:sdlog-save", apexSdLogSave());   // NVS, never the card
  if (s_ax4_sd_lbl && lv_obj_is_valid(s_ax4_sd_lbl)) {
    char b[600]; apexSd4Text(b, sizeof b); lv_label_set_text(s_ax4_sd_lbl, b);
    if (s_ax4_sd_shown_gen != s_ax_inst_gen && apexSdWastes()) { s_ax4_sd_shown_gen = s_ax_inst_gen; openSettingsCategory(CAT_APEX_STORAGE); }
  } else s_ax4_sd_lbl = nullptr;
  if (s_ax4_time_lbl && lv_obj_is_valid(s_ax4_time_lbl)) { static uint32_t lt = 0; if (millis() - lt > 5000) { lt = millis(); apexTimeRefreshLabels(); } }
  else s_ax4_time_lbl = nullptr;
  // The installed list changed (download done, delete done): the open page shows it.
  if (s_ax4_page_gen != s_ax_inst_gen && s_ax4_srv_ta && lv_obj_is_valid(s_ax4_srv_ta) && !anyPopupOpen()) {
    s_ax4_page_gen = s_ax_inst_gen;
    apexMapsChanged();
    apexMapsPageRebuild();
  }
  // The catalog arrived while a level was asked for: open it (or refresh the wizard).
  // 0.4.8 (B22): never wait forever. 30 s without an answer: stop waiting and say what to do.
  if (s_ax4_cat_wait && !s_ax_cat_done && millis() - s_ax4_cat_t0 > 30000) {
    s_ax_cat_err = -5;
    s_ax_cat_done = true;   // (a late answer still fills the list; the next request starts clean)
  }
  if (s_ax4_cat_wait && s_ax_cat_done) {
    s_ax4_cat_wait = false;
    if (s_ax_cat_dropped && g_lv.task) {
      char m[96]; snprintf(m, sizeof m, "The server lists %d more areas than this T-Deck can show", (int)s_ax_cat_dropped);
      g_lv.task->showAlert(m, 2500);
    }
    if (s_setup_root && s_setup_step == 4) setupShowStep(4);
    else if (s_ax4_pick_level >= -1 && s_ax_cat_n && s_ax4_srv_ta && lv_obj_is_valid(s_ax4_srv_ta)) apexPickerOpen(s_ax4_pick_level);
    else if (!s_ax_cat_n && g_lv.task) {
      // 0.4.8: say why, and how to try again (the page's "Check server" row / the wizard's Next)
      char m[120];
      const int e = s_ax_cat_err;
      snprintf(m, sizeof m, "%s Tap Check server to try again.",
               e == -4 ? "Wi-Fi is not connected." : e == -5 ? "The map server did not answer in 30 s." :
               e == -6 ? "Not enough memory to ask the map server: restart the T-Deck." :
               e > 0 ? "The map server said no (HTTP error)." : "The map server did not answer.");
      showConfirm(m, "OK", nullptr);
    }
    apexMapsPageRebuild();
  }
  // The wizard's Wi-Fi line follows the connection.
#if APEX_HW
  if (s_setup_root && s_setup_step == 4 && s_ax_wz_sub == 0 && s_ax_wz_status && lv_obj_is_valid(s_ax_wz_status))
    lv_label_set_text(s_ax_wz_status, WiFi.status() == WL_CONNECTED ? "Connected. Tap Next." : "Not connected.");
#endif
  // Once, a few seconds after boot: the card, and the map source.
  // 0.4.8.1: in safe mode, the safe-mode screen instead (no card scan, no map source).
  static bool told = false;
  static uint32_t t0 = millis();
  if (!told && apexBootSafeMode() && millis() - t0 > 1500) { told = true; apexSafeModeShow(); }
  if (!told && millis() - t0 > 6000 && !s_setup_root && !anyPopupOpen()) {
    told = true;
    if (s_ax_skip_sd) return;
#if APEX_HW
    if (!apexSdEnsureMounted()) showConfirm(kApexNoCard4, "OK", nullptr);   // 0.4.8: mount, then judge
    else { apexMapUseSd4(); apexSd4Request(); }
#endif
  }
}

static void apexV04Init() {
  apexCfg4Load();
#if !APEX_WIFI_MAP_DL && !defined(WADA_WEB)
  // 0.4.8.1 (B25): a download queued by 0.4.7/0.4.8 (kept in internal flash) restarted at every boot. With Wi-Fi
  // downloads off it can never run: drop it, so nothing is left waiting for the day they come back.
  if (s_c4.nq) { Serial.printf("[apex-maps] dropped %u queued download(s) left by an older version\n", (unsigned)s_c4.nq); s_c4.nq = 0; apexCfg4Save(); }
#endif
  apexSdLogLoad();   // 0.4.4: the SD error log survives reboots
#if defined(APEX_TZ_DEFAULT_ID)
  // This build's zone (e.g. US Eastern), once: replaces the old European default on a device
  // updated from 0.3, and marks the zone as chosen so GPS does not second-guess it.
  // 0.4.1: also replaces UTC (the public build's "not chosen yet" zone, e.g. carried over in
  // settings restored from a public build), so this build never confirms UTC by accident.
  if (!apexTzConfirmed()) {
    const uint8_t z = touchPrefsGetTimezone();
    if (z == 0 || z == 2) touchPrefsSetTimezone((uint8_t)APEX_TZ_DEFAULT_ID);
    apexTzSetConfirmed(true);
  }
#endif
  char tz[64];
  touchPrefsBuildLocalTz(tz, sizeof tz);
  setenv("TZ", tz, 1);
  tzset();
  if (g_lv.dm.list_cont) refreshThreadLists();   // 0.4.8 (B17)
}
