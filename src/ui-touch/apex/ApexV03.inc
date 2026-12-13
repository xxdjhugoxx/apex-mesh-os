// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors.
//
// APEX Mesh OS 0.3 (MIT; the combined firmware is GPL-3.0 with wadamesh). Included once
// from UITask.cpp right after apex/ApexUi.inc. Settings pages under the "APEX" group:
//
//   - Storage: SD card present, file system (FAT32 / exFAT), size, free, maps, history;
//     a boot notice when there is no card.
//   - Offline maps: the APEX map server on the home LAN, home Wi-Fi, a region picker with
//     its size against the free SD space, and auto-sync: missing tiles download in the
//     background into /MAPS/osm/{z}/{x}/{y}.png (resumable, rate limited, pauses on low
//     battery, turns Wi-Fi back off if it was off). The map then reads the card.
//   - Team tracking: this node's position on a PRIVATE team channel as #TEL texts (the
//     format MeshCore Open TAK and its ATAK plugin read), team members on the map and in
//     a list with fix age, distance and bearing.
//   - Open-source licenses (from Settings > Device).
//
// Nothing here changes MeshCore's crypto, packet format, ACK or routing: team texts are
// ordinary channel texts sent through the same call the chat composer uses.

#include "../ApexTileMath.h"
#include "../ApexTeam.h"
#include "ApexLicenseTexts.h"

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

// ======================================================================
// SD card status (worker-filled; f_getfree can take a while on a big FAT32 card)
// ======================================================================
struct ApexSdStat {
  volatile bool valid = false, busy = false;
  bool present = false;
  uint8_t fs_type = 0;        // FatFs: 1 FAT12, 2 FAT16, 3 FAT32, 4 exFAT
  uint32_t cluster = 0;       // bytes per cluster
  uint64_t total = 0, used = 0, card = 0;
  uint64_t maps_bytes = 0; uint32_t maps_tiles = 0;   // from the pack file / sync counters
  char maps_pack[40] = "";
  uint32_t hist_files = 0; uint64_t hist_bytes = 0;
};
static ApexSdStat s_apex_sd;

static const char* apexFsName(uint8_t t) {
  switch (t) { case 1: return "FAT12"; case 2: return "FAT16"; case 3: return "FAT32"; case 4: return "exFAT"; default: return "unknown"; }
}

#if APEX_HW
static void apexDirBytes(fs::FS& fs, const char* path, uint32_t& files, uint64_t& bytes, int depth) {
  File d = fs.open(path);
  if (!d || !d.isDirectory()) return;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    if (f.isDirectory()) { if (depth < 3) { char p[96]; snprintf(p, sizeof p, "%s/%s", path, f.name()); apexDirBytes(fs, p, files, bytes, depth + 1); } }
    else { ++files; bytes += f.size(); }
    f.close();
  }
}
static void apexSdStatWorker() {
  ApexSdStat st;
  st.present = mapSdStorageMounted();
  if (st.present) {
    st.card = SD.cardSize();
    st.total = SD.totalBytes();
    st.used = SD.usedBytes();
    // FAT32 or exFAT, and the cluster size, from the volume's boot sector (read only;
    // ff.h stays out of UITask.cpp). Sector 0 is either the MBR or, on an unpartitioned
    // card, the boot sector itself.
    static uint8_t sec[512];
    if (SD.readRAW(sec, 0) && sec[510] == 0x55 && sec[511] == 0xAA) {
      uint32_t vbr = 0;
      const bool is_vbr = !memcmp(sec + 3, "EXFAT   ", 8) || !memcmp(sec + 0x52, "FAT32   ", 8) || !memcmp(sec + 0x36, "FAT", 3);
      if (!is_vbr) vbr = (uint32_t)sec[0x1C6] | (uint32_t)sec[0x1C7] << 8 | (uint32_t)sec[0x1C8] << 16 | (uint32_t)sec[0x1C9] << 24;
      if (is_vbr || SD.readRAW(sec, vbr)) {
        if (!memcmp(sec + 3, "EXFAT   ", 8)) {
          st.fs_type = 4;
          st.cluster = (1u << sec[0x6C]) << sec[0x6D];
        } else {
          const uint32_t bps = (uint32_t)sec[0x0B] | (uint32_t)sec[0x0C] << 8;
          st.cluster = bps * sec[0x0D];
          st.fs_type = !memcmp(sec + 0x52, "FAT32", 5) ? 3 : !memcmp(sec + 0x36, "FAT16", 5) ? 2 : !memcmp(sec + 0x36, "FAT12", 5) ? 1 : 0;
        }
      }
    }
    File j = SD.open("/MAPS/osm/apex-pack.json");
    if (j) {
      char buf[160] = {0};
      j.read((uint8_t*)buf, sizeof buf - 1);
      j.close();
      const char* t = strstr(buf, "\"name\"");
      if (t && (t = strchr(t + 6, '"'))) { const char* e = strchr(t + 1, '"'); if (e) snprintf(st.maps_pack, sizeof st.maps_pack, "%.*s", (int)(e - t - 1), t + 1); }
    }
    apexDirBytes(SD, "/meshcomod/history", st.hist_files, st.hist_bytes, 0);
  }
  st.maps_tiles = s_cfg_apex.cur_walked;
  st.maps_bytes = s_cfg_apex.pack_tiles ? (uint64_t)((double)s_cfg_apex.pack_bytes * s_cfg_apex.cur_walked / s_cfg_apex.pack_tiles) : 0;
  st.valid = true;
  s_apex_sd = st;
}
#endif

