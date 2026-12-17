// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: USB drive mode, hardware side. See ApexUsbHw.h and apex/ApexUsb.inc.
#if defined(ESP_PLATFORM)
#include <sdkconfig.h>   // CONFIG_TINYUSB_MSC_ENABLED (not in the simulator)
#endif
#if defined(APEX_USB_DRIVE) && defined(ESP_PLATFORM) && CONFIG_TINYUSB_MSC_ENABLED
#include <Arduino.h>
#include <SPI.h>
#include <USB.h>
#include <USBMSC.h>
#include "sd_diskio.h"
#include "ff.h"
#include "diskio.h"
#include "ApexUsbHw.h"
#include "ApexSdHook.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <soc/rtc_cntl_reg.h>

static USBMSC* s_msc = nullptr;
// 0.4.8: one owner of the card driver at a time. The MSC callbacks run on the TinyUSB task;
// apexUsbHwTakeBack runs on the UI task. The old busy flag had a gap (a read starting right
// after the wait ended ran on a card driver being released: a hang or a crash). Now both
// take this lock; a callback never waits long for it (the computer retries).
static SemaphoreHandle_t s_card_mx = nullptr;
static volatile uint32_t s_rd_err = 0, s_wr_err = 0, s_busy = 0, s_err_lba = 0;
static ApexUsbHwFail s_fail = kUsbHwOk;
static bool cardLock(uint32_t ms) {
  if (!s_card_mx) s_card_mx = xSemaphoreCreateMutex();
  return s_card_mx && xSemaphoreTake(s_card_mx, pdMS_TO_TICKS(ms)) == pdTRUE;
}
static void cardUnlock() { if (s_card_mx) xSemaphoreGive(s_card_mx); }
static uint8_t s_pdrv = 0xFF;
static bool s_usb_started = false;
static volatile bool s_media = false, s_inop = false;
static volatile bool s_ev_mount = false, s_ev_eject = false, s_ev_unplug = false;
static volatile uint64_t s_bytes_w = 0;
static volatile uint32_t s_t_first = 0, s_t_last = 0;

// 0.4.8 freeze fix. The computer's reads and writes now go straight to the SD driver (not the
// 0.4.4 hooked write: its 3 retries re-initialise the card and can hold the shared SPI bus for
// seconds, and the radio and the UI wait on that bus). A computer retries a failed sector
// itself. When the card stops answering (4 failures in a row, or one transfer over 3 s),
// the drive goes "no media" at once and the T-Deck ends drive mode and says so, instead
// of the computer hammering a dead card for minutes.
DRESULT ff_sd_read(uint8_t pdrv, uint8_t* buffer, DWORD sector, UINT count);
DRESULT ff_sd_write(uint8_t pdrv, const uint8_t* buffer, DWORD sector, UINT count);
static volatile uint32_t s_err_run = 0;
static volatile bool s_ev_lost = false;
static void noteResult(bool ok, uint32_t took_ms) {
  if (ok && took_ms < 3000) { s_err_run = 0; return; }
  if (++s_err_run >= 4 || took_ms >= 3000) {
    if (s_media) { s_media = false; if (s_msc) s_msc->mediaPresent(false); s_ev_lost = true; s_fail = kUsbHwCardLost; }
  }
}
static int32_t apexMscRead(uint32_t lba, uint32_t offset, void* buf, uint32_t n) {
  if (!s_media || s_pdrv == 0xFF || offset || (n & 511)) return -1;
  if (!cardLock(200)) { ++s_busy; return -1; }
  DRESULT r = RES_NOTRDY;
  const uint32_t t0 = millis();
  if (s_media && s_pdrv != 0xFF) { s_inop = true; r = ff_sd_read(s_pdrv, (uint8_t*)buf, lba, n / 512); s_inop = false; }
  cardUnlock();
  noteResult(r == RES_OK, millis() - t0);
  s_ev_mount = true;
  if (r != RES_OK) { ++s_rd_err; s_err_lba = lba; return -1; }
  return (int32_t)n;
}
static int32_t apexMscWrite(uint32_t lba, uint32_t offset, uint8_t* buf, uint32_t n) {
  if (!s_media || s_pdrv == 0xFF || offset || (n & 511)) return -1;
  if (!cardLock(200)) { ++s_busy; return -1; }
  DRESULT r = RES_NOTRDY;
  const uint32_t t0 = millis();
  if (s_media && s_pdrv != 0xFF) { s_inop = true; r = ff_sd_write(s_pdrv, buf, lba, n / 512); s_inop = false; }
  cardUnlock();
  noteResult(r == RES_OK, millis() - t0);
  s_ev_mount = true;
  if (r != RES_OK) { ++s_wr_err; s_err_lba = lba; return -1; }
  const uint32_t now = millis();
  if (!s_t_first) s_t_first = now;
  s_t_last = now;
  s_bytes_w += n;
  return (int32_t)n;
}
static bool apexMscStartStop(uint8_t, bool start, bool load_eject) {
  if (!start && load_eject) s_ev_eject = true;   // "Eject" on the computer
  return true;
}
static void apexUsbEvent(void*, esp_event_base_t base, int32_t id, void*) {
  if (base != ARDUINO_USB_EVENTS) return;
  if (id == ARDUINO_USB_STARTED_EVENT) s_ev_mount = true;
  else if (id == ARDUINO_USB_STOPPED_EVENT) s_ev_unplug = true;
}

