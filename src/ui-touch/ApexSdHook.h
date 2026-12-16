#pragma once
// APEX 0.4.4: SD error log + the disk-level write hook (ApexSdHook.cpp).
#include <stdint.h>
#include "ApexSdLog.h"

// Wrap the Arduino SD driver's sector write for drive pdrv (after every mount).
void apexSdHookInstall(uint8_t pdrv);
// Add an event (also printed on serial as "[apex-sd] ..."). Any task.
void apexSdLogPush(const apexsdlog::Event& e);
// Copy of the ring (newest first via Ring::newest). Any task.
void apexSdLogCopy(apexsdlog::Ring* out);
void apexSdLogClear();
// The ring changed since the last call (the UI task saves it to NVS).
bool apexSdLogTakeDirty();
// Load the saved ring at boot.
void apexSdLogRestore(const uint8_t* blob, unsigned len);
// 0.4.5: the card runs above 4 MHz right now (a failed write turns that off until reboot).
bool apexSdFastClockOn();