// ======================================================================
// Map pack sync (worker task on core 0, beside Wi-Fi)
// ======================================================================
struct ApexPackInfo { char id[32]; char name[40]; uint32_t tiles; uint64_t bytes; uint8_t nparts; apex::PackPart parts[4]; };
enum : uint8_t { AXS_IDLE, AXS_WAIT_WIFI, AXS_RUN };
struct ApexSync {
  volatile uint8_t state = AXS_IDLE;
  volatile bool stop = false;            // UI -> worker: stop after the current tile
  volatile bool req_manifest = false, req_sync = false, req_stat = false;
  volatile bool manifest_done = false;
  volatile int manifest_err = 0;         // 0 ok, else HTTP code / -1
  ApexPackInfo packs[4];
  volatile int npacks = 0;
  volatile uint32_t got = 0, skipped = 0, failed = 0, bytes = 0;
  volatile uint32_t started_ms = 0;
  volatile bool finished = false;        // worker -> UI: the walk ended (done or stopped)
  char msg[64] = "";
  bool we_turned_wifi_on = false;
  bool one_shot = false;                 // "Sync now" with auto-sync off
  uint32_t next_try_ms = 0;
  uint32_t wait_until_ms = 0;
};
static ApexSync s_axs;

#if APEX_HW
static TaskHandle_t s_apex_worker = nullptr;

static bool apexHttpGet(HTTPClient& http, WiFiClient& cl, const char* url, uint8_t* buf, size_t cap, size_t* out_n, int* code_out) {
  *out_n = 0;
  if (!http.begin(cl, url)) { *code_out = -1; return false; }
  http.setConnectTimeout(3000);
  http.setTimeout(4000);
  http.setUserAgent(APEX_HTTP_UA);
  const int code = http.GET();
  *code_out = code;
  if (code != 200) { http.end(); return false; }
  int len = http.getSize();
  WiFiClient* st = http.getStreamPtr();
  size_t n = 0;
  const uint32_t t0 = millis();
  while (st && (len < 0 || (int)n < len) && n < cap && millis() - t0 < 8000) {
    const int a = st->available();
    if (a <= 0) { if (!http.connected()) break; vTaskDelay(pdMS_TO_TICKS(2)); continue; }
    const int r = st->read(buf + n, LV_MIN((size_t)a, cap - n));
    if (r > 0) n += (size_t)r;
  }
  *out_n = n;
  const bool ok = (len < 0 || (int)n == len) && n < cap;
  if (!ok) http.end();   // a cut-off body: drop the connection, it is out of step
  return ok;
}

static void apexServerUrl(char* out, size_t cap, const char* path) {
  const char* s = s_cfg_apex.map_srv;
  snprintf(out, cap, "%s%s%s", strncmp(s, "http://", 7) ? "http://" : "", s, path);
}

static void apexFetchManifest(HTTPClient& http, WiFiClient& cl) {
  const size_t cap = 48 * 1024;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) { s_axs.manifest_err = -2; return; }
  char url[112];
  apexServerUrl(url, sizeof url, "/manifest.json");
  size_t n = 0; int code = 0;
  const bool ok = apexHttpGet(http, cl, url, buf, cap, &n, &code);
  http.end();
  if (!ok) { s_axs.manifest_err = code ? code : -1; heap_caps_free(buf); return; }
  DynamicJsonDocument doc(24 * 1024);
  if (deserializeJson(doc, (const char*)buf, n)) { s_axs.manifest_err = -3; heap_caps_free(buf); return; }
  heap_caps_free(buf);
  int k = 0;
  for (JsonObject p : doc["packs"].as<JsonArray>()) {
    if (k >= 4) break;
    ApexPackInfo& pi = s_axs.packs[k];
    snprintf(pi.id, sizeof pi.id, "%s", p["id"] | "");
    snprintf(pi.name, sizeof pi.name, "%s", p["name"] | "");
    pi.tiles = p["tiles"] | 0;
    pi.bytes = p["bytes"] | 0ull;
    pi.nparts = 0;
    for (JsonObject pt : p["parts"].as<JsonArray>()) {
      if (pi.nparts >= 4) break;
      JsonArray b = pt["bbox"].as<JsonArray>();
      if (b.size() != 4) continue;
      apex::PackPart& pp = pi.parts[pi.nparts++];
      pp.west = b[0]; pp.south = b[1]; pp.east = b[2]; pp.north = b[3];
      pp.zmin = pt["zmin"] | 0; pp.zmax = pt["zmax"] | 0;
    }
    if (pi.id[0] && pi.nparts) ++k;
  }
  s_axs.npacks = k;
  s_axs.manifest_err = 0;
}

