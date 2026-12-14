// SPDX-License-Identifier: MIT
// APEX Mesh OS: what is on a microSD card, from its first sectors (host-testable, no Arduino).
//
// The Storage page needs the file system and the cluster size of the volume the device
// actually mounted, and whether the card holds more than that volume (an old Raspberry Pi
// card: a 512 MB FAT32 boot partition the T-Deck uses, then a Linux partition it can't).
// FatFs in this firmware (arch/esp32/fatfs_exfat, exFAT on) mounts an unpartitioned
// "superfloppy" card, or else the FIRST FAT/exFAT partition of the MBR's four. It has no
// GPT support (no FF_LBA64), so a GPT card is found and reported, not mounted.
//
// parse() takes a sector reader and never reads past what it needs: sector 0, the
// partition's boot sector, and for GPT the header (LBA 1) and the first entry sectors.
#pragma once
#include <stdint.h>
#include <string.h>

namespace apex {
namespace sdlayout {

enum Scheme : uint8_t { kUnknown = 0, kSuperfloppy, kMbr, kGpt };
enum Fs : uint8_t { kFsNone = 0, kFat12, kFat16, kFat32, kExFat, kOther };

struct Part {
  uint8_t type = 0;        // MBR type byte (0x0C FAT32 LBA, 0x83 Linux, 0x07 exFAT/NTFS...); GPT: 0xEE
  Fs fs = kFsNone;         // what its boot sector says
  uint64_t lba = 0, sectors = 0;
  uint32_t cluster = 0;    // bytes, when fs is FAT/exFAT
};

struct Layout {
  Scheme scheme = kUnknown;
  uint8_t nparts = 0;
  Part parts[4];
  int mounted = -1;        // index into parts of the volume FatFs mounts, -1 none
  bool readable() const { return mounted >= 0; }
  const Part* vol() const { return mounted >= 0 ? &parts[mounted] : nullptr; }
};

inline uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
inline uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
inline uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

// A FAT or exFAT boot sector? Fills fs + cluster + (for a superfloppy) the sector count.
inline Fs bootSector(const uint8_t* s, uint32_t& cluster, uint64_t& sectors) {
  cluster = 0;
  if (s[510] != 0x55 || s[511] != 0xAA) return kFsNone;
  if (!memcmp(s + 3, "EXFAT   ", 8)) {
    const uint8_t bps_sh = s[0x6C], spc_sh = s[0x6D];
    if (bps_sh < 9 || bps_sh > 12 || spc_sh > 25 - bps_sh) return kOther;
    cluster = (1u << bps_sh) << spc_sh;
    sectors = le64(s + 0x48);
    return kExFat;
  }
  // FAT: a jump instruction, a power-of-two sector size, a power-of-two cluster.
  if (!(s[0] == 0xEB || s[0] == 0xE9 || s[0] == 0xE8)) return kFsNone;
  const uint32_t bps = le16(s + 0x0B);
  const uint32_t spc = s[0x0D];
  if (bps < 512 || bps > 4096 || (bps & (bps - 1))) return kFsNone;
  if (spc == 0 || (spc & (spc - 1))) return kFsNone;
  if (s[0x10] == 0) return kFsNone;                 // number of FATs
  const uint32_t rsvd = le16(s + 0x0E);
  if (rsvd == 0) return kFsNone;
  cluster = bps * spc;
  const uint32_t tot16 = le16(s + 0x13);
  sectors = tot16 ? tot16 : le32(s + 0x20);
  // The FAT type by cluster count (the only rule that counts, per the FAT spec), not by label.
  const uint32_t root_ents = le16(s + 0x11);
  const uint32_t fatsz = le16(s + 0x16) ? le16(s + 0x16) : le32(s + 0x24);
  const uint64_t root_secs = ((uint64_t)root_ents * 32 + bps - 1) / bps;
  const uint64_t meta = rsvd + (uint64_t)s[0x10] * fatsz + root_secs;
  if (sectors <= meta) return kOther;
  const uint64_t clusters = (sectors - meta) / spc;
  if (clusters < 4085) return kFat12;
  if (clusters < 65525) return kFat16;
  return kFat32;
}

inline bool isFatType(uint8_t t) {
  switch (t) { case 0x01: case 0x04: case 0x06: case 0x0B: case 0x0C: case 0x0E: return true; default: return false; }
}

// read(lba, buf512) -> bool
template <typename Read>
inline Layout parse(Read read) {
  Layout L;
  uint8_t s[512];
  if (!read(0, s)) return L;
  uint32_t cl = 0; uint64_t secs = 0;
  const Fs f0 = bootSector(s, cl, secs);
  // An MBR's partition table sits where a boot sector keeps its code, so a sector that
  // parses as FAT is a superfloppy only if the table is not a valid one (FatFs checks the
  // boot sector first too).
  if (f0 == kFat12 || f0 == kFat16 || f0 == kFat32 || f0 == kExFat) {
    L.scheme = kSuperfloppy;
    L.nparts = 1;
    L.parts[0].fs = f0; L.parts[0].cluster = cl; L.parts[0].sectors = secs; L.parts[0].lba = 0;
    L.mounted = 0;
    return L;
  }
  if (s[510] != 0x55 || s[511] != 0xAA) return L;
  uint8_t mbr[64];
  memcpy(mbr, s + 0x1BE, 64);
  if (mbr[4] == 0xEE) {   // protective MBR: GPT
    L.scheme = kGpt;
    if (!read(1, s) || memcmp(s, "EFI PART", 8)) return L;
    const uint64_t ent_lba = le64(s + 72);
    const uint32_t n_ent = le32(s + 80), ent_sz = le32(s + 84);
    if (ent_sz < 128 || ent_sz > 512 || (512 % ent_sz)) return L;
    const uint32_t per = 512 / ent_sz;
    for (uint32_t i = 0; i < n_ent && i < 128 && L.nparts < 4; ++i) {
      if (i % per == 0 && !read(ent_lba + i / per, s)) break;
      const uint8_t* e = s + (i % per) * ent_sz;
      bool used = false;
      for (int k = 0; k < 16; ++k) used |= e[k] != 0;
      if (!used) continue;
      Part& p = L.parts[L.nparts++];
      p.type = 0xEE;
      p.lba = le64(e + 32);
      p.sectors = le64(e + 40) - p.lba + 1;
    }
    uint8_t b[512];
    for (int i = 0; i < L.nparts; ++i) {
      uint32_t c = 0; uint64_t n = 0;
      if (read(L.parts[i].lba, b)) { L.parts[i].fs = bootSector(b, c, n); L.parts[i].cluster = c; }
    }
    return L;   // never mounted here (no FF_LBA64)
  }
  L.scheme = kMbr;
  for (int i = 0; i < 4; ++i) {
    const uint8_t* e = mbr + i * 16;
    const uint8_t type = e[4];
    const uint32_t lba = le32(e + 8), n = le32(e + 12);
    if (!type || !n) continue;
    Part& p = L.parts[L.nparts++];
    p.type = type; p.lba = lba; p.sectors = n;
  }
  uint8_t b[512];
  for (int i = 0; i < L.nparts; ++i) {
    Part& p = L.parts[i];
    uint32_t c = 0; uint64_t n = 0;
    if (p.type == 0x05 || p.type == 0x0F || p.type == 0x85) continue;   // extended: not read
    if (read(p.lba, b)) { p.fs = bootSector(b, c, n); p.cluster = c; }
    // FatFs (auto partition) takes the first partition whose boot sector is FAT or exFAT.
    if (L.mounted < 0 && (p.fs == kFat12 || p.fs == kFat16 || p.fs == kFat32 || p.fs == kExFat)) L.mounted = i;
  }
  return L;
}

inline const char* fsName(Fs f) {
  switch (f) { case kFat12: return "FAT12"; case kFat16: return "FAT16"; case kFat32: return "FAT32"; case kExFat: return "exFAT"; case kOther: return "other"; default: return "none"; }
}
inline const char* typeName(uint8_t t) {
  switch (t) {
    case 0x01: case 0x04: case 0x06: case 0x0E: return "FAT";
    case 0x0B: case 0x0C: return "FAT32";
    case 0x07: return "exFAT/NTFS";
    case 0x83: return "Linux";
    case 0x82: return "Linux swap";
    case 0xEE: return "GPT";
    case 0x05: case 0x0F: case 0x85: return "extended";
    default: return "other";
  }
}

// The card holds much more than the volume the device can use (old partitions)?
// "Much" = more than 10% of the card and more than 256 MB unused by the volume.
inline bool wastesSpace(uint64_t card_bytes, uint64_t volume_bytes) {
  if (!card_bytes) return false;
  if (volume_bytes >= card_bytes) return false;
  const uint64_t lost = card_bytes - volume_bytes;
  return lost > card_bytes / 10 && lost > 256ull * 1024 * 1024;
}

}  // namespace sdlayout
}  // namespace apex