void apexUsbHwLabelCard(uint8_t pdrv) {
  char drv[4], lab[24] = "";
  snprintf(drv, sizeof drv, "%u:", (unsigned)pdrv);
  if (f_getlabel(drv, lab, nullptr) != FR_OK) return;
  // The owner's own name stays. 0.4.8: the old firmware's default name (MESHCOMOD) is ours to
  // change, so the computer shows APEX, not an upstream name.
  if (lab[0] && strcmp(lab, "NO NAME") && strcmp(lab, "MESHCOMOD")) return;
  char set[12];
  snprintf(set, sizeof set, "%sAPEX", drv);
  f_setlabel(set);
}

ApexUsbHwFail apexUsbHwLastFail() { return s_fail; }

bool apexUsbHwBootRestorePhy() {
  const uint32_t v = REG_READ(RTC_CNTL_USB_CONF_REG);
  const uint32_t m = RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL;
  if (!(v & m)) return false;
  CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, m);   // back to the hardware default: USB serial/JTAG
  return true;
}

bool apexUsbHwExpose(uint8_t cs, SPIClass* spi, uint32_t hz) {
  s_fail = kUsbHwNoCard;
  if (!spi) return false;
  if (!cardLock(2000)) return false;
  s_pdrv = sdcard_init(cs, spi, (int)hz);
  if (s_pdrv == 0xFF) { cardUnlock(); return false; }
  if (ff_disk_initialize(s_pdrv) & STA_NOINIT) { cardUnlock(); apexUsbHwTakeBack(); return false; }
  const uint32_t sectors = sdcard_num_sectors(s_pdrv);
  cardUnlock();
  if (!sectors) { s_fail = kUsbHwNoSectors; apexUsbHwTakeBack(); return false; }
  s_fail = kUsbHwMsc;
  apexSdHookInstall(s_pdrv);
  if (!s_msc) {
    s_msc = new USBMSC();
    s_msc->vendorID("APEX");
    s_msc->productID("T-Deck SD card");
    s_msc->productRevision("1.0");
    s_msc->onStartStop(apexMscStartStop);
  }
  s_msc->onRead(apexMscRead);
  s_msc->onWrite(apexMscWrite);
  if (!s_msc->begin(sectors, 512)) { apexUsbHwTakeBack(); return false; }
  s_fail = kUsbHwUsb;
  s_media = true;
  s_msc->mediaPresent(true);
  if (!s_usb_started) {
    Serial.flush();
    Serial.setTxTimeoutMs(0);   // the USB serial port goes away: never block on it
    USB.onEvent(apexUsbEvent);
    USB.productName("APEX T-Deck");
    USB.manufacturerName("APEX Mesh OS");
    if (!USB.begin()) { apexUsbHwTakeBack(); return false; }
    s_usb_started = true;
  }
  s_fail = kUsbHwOk;
  return true;
}

void apexUsbHwTakeBack() {
  s_media = false;
  if (s_msc) s_msc->mediaPresent(false);   // the computer sees "no disk" from now on
  // Wait for a transfer in progress (it holds the lock), then release the driver under the lock.
  // A transfer stuck past 3 s: release anyway (the card is then reset by the mount ladder).
  const bool locked = cardLock(3000);
  if (s_pdrv != 0xFF) { sdcard_uninit(s_pdrv); s_pdrv = 0xFF; }
  if (locked) cardUnlock();
}

ApexUsbHwEvents apexUsbHwTake() {
  ApexUsbHwEvents e{s_ev_mount, s_ev_eject, s_ev_unplug, s_bytes_w, s_t_first, s_t_last, s_rd_err, s_wr_err, s_busy, s_err_lba, s_ev_lost};
  s_ev_mount = s_ev_eject = s_ev_unplug = s_ev_lost = false;
  return e;
}
void apexUsbHwReset() {
  s_ev_mount = s_ev_eject = s_ev_unplug = false;
  s_bytes_w = 0; s_t_first = s_t_last = 0;
  s_rd_err = s_wr_err = s_busy = s_err_lba = 0;
  s_err_run = 0; s_ev_lost = false;
}
#endif
