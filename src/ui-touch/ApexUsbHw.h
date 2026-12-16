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
};
// Name a card without a volume name "APEX" (the owner's own name stays). pdrv: the mounted drive.
void apexUsbHwLabelCard(uint8_t pdrv);
// The card (already unmounted) to the computer. First call also starts TinyUSB (USB serial stops).
bool apexUsbHwExpose(uint8_t cs, SPIClass* spi, uint32_t hz);
// "No media" to the computer, wait for a transfer in progress, release the card driver.
void apexUsbHwTakeBack();
ApexUsbHwEvents apexUsbHwTake();
void apexUsbHwReset();