static bool apexPngOk(const uint8_t* b, size_t n) {
  static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  return n > 20 && !memcmp(b, sig, 8) && !memcmp(b + n - 8, "IEND", 4);
}

static void apexSyncRun(HTTPClient& http, WiFiClient& cl) {
  ApexCfg& c = s_cfg_apex;
  const size_t cap = 160 * 1024;
  uint8_t* buf = (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) { snprintf(s_axs.msg, sizeof s_axs.msg, "out of memory"); return; }
  http.setReuse(true);   // one keep-alive connection for the whole run
  char url[160], path[48], dir[40] = "", lastdir[40] = "";
  uint8_t z; uint32_t x, y;
  uint32_t since_save = 0, consecutive_fail = 0;
  snprintf(s_axs.msg, sizeof s_axs.msg, "syncing");
  SD.mkdir("/MAPS");
  SD.mkdir("/MAPS/osm");
  while (!s_axs.stop) {
    if (WiFi.status() != WL_CONNECTED) { snprintf(s_axs.msg, sizeof s_axs.msg, "Wi-Fi lost, paused"); break; }
    if (!mapSdStorageMounted()) { snprintf(s_axs.msg, sizeof s_axs.msg, "SD card gone, paused"); break; }
    apex::PackCursor next = c.cur;
    if (!apex::packNext(c.parts, c.pack_nparts, next, z, x, y)) {
      c.pack_done = true; c.cur = next;
      snprintf(s_axs.msg, sizeof s_axs.msg, "complete");
      break;
    }
    snprintf(dir, sizeof dir, "/MAPS/osm/%u/%lu", (unsigned)z, (unsigned long)x);
    snprintf(path, sizeof path, "%s/%lu.png", dir, (unsigned long)y);
    bool have = false;
    {
      File f = SD.open(path, FILE_READ);
      if (f) { have = f.size() > 20; f.close(); }
    }
    if (have) {
      ++s_axs.skipped;
    } else {
      char zd[24]; snprintf(zd, sizeof zd, "/MAPS/osm/%u", (unsigned)z);
      if (strcmp(dir, lastdir)) { SD.mkdir(zd); SD.mkdir(dir); snprintf(lastdir, sizeof lastdir, "%s", dir); }
      char rel[80];
      snprintf(rel, sizeof rel, "/tiles/%s/%u/%lu/%lu.png", c.pack_id, (unsigned)z, (unsigned long)x, (unsigned long)y);
      apexServerUrl(url, sizeof url, rel);
      size_t n = 0; int code = 0;
      bool ok = apexHttpGet(http, cl, url, buf, cap, &n, &code) && apexPngOk(buf, n);
      if (ok) {
        File f = SD.open(path, FILE_WRITE);
        ok = f && f.write(buf, n) == n;
        if (f) f.close();
        if (!ok) SD.remove(path);
      }
      if (ok) { ++s_axs.got; s_axs.bytes += n; consecutive_fail = 0; }
      else if (code == 404) { ++s_axs.failed; consecutive_fail = 0; }   // the server has no such tile: skip it
      else {
        ++s_axs.failed;
        if (++consecutive_fail >= 8) { snprintf(s_axs.msg, sizeof s_axs.msg, "server not answering (%d)", code); break; }
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;   // retry the same tile (the cursor did not move)
      }
      vTaskDelay(pdMS_TO_TICKS(15));   // rate limit: gentle on the SD bus, the UI and the LAN
    }
    c.cur = next;
    ++c.cur_walked;
    if (++since_save >= 100) { since_save = 0; apexCursorSave(); }
  }
  http.end();
  heap_caps_free(buf);
  apexCursorSave();
}

