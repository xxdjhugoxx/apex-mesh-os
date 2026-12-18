// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.3: the map tile worker (map speed). See ApexTileCache.h for the design.
// The loop task asks apexTwGet() for each visible tile: a ready tile is copied in (128 KB memcpy),
// a miss is queued and the worker (core 0, low priority) reads the pack and decodes the PNG into
// a PSRAM cache entry. A 50 ms LVGL timer re-runs the render when tiles are ready, so they appear
// as they come, over the old tiles (scaled), never over a blank map. After each render the tiles
// one zoom step in and out are queued too, so a zoom step finds them decoded.
// Card safety: the worker reads only under the tile backend lease (a remount, format or USB drive
// switch waits for it) and the pack lock (the pack list and its directory caches).
#include "../ApexTileCache.h"

#if APEX_EXTRAS && CAP_MAP_PMTILES && defined(MULTI_TRANSPORT_COMPANION)
#define APEX_TW 1
static constexpr int kTwEntries = 20;   // 20 x 128 KB = 2.5 MB of PSRAM
static apextc::Cache<kTwEntries>* s_tw = nullptr;
static portMUX_TYPE s_tw_mux = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t s_tw_task = nullptr;
static volatile bool s_tw_done = false;      // the worker finished a visible tile: render again
static volatile bool s_tw_busy = false;      // the worker holds the card (apexSdBusy)
static lv_timer_t* s_tw_timer = nullptr;
static uint32_t s_tw_last_render = 0;
static uint32_t s_tw_stats_hit = 0, s_tw_stats_miss = 0;

static constexpr size_t kTwBuf = 256u * 256u * sizeof(lv_color_t);

// Is the async path usable for the map as it is now?
static bool apexTwSource() {
  if (s_c4.fetch_browse || s_map_style != 0 || !s_tiles_from_sd || s_tile_fs != mapSdStorage()) return false;
  if (!mapSdStorageMounted() || mapSdReadBlocked()) return false;
#if defined(WADA_WEB)
  return true;                         // simulator: folder tiles (the same plumbing, threads and all)
#else
  if (!s_pmtiles_scanned) pmTilesScan();
  return s_pmtiles_count > 0;          // the device: the installed packs
#endif
}

// The worker's load: the pack (device) or the folder tile (simulator), PNG only.
static bool apexTwLoad(uint8_t z, int32_t x, int32_t y, uint8_t** data, size_t* len, bool* gray) {
#if defined(WADA_WEB)
  ApexPmLock pm_lock;
  bool rep = false;
  const bool ok = loadTileJpeg(z, x, y, data, len, &rep);
  *gray = ok && apexTileGray(z);
  return ok;
#else
  return apexPmFindEx(z, x, y, true, data, len, gray);
#endif
}

static void apexTwTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));
    for (;;) {
      int i; uint8_t z; int32_t x, y; uint32_t g; uint8_t* buf; bool vis;
      portENTER_CRITICAL(&s_tw_mux);
      i = s_tw ? s_tw->take() : -1;
      if (i >= 0) { const apextc::Entry& e = s_tw->e[i]; z = e.z; x = e.x; y = e.y; g = e.gen; buf = e.buf; vis = e.prio == apextc::kVisible; }
      portEXIT_CRITICAL(&s_tw_mux);
      if (i < 0) break;
      uint8_t* png = nullptr; size_t plen = 0; bool gray = false, found = false;
      {
        TileBackendWorkerLease lease;   // a mount change waits for this read
        s_tw_busy = true;
        found = apexTwLoad(z, x, y, &png, &plen, &gray);
        s_tw_busy = false;
      }
      if (found) {
        int w = 0, h = 0;
        const bool is_png = png && plen >= 4 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G';
        uint8_t* rgb = is_png ? decodePngToRgb565(png, plen, &w, &h, buf, kTwBuf) : nullptr;
        found = rgb == buf && w == 256 && h == 256;   // a JPEG or an odd size: the loop does it the old way
        if (found && gray) apexGrayPixels((lv_color_t*)buf, 256 * 256);
      }
      if (png) lvglPsramFree(png);
      portENTER_CRITICAL(&s_tw_mux);
      const bool fresh = s_tw->finish(i, g, found, gray);
      portEXIT_CRITICAL(&s_tw_mux);
      if (fresh && vis) s_tw_done = true;
      vTaskDelay(1);   // let the idle task run between tiles
    }
  }
}

