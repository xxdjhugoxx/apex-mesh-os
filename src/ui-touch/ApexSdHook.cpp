// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.4: the SD error log ring and a write hook around the Arduino SD driver.
//
// WHY A HOOK: arduino-esp32 2.0.17's sd_diskio.cpp (framework, not edited) fails a sector
// write as soon as the card holds its busy signal for more than 500 ms (sdWait), or answers
// a data block with any token but "accepted". On the multi-block path (sdWriteSectors) the
// sdWait failure returns WITHOUT sending the stop-transmission token, so the card can be
// left inside an open CMD25. FatFs then gets RES_ERROR -> FR_DISK_ERR, marks the FIL dead
// (every later write on it fails, errno EIO = the E5 Hugo saw).
// FatFs looks up each drive's functions in a table; this file swaps that table's write
// function for a wrapper (in place, via the in-repo FatFs copy, arch/esp32/fatfs_exfat): on a failure it records
// the LBA, how long the card then stays busy and its CMD13 status (the evidence), sends the
// stop token, waits for the card (up to 3 s, releasing the bus every 20 ms for the radio and
// the screen), re-initialises a card the driver marked NOINIT, and retries the write.
#include "ApexSdHook.h"
#include "device_caps.h"
#include <string.h>

#if defined(ESP32) && !defined(WADA_WEB)
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
#define AX_LOCK() portENTER_CRITICAL(&s_mux)
#define AX_UNLOCK() portEXIT_CRITICAL(&s_mux)
#else
#define AX_LOCK() do {} while (0)
#define AX_UNLOCK() do {} while (0)
#endif

static apexsdlog::Ring s_ring;
static volatile bool s_dirty = false;

void apexSdLogPush(const apexsdlog::Event& e) {
  AX_LOCK();
  s_ring.push(e);
  s_dirty = true;
  AX_UNLOCK();
#if defined(ESP32) && !defined(WADA_WEB)
  char b[140];
  apexsdlog::line(e, 0, b, sizeof b);
  Serial.printf("[apex-sd] %s\n", b + 3);   // without the "0s " age
#endif
}
void apexSdLogCopy(apexsdlog::Ring* out) { AX_LOCK(); *out = s_ring; AX_UNLOCK(); }
void apexSdLogClear() { AX_LOCK(); s_ring.clear(); s_dirty = true; AX_UNLOCK(); }
bool apexSdLogTakeDirty() { const bool d = s_dirty; s_dirty = false; return d; }
void apexSdLogRestore(const uint8_t* blob, unsigned len) { AX_LOCK(); s_ring.load(blob, len); AX_UNLOCK(); }

#if defined(ESP32) && !defined(WADA_WEB) && defined(APEX_EXTRAS) && APEX_EXTRAS && defined(HAS_TDECK_GT911)
#include <SPI.h>
#include "ff.h"
#include "diskio_impl.h"
#ifndef PIN_SD_CS
#define PIN_SD_CS 39
#endif
extern SPIClass* tdeckSharedSPI();
extern uint32_t g_sd_operating_hz;
// arduino-esp32 libraries/SD/src/sd_diskio.cpp (global functions, C++ linkage).
DSTATUS ff_sd_initialize(uint8_t pdrv);
DSTATUS ff_sd_status(uint8_t pdrv);
DRESULT ff_sd_read(uint8_t pdrv, uint8_t* buffer, DWORD sector, UINT count);
DRESULT ff_sd_write(uint8_t pdrv, const uint8_t* buffer, DWORD sector, UINT count);
DRESULT ff_sd_ioctl(uint8_t pdrv, uint8_t cmd, void* buff);

static uint8_t crc7(const uint8_t* d, int n) {
  uint8_t c = 0;
  for (int i = 0; i < n; ++i) {
    uint8_t b = d[i];
    for (int k = 0; k < 8; ++k) { c <<= 1; if ((b ^ c) & 0x80) c ^= 0x09; b <<= 1; }
  }
  return c & 0x7F;
}