static void apexWorkerFn(void*) {
  WiFiClient cl;
  HTTPClient http;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    if (s_axs.req_stat) { s_axs.req_stat = false; apexSdStatWorker(); s_apex_sd.busy = false; }
    if (s_axs.req_manifest) {
      s_axs.req_manifest = false;
      if (WiFi.status() == WL_CONNECTED) apexFetchManifest(http, cl);
      else s_axs.manifest_err = -4;
      s_axs.manifest_done = true;
    }
    if (s_axs.req_sync) {
      s_axs.req_sync = false;
      s_axs.got = s_axs.skipped = s_axs.failed = s_axs.bytes = 0;
      s_axs.started_ms = millis();
      apexSyncRun(http, cl);
      s_axs.finished = true;
    }
  }
}

static bool apexWorkerKick() {
  if (!s_apex_worker) {
    xTaskCreatePinnedToCore(apexWorkerFn, "apexsync", 8192, nullptr, 1, &s_apex_worker, 0);
    if (!s_apex_worker) return false;
  }
  xTaskNotifyGive(s_apex_worker);
  return true;
}
#endif  // APEX_HW

static void apexSdStatRequest() {
#if APEX_HW
  if (s_apex_sd.busy) return;
  s_apex_sd.busy = true;
  s_axs.req_stat = true;
  apexWorkerKick();
#endif
}

// Point the map at the card (what Map options > "Tiles: microSD" does).
static void apexMapUseSd() {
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

static bool apexBatteryOk() {
#if APEX_HW && CAP_BATTERY
  const uint16_t mv = g_lv.task ? g_lv.task->getBattMilliVolts() : 0;
  if (!mv) return true;   // on USB without a cell
  return batteryIsCharging(mv) || batteryPercentFromMv(mv) >= 25;
#else
  return true;
#endif
}

// The sync supervisor (UI thread, ~1 s): starts, watches and ends a background sync.
static void apexSyncTick() {
#if APEX_HW
  ApexCfg& c = s_cfg_apex;
  const uint32_t now = millis();
  const bool ready = c.pack_nparts && c.pack_id[0] && c.map_srv[0] && !c.pack_done && mapSdStorageMounted();
  auto release_wifi = [&]() {
    if (s_axs.we_turned_wifi_on) { wifiRadioSwitch(false); s_axs.we_turned_wifi_on = false; }
  };
  switch (s_axs.state) {
    case AXS_IDLE: {
      if (!ready || (!c.map_auto && !s_axs.one_shot) || (int32_t)(now - s_axs.next_try_ms) < 0) break;
      if (!apexBatteryOk()) { snprintf(s_axs.msg, sizeof s_axs.msg, "battery low, waiting"); s_axs.next_try_ms = now + 300000; break; }
      const bool on_home = WiFi.status() == WL_CONNECTED && (!c.map_ssid[0] || WiFi.SSID() == c.map_ssid);
      if (on_home) {
        s_axs.stop = false; s_axs.finished = false; s_axs.req_sync = true;
        s_axs.state = AXS_RUN;
        apexWorkerKick();
        break;
      }
      if (WiFi.status() == WL_CONNECTED) {   // on some other network: do not take it over
        snprintf(s_axs.msg, sizeof s_axs.msg, "waiting for home Wi-Fi");
        s_axs.next_try_ms = now + 600000;
        break;
      }
      if (!c.map_ssid[0]) { snprintf(s_axs.msg, sizeof s_axs.msg, "set home Wi-Fi first"); s_axs.next_try_ms = now + 600000; break; }
      const int idx = touchPrefsFindWifiNet(c.map_ssid);
      if (idx < 0) { snprintf(s_axs.msg, sizeof s_axs.msg, "home Wi-Fi not saved"); s_axs.next_try_ms = now + 600000; break; }
      if (!wifiConfigGetRadioEnabled()) {
        if (!wifiPrepareEnable()) { s_axs.next_try_ms = now + 600000; break; }
        wifiRadioSwitch(true);
        s_axs.we_turned_wifi_on = true;
      }
      touchPrefsConnectWifiNet(idx);
      snprintf(s_axs.msg, sizeof s_axs.msg, "joining %s", c.map_ssid);
      s_axs.wait_until_ms = now + 90000;
      s_axs.state = AXS_WAIT_WIFI;
      break;
    }
    case AXS_WAIT_WIFI:
      if (WiFi.status() == WL_CONNECTED) { s_axs.state = AXS_IDLE; s_axs.next_try_ms = now; break; }
      if ((int32_t)(now - s_axs.wait_until_ms) >= 0) {
        snprintf(s_axs.msg, sizeof s_axs.msg, "home Wi-Fi not in range");
        release_wifi();
        s_axs.state = AXS_IDLE;
        s_axs.one_shot = false;
        s_axs.next_try_ms = now + 1800000;   // try again in 30 min
      }
      break;
    case AXS_RUN:
      if ((!c.map_auto && !s_axs.one_shot) || !apexBatteryOk()) s_axs.stop = true;
      if (s_axs.finished) {
        s_axs.finished = false;
        s_axs.state = AXS_IDLE;
        s_axs.one_shot = false;
        if (c.pack_done) { apexCfgSave(); apexMapUseSd(); }
        release_wifi();
        s_axs.next_try_ms = now + (c.pack_done ? 3600000u : 600000u);
      }
      break;
  }
#endif
}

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
  if (!fix || (la == 0.0 && lo == 0.0)) return false;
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
}

