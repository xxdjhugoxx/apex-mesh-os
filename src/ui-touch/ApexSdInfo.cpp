// SPDX-License-Identifier: MIT
// APEX Mesh OS: the mounted card volume's cluster size and file system, straight from FatFs.
// Its own file because ff.h cannot be included next to UITask.cpp's hand declarations.
// The sector-level view (partitions, an unreadable second partition) is ApexSdLayout.h.
#include "device_caps.h"
#include <stdint.h>

#if defined(ESP32) && !defined(WADA_WEB) && CAP_MAP_PMTILES && defined(APEX_EXTRAS) && APEX_EXTRAS
#include <stdio.h>
#include "ff.h"

// drive: the FatFs drive number of the mounted card. fs_type: 1 FAT12, 2 FAT16, 3 FAT32, 4 exFAT.
bool apexSdVolumeInfo(uint8_t drive, uint32_t* cluster_bytes, uint8_t* fs_type, uint64_t* free_bytes) {
  if (drive >= 10) return false;
  char path[4];
  snprintf(path, sizeof path, "%u:", (unsigned)drive);
  FATFS* fs = nullptr;
  DWORD free_clusters = 0;
  if (f_getfree(path, &free_clusters, &fs) != FR_OK || !fs) return false;
#if FF_MAX_SS != FF_MIN_SS
  const uint32_t ss = fs->ssize;
#else
  const uint32_t ss = FF_MAX_SS;
#endif
  if (cluster_bytes) *cluster_bytes = (uint32_t)fs->csize * ss;
  if (fs_type) *fs_type = fs->fs_type;
  if (free_bytes) *free_bytes = (uint64_t)free_clusters * fs->csize * ss;
  return true;
}
#else
bool apexSdVolumeInfo(uint8_t, uint32_t*, uint8_t*, uint64_t*) { return false; }
#endif
