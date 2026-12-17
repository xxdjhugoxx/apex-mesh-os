// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: USB drive mode, the hardware side (TinyUSB mass storage on the microSD).
// Separate from UITask.cpp because that file declares its own FatFs prototypes.
#pragma once
#include <stdint.h>
class SPIClass;

struct ApexUsbHwEvents {
  bool mount, eject, unplug;   // since the last take
  uint64_t bytes_w;            // written by the computer since apexUsbHwReset
  uint32_t t_first, t_last;    // millis() of the first and the last write
  // 0.4.8: MSC-level counts since apexUsbHwReset, for the SD error log
  uint32_t rd_err, wr_err, busy;   // failed sector reads / writes, requests refused while busy
  uint32_t last_err_lba;           // the LBA of the last failed transfer
  bool lost;                       // the card stopped answering: the drive went "no media"
};
// 0.4.8: why the card could not be handed over (apexUsbHwExpose false).
enum ApexUsbHwFail : uint8_t { kUsbHwOk = 0, kUsbHwNoCard, kUsbHwNoSectors, kUsbHwMsc, kUsbHwUsb, kUsbHwCardLost };
ApexUsbHwFail apexUsbHwLastFail();
// 0.4.8, at boot: a restart while drive mode was on leaves the USB port routed to the
// mass-storage controller (the routing lives in RTC registers, which a software or panic
// reset keeps). The computer then shows an empty "USB Drive" and USB serial is gone.
// Route it back to USB serial. Returns true when it had been left on mass storage.
bool apexUsbHwBootRestorePhy();
// Name a card without a volume name "APEX" (the owner's own name stays). pdrv: the mounted drive.
void apexUsbHwLabelCard(uint8_t pdrv);
// The card (already unmounted) to the computer. First call also starts TinyUSB (USB serial stops).
bool apexUsbHwExpose(uint8_t cs, SPIClass* spi, uint32_t hz);
// "No media" to the computer, wait for a transfer in progress, release the card driver.
void apexUsbHwTakeBack();
ApexUsbHwEvents apexUsbHwTake();
void apexUsbHwReset();