static void apexFmtAgeMs(char* out, size_t cap, uint32_t now, uint32_t then) {
  const uint32_t s = (now - then) / 1000;
  if (s < 60) snprintf(out, cap, "%us", (unsigned)s);
  else if (s < 3600) snprintf(out, cap, "%um", (unsigned)(s / 60));
  else snprintf(out, cap, "%uh", (unsigned)(s / 3600));
}

static void apexTeamDrawMarkers(lv_obj_t* parent, double cwx, double cwy) {
  apexTeamFreeMarkers();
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
static lv_obj_t* s_ax_sd_lbl = nullptr;
static lv_obj_t* s_ax_sync_lbl = nullptr;
static lv_obj_t* s_ax_packs_card = nullptr;
static lv_obj_t* s_ax_srv_ta = nullptr;
static lv_obj_t* s_ax_ssid_ta = nullptr;
static lv_obj_t* s_ax_pwd_ta = nullptr;
static lv_obj_t* s_ax_team_lbl = nullptr;
static bool s_ax_manifest_wait = false;

static const char* kApexNoCard =
    "APEX Mesh OS needs a microSD card (FAT32, 32 GB or smaller recommended, SanDisk preferred) "
    "for maps and message history.";

static void apexSdText(char* b, size_t cap) {
  const ApexSdStat& s = s_apex_sd;
  if (!s.valid) { snprintf(b, cap, "Reading the card..."); return; }
  if (!s.present) { snprintf(b, cap, "No SD card.\n%s", kApexNoCard); return; }
  char tot[16], fre[16], mp[16], hb[16];
  apexFmtBytes(tot, sizeof tot, s.total ? s.total : s.card);
  apexFmtBytes(fre, sizeof fre, s.total > s.used ? s.total - s.used : 0);
  apexFmtBytes(mp, sizeof mp, s.maps_bytes);
  apexFmtBytes(hb, sizeof hb, s.hist_bytes);
  const bool fat32 = s.fs_type == 3;
  snprintf(b, cap,
           "Card: present\nFile system: %s%s\nSize: %s   Free: %s\nCluster: %u KB\nMaps: %s%s%s (%lu tiles synced)\nHistory on card: %s in %lu files",
           apexFsName(s.fs_type), fat32 ? " (OK)" : s.fs_type == 4 ? " (works; FAT32 recommended)" : " (reformat as FAT32)",
           tot, fre, (unsigned)(s.cluster / 1024), mp,
           s.maps_pack[0] ? ", pack " : "", s.maps_pack, (unsigned long)s.maps_tiles, hb, (unsigned long)s.hist_files);
}

static void apexStorageRefreshCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_apex_sd.valid = false;
  apexSdStatRequest();
}
static void apexOpenMapsCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  openSettingsCategory(CAT_APEX_MAPS);
}

static void apexBuildStorageSettings() {
  lv_obj_t* c = setCard("microSD card");
  s_ax_sd_lbl = setNote(c, "");
  if (!s_apex_sd.valid) apexSdStatRequest();
  char b[400]; apexSdText(b, sizeof b);
  lv_label_set_text(s_ax_sd_lbl, b);
  setActionRow(c, UI_ICON_REFRESH_CW, "Check the card again", nullptr, apexStorageRefreshCb);
  lv_obj_t* c2 = setCard("What the card holds");
  setNote(c2, "Offline maps: /MAPS/osm/{z}/{x}/{y}.png (synced from an APEX map server, or copied from a PC).\n"
              "Message history and data: /meshcomod (Settings > Chats > Storage).\n"
              "Buy: a 32 GB SanDisk microSD (Ultra or Industrial), formatted FAT32.");
  setActionRow(c2, UI_ICON_MAP, "Offline maps", nullptr, apexOpenMapsCb);
}

