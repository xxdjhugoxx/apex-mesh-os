// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: USB drive mode, the pure parts (host-testable, no Arduino).
//
// While the computer uses the microSD card the firmware must not touch it: two writers on one
// FAT volume corrupt it. So the T-Deck unmounts the card, hands raw sectors to the computer
// (TinyUSB mass storage), and only mounts it again after Done, an eject on the computer, or
// the cable coming out. Then it looks at /MAPS again: a map the computer copied counts as
// installed once the whole file is there.
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>

namespace apexusb {

enum State : uint8_t {
  kOff = 0,      // normal: the firmware owns the card
  kWaitIdle,     // asked to start: waiting until no file is open on the card
  kExposed,      // the card is the computer's (cable may or may not be in yet)
  kHostIn,       // the computer has mounted the drive
  kGiveBack,     // Done / eject / unplug: taking the card back (remount, rescan)
  kFailed,       // could not start (no card, USB failed): back to normal
};
enum Event : uint8_t {
  kStart,        // the user tapped Start
  kSdIdle,       // no SD user holds a file: the card can be handed over
  kExposeOk,     // the USB drive is up
  kExposeFail,
  kHostMount,    // the computer enumerated it
  kHostEject,    // the computer ejected it (SCSI START STOP UNIT, eject)
  kUnplug,       // USB went away (cable out, computer asleep)
  kDone,         // the user tapped Done
  kRemounted,    // the firmware has the card again
};

// One step. Anything not listed leaves the state as it is.
inline State step(State s, Event e) {
  switch (s) {
    case kOff:      return e == kStart ? kWaitIdle : s;
    case kWaitIdle: return e == kSdIdle ? kExposed : e == kDone ? kOff : s;
    case kExposed:
      if (e == kExposeFail) return kFailed;
      if (e == kHostMount) return kHostIn;
      if (e == kDone) return kGiveBack;
      return s;   // kExposeOk, an unplug before the computer ever saw it: keep waiting
    case kHostIn:
      if (e == kHostEject || e == kUnplug || e == kDone) return kGiveBack;
      return s;
    case kGiveBack: return e == kRemounted ? kOff : s;
    case kFailed:   return e == kRemounted || e == kDone ? kOff : s;
  }
  return s;
}
// The card belongs to the computer: no mount, no file, no health probe on the T-Deck.
inline bool cardIsHosts(State s) { return s == kExposed || s == kHostIn; }

// 0.4.8: getting the card back. Drive mode is RAM state only, so a restart in the middle
// (no Done, a crash, the power key) boots with kOff: the card is the T-Deck's again and the
// boot check mounts it (it no longer just asks "is it mounted?"). After Done / eject /
// unplug a card that does not answer at once gets more tries before the T-Deck gives up.
struct Remount {
  static constexpr uint8_t kTries = 4;          // the first try plus 3 more
  static constexpr uint32_t kGapMs = 3000;      // a card mid-write can need seconds to settle
  uint8_t left = 0;
  uint32_t next_ms = 0;
  void start(uint32_t now) { left = kTries; next_ms = now; }
  bool due(uint32_t now) const { return left && (int32_t)(now - next_ms) >= 0; }
  // After a try: true = done (mounted, or out of tries; `gave_up` says which).
  bool result(bool ok, uint32_t now, bool* gave_up) {
    if (gave_up) *gave_up = false;
    if (ok) { left = 0; return true; }
    if (left) --left;
    if (!left) { if (gave_up) *gave_up = true; return true; }
    next_ms = now + kGapMs;
    return false;
  }
  bool pending() const { return left != 0; }
};
// Boot and "Check the card again": mount when the card is not up and the computer does not
// have it. Never just report "No SD card" from the mounted flag alone.
inline bool shouldMount(bool mounted, State s) { return !mounted && !cardIsHosts(s) && s != kGiveBack; }
// The full-screen notice is up.
inline bool screenUp(State s) { return s != kOff; }
// What the notice says under its title.
inline const char* status(State s) {
  switch (s) {
    case kWaitIdle: return "Getting the card ready...";
    case kExposed:  return "Plug the T-Deck into your computer.";
    case kHostIn:   return "Your computer is using the SD card.";
    case kGiveBack: return "Checking the card...";
    case kFailed:   return "USB drive mode could not start.";
    default:        return "";
  }
}

// ---- a /MAPS/<id>/ folder after the computer had the card ----
enum Folder : uint8_t {
  kNotMap = 0,     // no <id>.pmtiles in it
  kInstalled,      // complete: listed in Storage and drawn on the map
  kIncomplete,     // the file is cut short (copy interrupted): ignored, shown as incomplete
};
// pm_size: size of /MAPS/<id>/<id>.pmtiles (-1 = missing). header_ok: its PMTiles header is
// valid AND every part it points to lies inside the file (PmTiles::checkArchive == kCheckOk).
// region_bytes: the size region.txt says (0 = no region.txt, or it does not parse).
inline Folder classify(int64_t pm_size, bool header_ok, uint64_t region_bytes) {
  if (pm_size < 0) return kNotMap;
  if (pm_size == 0 || !header_ok) return kIncomplete;
  if (region_bytes && (uint64_t)pm_size != region_bytes) return kIncomplete;
  return kInstalled;
}
// A region line for a map copied without region.txt: the folder name, the file size and
// the archive's own bounds and zooms (from its header).
inline void syntheticLine(const char* id, uint64_t bytes, float w, float s, float e, float n, int zmin, int zmax,
                          char* out, size_t cap) {
  // The name shown in Storage: the id with dashes as spaces, first letters upper case.
  char name[44];
  size_t k = 0;
  bool up = true;
  for (const char* p = id; *p && k + 1 < sizeof name; ++p) {
    char c = *p == '-' || *p == '_' ? ' ' : *p;
    if (up && c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    up = c == ' ';
    name[k++] = c;
  }
  name[k] = 0;
  snprintf(out, cap, "%s|other|%s|%.3f,%.3f,%.3f,%.3f|%d|%d|0|%llu|copied", id, name, w, s, e, n, zmin, zmax,
           (unsigned long long)bytes);
}

// Copy speed for the notice: "Copied 166 MB at 18.0 MB/min".
inline void copied(uint64_t bytes, uint32_t ms, char* out, size_t cap) {
  if (!bytes) { out[0] = 0; return; }
  const double mb = bytes / 1048576.0;
  if (ms < 2000) { snprintf(out, cap, "Copied %.0f MB", mb); return; }
  snprintf(out, cap, "Copied %.0f MB at %.1f MB/min", mb, mb * 60000.0 / ms);
}

}  // namespace apexusb