// The follow-up render: tiles became ready while the map is on screen and still.
static void apexTwTimerCb(lv_timer_t*) {
  if (!s_tw_done) return;
  if (!s_map_canvas || getActiveTab() != MAP_TAB_INDEX || s_map_panning) return;
#if MAP_ZOOM_BACKDROP
  if (s_map_zoom_commit) return;       // a zoom step's render is coming anyway
#endif
  const uint32_t now = millis();
  if (now - s_tw_last_render < 120) return;   // batch a few tiles per render
  s_tw_done = false;
  s_tw_last_render = now;
  renderMapTiles();
}

static void apexTwStart() {
  if (s_tw) return;
  s_tw = new apextc::Cache<kTwEntries>();
  if (!s_tw) return;
  int bufs = 0;
  for (int i = 0; i < kTwEntries; ++i) {
    s_tw->e[i].buf = (uint8_t*)lvglPsramAlloc(kTwBuf);
    if (s_tw->e[i].buf) ++bufs;
  }
  (void)apexPmMutex();                 // made here, on the loop task, before the worker can ask
  if (!bufs || xTaskCreatePinnedToCore(apexTwTask, "apex_tiles", 6144, nullptr, 1, &s_tw_task, 0) != pdPASS) {
    s_tw_task = nullptr;
    return;                            // no worker: apexTwBeginRender says off, the old way runs
  }
  s_tw_timer = lv_timer_create(apexTwTimerCb, 50, nullptr);
  Serial.printf("[map] tile worker: %d x 128 KB cache\n", bufs);
}

// Start of renderMapTiles' pass 2: true = use the cache for this pass.
static bool apexTwBeginRender() {
  if (!apexTwSource()) return false;
  apexTwStart();
  if (!s_tw_task) return false;
  portENTER_CRITICAL(&s_tw_mux);
  s_tw->beginRender();
  portEXIT_CRITICAL(&s_tw_mux);
  return true;
}

// One visible tile: 1 = copied into dst (gray already applied), 0 = the worker is on it,
// -1 = no pack has it, -2 = do it the old way.
static int apexTwGet(uint8_t z, int32_t x, int32_t y, uint8_t* dst, size_t cap) {
  if (!s_tw || cap < kTwBuf) return -2;
  int idx = -1;
  portENTER_CRITICAL(&s_tw_mux);
  const int r = s_tw->request(z, x, y, apextc::kVisible, &idx);
  portEXIT_CRITICAL(&s_tw_mux);
  if (r == 1) {
    memcpy(dst, s_tw->e[idx].buf, kTwBuf);   // kReady: only the loop changes it, safe outside the lock
    ++s_tw_stats_hit;
  } else if (r == 0) {
    ++s_tw_stats_miss;
    if (s_tw_task) xTaskNotifyGive(s_tw_task);
  }
  return r;
}

// End of pass 2: queue the tiles a zoom step in / out will need.
static void apexTwAfterRender(uint8_t z, double cwx, double cwy, uint32_t levels) {
  if (!s_tw || !s_tw_task) return;
  uint8_t zmin = k_map_zoom_min, zmax = k_map_zoom_max;
  if (levels) { zmin = (uint8_t)__builtin_ctz(levels); zmax = (uint8_t)(31 - __builtin_clz(levels)); }
  apextc::Key keys[48];
  const int n = apextc::prefetchKeys(z, cwx, cwy, k_map_canvas_w, k_map_canvas_h, zmin, zmax, keys, 48);
  bool any = false;
  portENTER_CRITICAL(&s_tw_mux);
  for (int i = 0; i < n; ++i) if (s_tw->request(keys[i].z, keys[i].x, keys[i].y, apextc::kPrefetch, nullptr) == 0) any = true;
  portEXIT_CRITICAL(&s_tw_mux);
  if (any) xTaskNotifyGive(s_tw_task);
}

static void apexTwInvalidate() {
  if (!s_tw) return;
  portENTER_CRITICAL(&s_tw_mux);
  s_tw->invalidate();
  portEXIT_CRITICAL(&s_tw_mux);
}
static bool apexTwBusy() { return s_tw_busy; }
#else
static bool apexTwBeginRender() { return false; }
static int apexTwGet(uint8_t, int32_t, int32_t, uint8_t*, size_t) { return -2; }
static void apexTwAfterRender(uint8_t, double, double, uint32_t) {}
static void apexTwInvalidate() {}
static bool apexTwBusy() { return false; }
#endif