// ---- Offline maps page ----
static void apexSyncText(char* b, size_t cap) {
  const ApexCfg& c = s_cfg_apex;
  if (!c.pack_id[0]) { snprintf(b, cap, "No map pack chosen yet. Set the server, then Check server."); return; }
  char tot[16]; apexFmtBytes(tot, sizeof tot, c.pack_bytes);
  const uint32_t pct = c.pack_tiles ? (uint32_t)LV_MIN(100ull, (uint64_t)c.cur_walked * 100 / c.pack_tiles) : 0;
  const char* st = c.pack_done ? "complete"
                 : s_axs.state == AXS_RUN ? "downloading"
                 : s_axs.state == AXS_WAIT_WIFI ? "joining Wi-Fi"
                 : c.map_auto ? "waiting" : "paused (auto-sync off)";
  char rate[32] = "";
  if (s_axs.state == AXS_RUN && s_axs.started_ms) {
    const uint32_t secs = LV_MAX(1u, (millis() - s_axs.started_ms) / 1000);
    snprintf(rate, sizeof rate, ", %lu tiles/min", (unsigned long)((s_axs.got + s_axs.skipped) * 60 / secs));
  }
  snprintf(b, cap, "%s: %s, %lu tiles\nProgress: %lu%% (%lu of %lu)%s\nThis run: %lu new, %lu already there, %lu missing on server\n%s",
           c.pack_name[0] ? c.pack_name : c.pack_id, tot, (unsigned long)c.pack_tiles, (unsigned long)pct,
           (unsigned long)LV_MIN(c.cur_walked, c.pack_tiles), (unsigned long)c.pack_tiles, rate,
           (unsigned long)s_axs.got, (unsigned long)s_axs.skipped, (unsigned long)s_axs.failed,
           s_axs.msg[0] ? s_axs.msg : st);
}

static void apexSrvSaveCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_ax_srv_ta && lv_obj_is_valid(s_ax_srv_ta)) {
    snprintf(s_cfg_apex.map_srv, sizeof s_cfg_apex.map_srv, "%s", lv_textarea_get_text(s_ax_srv_ta));
    apexCfgSave();
    if (g_lv.task) g_lv.task->showAlert("Map server saved", 1200);
  }
}
static void apexWifiSaveCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (!s_ax_ssid_ta || !lv_obj_is_valid(s_ax_ssid_ta)) return;
  const char* ssid = lv_textarea_get_text(s_ax_ssid_ta);
  const char* pwd = (s_ax_pwd_ta && lv_obj_is_valid(s_ax_pwd_ta)) ? lv_textarea_get_text(s_ax_pwd_ta) : "";
  if (!ssid || !ssid[0]) return;
#if APEX_HW
  touchPrefsSaveWifiNet(ssid, pwd, false);   // saved with wadamesh's networks; joined by the sync only
#endif
  snprintf(s_cfg_apex.map_ssid, sizeof s_cfg_apex.map_ssid, "%s", ssid);
  apexCfgSave();
  if (g_lv.task) g_lv.task->showAlert("Home Wi-Fi saved", 1200);
}

static void apexPacksRender();
static void apexCheckServerCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apexSrvSaveCb(e);
#if APEX_HW
  if (WiFi.status() != WL_CONNECTED) {
    if (g_lv.task) g_lv.task->showAlert("Connect to Wi-Fi first (Settings > Wi-Fi)", 2200);
    return;
  }
  s_axs.manifest_done = false;
  s_axs.req_manifest = true;
  s_ax_manifest_wait = true;
  apexWorkerKick();
  if (g_lv.task) g_lv.task->showAlert("Asking the map server...", 1200);
#else
  if (g_lv.task) g_lv.task->showAlert("No network in the simulator", 1500);
#endif
}
static void apexPackPickCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  if (i < 0 || i >= s_axs.npacks) return;
  const ApexPackInfo& p = s_axs.packs[i];
  ApexCfg& c = s_cfg_apex;
  if (s_apex_sd.valid && s_apex_sd.present) {
    const uint64_t need = apex::onCardBytes(p.tiles, p.tiles ? (uint32_t)(p.bytes / p.tiles) : 0, s_apex_sd.cluster);
    const uint64_t fre = s_apex_sd.total > s_apex_sd.used ? s_apex_sd.total - s_apex_sd.used : 0;
    if (need > fre) {
      char n1[16], n2[16], m[120];
      apexFmtBytes(n1, sizeof n1, need); apexFmtBytes(n2, sizeof n2, fre);
      snprintf(m, sizeof m, "Not enough space: the pack needs %s on this card, %s free.", n1, n2);
      if (g_lv.task) g_lv.task->showAlert(m, 3000);
      return;
    }
  }
  const bool same = !strcmp(c.pack_id, p.id);
  snprintf(c.pack_id, sizeof c.pack_id, "%s", p.id);
  snprintf(c.pack_name, sizeof c.pack_name, "%s", p.name);
  c.pack_tiles = p.tiles; c.pack_bytes = p.bytes; c.pack_nparts = p.nparts;
  memcpy(c.parts, p.parts, sizeof c.parts);
  if (!same) { c.cur = apex::PackCursor{}; c.cur_walked = 0; c.pack_done = false; apexCursorSave(); }
  apexCfgSave();
  s_axs.next_try_ms = millis();
  if (g_lv.task) g_lv.task->showAlert("Pack chosen: syncing on home Wi-Fi", 1800);
  apexPacksRender();
}
static void apexAutoCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  s_cfg_apex.map_auto = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
  s_axs.next_try_ms = millis();
  apexCfgSave();
}
static void apexSyncNowCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (s_cfg_apex.pack_done) { s_cfg_apex.pack_done = false; s_cfg_apex.cur = apex::PackCursor{}; s_cfg_apex.cur_walked = 0; apexCursorSave(); }
  s_axs.one_shot = true;
  s_axs.next_try_ms = millis();
  s_axs.msg[0] = '\0';
}
static void apexSyncStopCb(lv_event_t* e) {
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  s_axs.stop = true;
  s_axs.one_shot = false;
  snprintf(s_axs.msg, sizeof s_axs.msg, "stopped");
}