// Close any open multi-block write, wait for the card to finish programming, read CMD13.
static void apexSdUnstick(uint16_t* busy_ms, uint16_t* status) {
  *busy_ms = 0; *status = 0xFFFF;
  SPIClass* spi = tdeckSharedSPI();
  if (!spi) return;
  const SPISettings set(g_sd_operating_hz ? g_sd_operating_hz : 4000000, MSBFIRST, SPI_MODE0);
  const uint32_t t0 = millis();
  bool stop_sent = false, ready = false;
  while (!ready && millis() - t0 < 3000) {
    spi->beginTransaction(set);
    digitalWrite(PIN_SD_CS, LOW);
    if (!stop_sent) { spi->transfer(0xFD); spi->transfer(0xFF); stop_sent = true; }   // stop token (ignored outside CMD25)
    const uint32_t slice = millis();
    while (millis() - slice < 20) { if (spi->transfer(0xFF) == 0xFF) { ready = true; break; } }
    digitalWrite(PIN_SD_CS, HIGH);
    spi->transfer(0xFF);
    spi->endTransaction();
    if (!ready) vTaskDelay(pdMS_TO_TICKS(2));
  }
  const uint32_t waited = millis() - t0;
  *busy_ms = (uint16_t)(waited > 65535u ? 65535u : waited);
  spi->beginTransaction(set);
  digitalWrite(PIN_SD_CS, LOW);
  spi->transfer(0xFF);
  uint8_t cmd[6] = { 0x40 | 13, 0, 0, 0, 0, 0 };
  cmd[5] = (uint8_t)((crc7(cmd, 5) << 1) | 1);
  spi->writeBytes(cmd, 6);
  uint8_t r1 = 0xFF;
  for (int i = 0; i < 9; ++i) { r1 = spi->transfer(0xFF); if (!(r1 & 0x80)) break; }
  const uint8_t r2 = spi->transfer(0xFF);
  digitalWrite(PIN_SD_CS, HIGH);
  spi->transfer(0xFF);
  spi->endTransaction();
  if (!(r1 & 0x80)) *status = (uint16_t)((r1 << 8) | r2);
}

static apexsdlog::Event apexSdDiskEvent(const char* call, int ret, DWORD sector, UINT count, uint8_t retry) {
  apexsdlog::Event e{};
  e.ms = millis();
  snprintf(e.call, sizeof e.call, "%s", call);
  e.ret = (int16_t)ret;
  e.lba = (uint32_t)sector;
  e.req = count;
  e.retry = retry;
  e.sd_khz = (uint16_t)(g_sd_operating_hz / 1000);
  e.heap_kb = (uint16_t)(ESP.getFreeHeap() / 1024);
  e.largest_kb = (uint16_t)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
  return e;
}

// 0.4.5: the raised SD clock (include/SdFastClock.h ladder). Any failed write at a raised clock
// turns it off for the rest of the session: the next mount (the downloader remounts at once)
// stays at the proven 4 MHz.
volatile bool g_apex_sd_fast_off = false;
void apexSdClockNote(uint32_t from_hz, uint32_t to_hz, bool ok) {
  apexsdlog::Event e{};
  e.ms = millis();
  snprintf(e.call, sizeof e.call, "clk %luM %s", (unsigned long)(to_hz / 1000000), ok ? "ok" : "bad");
  e.ret = ok;
  e.sd_khz = (uint16_t)(to_hz / 1000);
  e.req = from_hz / 1000;
  apexSdLogPush(e);
}

static DRESULT apexSdWriteHooked(unsigned char pdrv, const unsigned char* buf, uint32_t sector, unsigned count) {
  DRESULT r = ff_sd_write(pdrv, buf, sector, count);
  if (r == RES_OK) return r;
  if (g_sd_operating_hz > 4000000 && !g_apex_sd_fast_off) {
    g_apex_sd_fast_off = true;
    apexsdlog::Event f = apexSdDiskEvent("fast clk off", r, sector, count, 0);
    apexSdLogPush(f);
  }
  for (uint8_t a = 1; a <= 3; ++a) {
    apexsdlog::Event e = apexSdDiskEvent("disk_write", r, sector, count, a);
    apexSdUnstick(&e.busy_ms, &e.status);
    apexSdLogPush(e);
    if (ff_sd_status(pdrv) & STA_NOINIT) ff_sd_initialize(pdrv);   // the driver lost the card: handshake again
    r = ff_sd_write(pdrv, buf, sector, count);
    if (r == RES_OK) {
      apexSdLogPush(apexSdDiskEvent("dw ok", 0, sector, count, a));
      return r;
    }
  }
  return r;
}

extern "C" void* ff_diskio_apex_swap_write(BYTE pdrv, void* write_fn);

void apexSdHookInstall(uint8_t pdrv) {
  if (pdrv >= FF_VOLUMES) return;
  // In place: only the write pointer changes (a mount registers a fresh table with ff_sd_write).
  void* old = ff_diskio_apex_swap_write(pdrv, (void*)&apexSdWriteHooked);
  if (old && old != (void*)&apexSdWriteHooked && old != (void*)&ff_sd_write)
    ff_diskio_apex_swap_write(pdrv, old);   // not the Arduino SD driver: leave it alone
}
#else
void apexSdHookInstall(uint8_t) {}
#endif
bool apexSdFastClockOn() {
#if defined(ESP32) && !defined(WADA_WEB) && defined(APEX_EXTRAS) && APEX_EXTRAS && defined(HAS_TDECK_GT911)
  return g_sd_operating_hz > 4000000;
#else
  return false;
#endif
}
