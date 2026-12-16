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

static USBMSC* s_msc = nullptr;
static uint8_t s_pdrv = 0xFF;
static bool s_usb_started = false;
static volatile bool s_media = false, s_inop = false;
static volatile bool s_ev_mount = false, s_ev_eject = false, s_ev_unplug = false;
static volatile uint64_t s_bytes_w = 0;
static volatile uint32_t s_t_first = 0, s_t_last = 0;

static int32_t apexMscRead(uint32_t lba, uint32_t offset, void* buf, uint32_t n) {
  if (!s_media || s_pdrv == 0xFF || offset || (n & 511)) return -1;
  s_inop = true;
  const DRESULT r = ff_disk_read(s_pdrv, (BYTE*)buf, lba, n / 512);
  s_inop = false;
  s_ev_mount = true;
  return r == RES_OK ? (int32_t)n : -1;
}
static int32_t apexMscWrite(uint32_t lba, uint32_t offset, uint8_t* buf, uint32_t n) {
  if (!s_media || s_pdrv == 0xFF || offset || (n & 511)) return -1;
  s_inop = true;
  const DRESULT r = ff_disk_write(s_pdrv, buf, lba, n / 512);   // the 0.4.4 hooked write: retries + SD error log
  s_inop = false;
  s_ev_mount = true;
  if (r != RES_OK) return -1;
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
  if (lab[0] && strcmp(lab, "NO NAME")) return;   // the owner's own name stays
  char set[12];
  snprintf(set, sizeof set, "%sAPEX", drv);
  f_setlabel(set);
}

bool apexUsbHwExpose(uint8_t cs, SPIClass* spi, uint32_t hz) {
  if (!spi) return false;
  s_pdrv = sdcard_init(cs, spi, (int)hz);
  if (s_pdrv == 0xFF) return false;
  if (ff_disk_initialize(s_pdrv) & STA_NOINIT) { apexUsbHwTakeBack(); return false; }
  const uint32_t sectors = sdcard_num_sectors(s_pdrv);
  if (!sectors) { apexUsbHwTakeBack(); return false; }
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
  return true;
}

void apexUsbHwTakeBack() {
  s_media = false;
  if (s_msc) s_msc->mediaPresent(false);   // the computer sees "no disk" from now on
  for (int i = 0; i < 400 && s_inop; ++i) delay(5);
  if (s_pdrv != 0xFF) { sdcard_uninit(s_pdrv); s_pdrv = 0xFF; }
}

ApexUsbHwEvents apexUsbHwTake() {
  ApexUsbHwEvents e{s_ev_mount, s_ev_eject, s_ev_unplug, s_bytes_w, s_t_first, s_t_last};
  s_ev_mount = s_ev_eject = s_ev_unplug = false;
  return e;
}
void apexUsbHwReset() {
  s_ev_mount = s_ev_eject = s_ev_unplug = false;
  s_bytes_w = 0; s_t_first = s_t_last = 0;
}
#endif