static void apexPacksRender() {
  if (!s_ax_packs_card || !lv_obj_is_valid(s_ax_packs_card)) return;
  lv_obj_clean(s_ax_packs_card);
  if (!s_axs.npacks) {
    setNote(s_ax_packs_card, s_axs.manifest_err ? "The map server did not answer. Check the address and that this device is on the same network."
                                                : "Tap Check server to list the map packs.");
    return;
  }
  const uint64_t fre = s_apex_sd.valid && s_apex_sd.present && s_apex_sd.total > s_apex_sd.used ? s_apex_sd.total - s_apex_sd.used : 0;
  for (int i = 0; i < s_axs.npacks; ++i) {
    const ApexPackInfo& p = s_axs.packs[i];
    const uint64_t need = apex::onCardBytes(p.tiles, p.tiles ? (uint32_t)(p.bytes / p.tiles) : 0, s_apex_sd.cluster);
    char n1[16], n2[16], val[48];
    apexFmtBytes(n1, sizeof n1, need);
    apexFmtBytes(n2, sizeof n2, fre);
    snprintf(val, sizeof val, "%s of %s free%s", n1, s_apex_sd.present ? n2 : "?", !strcmp(p.id, s_cfg_apex.pack_id) ? "  \xE2\x9C\x93" : "");
    setActionRowRaw(s_ax_packs_card, UI_ICON_MAP, p.name, val, apexPackPickCb, (void*)(intptr_t)i, SET_NORMAL, false);
  }
}

static void apexBuildMapsSettings() {
  {
    lv_obj_t* c = setCard("APEX map server");
    s_ax_srv_ta = setField(c, "Server address (host:port)", nullptr, 63);
    taSetPlaceholder(s_ax_srv_ta, "192.168.x.x:8097");
    lv_textarea_set_text(s_ax_srv_ta, s_cfg_apex.map_srv);
    setButton(c, UI_ICON_REFRESH_CW, "Check server", apexCheckServerCb, nullptr, SET_PRIMARY);
    setNote(c, "A computer on your home network that serves the map packs (scripts/apex/maps in the source). Tiles are built from OpenStreetMap data on that computer, not taken from openstreetmap.org.");
  }
  {
    lv_obj_t* c = setCard("Home Wi-Fi");
    s_ax_ssid_ta = setField(c, "Network name (SSID)", nullptr, 32);
    lv_textarea_set_text(s_ax_ssid_ta, s_cfg_apex.map_ssid);
    s_ax_pwd_ta = setField(c, "Password", nullptr, 63);
    lv_textarea_set_password_mode(s_ax_pwd_ta, true);
    setButton(c, UI_ICON_WIFI, "Save home Wi-Fi", apexWifiSaveCb, nullptr);
    setNote(c, "The sync joins this network on its own and turns Wi-Fi off again afterwards if it was off.");
  }
  s_ax_packs_card = setCard("Region");
  apexPacksRender();
  {
    lv_obj_t* c = setCard("Sync");
    setSwitchRow(c, "Auto-sync", "When the SD card is in and the device is at home: download missing tiles in the background. Pauses below 25% battery unless charging.",
                 s_cfg_apex.map_auto, apexAutoCb);
    s_ax_sync_lbl = setNote(c, "");
    char b[320]; apexSyncText(b, sizeof b);
    lv_label_set_text(s_ax_sync_lbl, b);
    setActionRow(c, UI_ICON_REFRESH_CW, "Sync now", nullptr, apexSyncNowCb);
    setActionRow(c, UI_ICON_CIRCLE_ALERT, "Stop", nullptr, apexSyncStopCb);
  }
  {
    lv_obj_t* c = setCard("Copy from a PC instead");
    setNote(c, "Unzip a pack (e.g. south-florida-sd-pack.zip from the map server's page) to the root of the FAT32 card, so the card has MAPS/osm/{z}/{x}/{y}.png. Then Map > Options > Tiles: microSD.");
  }
  if (!s_apex_sd.valid) apexSdStatRequest();
}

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
    s_axs.npacks = 2;
    ApexPackInfo& a = s_axs.packs[0];
    snprintf(a.id, sizeof a.id, "south-florida"); snprintf(a.name, sizeof a.name, "South Florida");
    a.tiles = 81110; a.bytes = 349418679ull; a.nparts = 0;
    ApexPackInfo& b = s_axs.packs[1];
    snprintf(b.id, sizeof b.id, "florida-overview"); snprintf(b.name, sizeof b.name, "Florida overview");
    b.tiles = 10309; b.bytes = 70000000ull; b.nparts = 0;
    snprintf(s_cfg_apex.map_srv, sizeof s_cfg_apex.map_srv, "192.168.x.x:8097");
    snprintf(s_cfg_apex.map_ssid, sizeof s_cfg_apex.map_ssid, "HomeWiFi");
    snprintf(s_cfg_apex.pack_id, sizeof s_cfg_apex.pack_id, "south-florida");
    snprintf(s_cfg_apex.pack_name, sizeof s_cfg_apex.pack_name, "South Florida");
    s_cfg_apex.pack_tiles = 81110; s_cfg_apex.pack_bytes = 349418679ull; s_cfg_apex.cur_walked = 30412;
    snprintf(s_axs.msg, sizeof s_axs.msg, "waiting for home Wi-Fi");
    ApexSdStat& sd = s_apex_sd;
    sd.present = true; sd.fs_type = 3; sd.cluster = 32768; sd.total = 31902400512ull; sd.used = 1250000000ull;
    sd.card = 31914983424ull; sd.maps_tiles = 30412; sd.maps_bytes = 131000000ull; snprintf(sd.maps_pack, sizeof sd.maps_pack, "South Florida");
    sd.hist_files = 14; sd.hist_bytes = 2300000; sd.valid = true;
  }
  const char* pg = getenv("APEX_SIM_PAGE");
  if (!opened && pg && seeded && millis() - t0 > 4000) {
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
#endif
  apexSyncTick();
  apexTeamTick();
  // live labels on the open pages
  char b[700];
  if (s_ax_sync_lbl && lv_obj_is_valid(s_ax_sync_lbl)) { apexSyncText(b, sizeof b); lv_label_set_text(s_ax_sync_lbl, b); }
  else s_ax_sync_lbl = nullptr;
  if (s_ax_sd_lbl && lv_obj_is_valid(s_ax_sd_lbl)) { apexSdText(b, sizeof b); lv_label_set_text(s_ax_sd_lbl, b); }
  else s_ax_sd_lbl = nullptr;
  if (s_ax_team_lbl && lv_obj_is_valid(s_ax_team_lbl)) { apexTeamListText(b, sizeof b); lv_label_set_text(s_ax_team_lbl, b); }
  else s_ax_team_lbl = nullptr;
  if (s_ax_manifest_wait && s_axs.manifest_done) { s_ax_manifest_wait = false; apexPacksRender(); }
  // team positions changed: redraw the map's markers if the map is on screen
  if (s_map_canvas && getActiveTab() == MAP_TAB_INDEX && apex::teamTable().generation() != s_apex_team_drawn_gen)
    renderMapMarkers();
  // once per boot, a few seconds in: no card -> say what to buy
  static bool s_card_told = false;
  static uint32_t s_t0 = millis();
  if (!s_card_told && millis() - s_t0 > 6000 && !s_setup_root && !anyPopupOpen()) {
    s_card_told = true;
#if APEX_HW
    if (!mapSdStorageMounted()) showConfirm(kApexNoCard, "OK", nullptr);
#endif
  }
}

// The map's empty-area message (APEX build): point at the APEX map server.
static const char* apexMapNoTilesText() {
  return s_cfg_apex.pack_id[0] ? "Maps: not synced here yet.\n\nSettings > APEX > Offline maps\n(sync from the APEX server)"
                               : "Maps: sync from APEX server.\n\nSettings > APEX > Offline maps";
}

// Channel texts that are team positions never show as chat bubbles.
static bool apexHidesTeamText(const char* text) {
  if (!text) return false;
  const char* sep = strstr(text, ": ");
  return apex::isTeamText(sep ? sep + 2 : text);
}

static void apexV03Init() {
  apexCfgLoad();
}
