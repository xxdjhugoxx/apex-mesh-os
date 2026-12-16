#pragma once
// APEX 0.4.4: the SD error log (last 20 events, newest first on screen), and the map
// download's recovery rules. Pure (no Arduino): host-tested.
//
// Events come from two places: the disk-level write hook (ApexSdHook.cpp: every failed
// sector write the Arduino SD driver returns, with the LBA, how long the card stayed
// busy and its CMD13 status) and the file level (the downloader: call, errno, offset).
// The ring is persisted to NVS (never the SD card) as one blob: version byte, count,
// head, then the 20 fixed-size records.
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

namespace apexsdlog {

struct Event {
  uint32_t epoch;      // wall clock (0: unknown)
  uint32_t ms;         // millis()
  char call[12];       // "disk_write", "File.write", "SD.open", "truncate", "recovered", ...
  int16_t ret;         // return value / DRESULT
  int16_t err;         // errno (file level) or 0
  uint32_t req, put;   // bytes (file level) or sectors (disk level)
  uint32_t off_kb;     // file offset in KB (file level) or 0
  uint32_t lba;        // failing sector (disk level) or 0
  uint16_t busy_ms;    // how long the card held busy after the failure (disk level)
  uint16_t status;     // CMD13 R2 status (0xFFFF: no answer)
  uint16_t sd_khz;     // SD clock
  uint16_t heap_kb, largest_kb;
  uint8_t retry;       // which retry / recovery step this was
  uint8_t pad;
};
static_assert(sizeof(Event) == 52, "Event layout is part of the NVS blob format");

constexpr int kMax = 20;
constexpr uint8_t kBlobVersion = 1;
constexpr size_t kBlobBytes = 4 + sizeof(Event) * kMax;

class Ring {
 public:
  void clear() { n_ = 0; head_ = 0; memset(e_, 0, sizeof e_); }
  void push(const Event& ev) {
    e_[head_] = ev;
    head_ = (head_ + 1) % kMax;
    if (n_ < kMax) ++n_;
  }
  int size() const { return n_; }
  // i = 0 is the newest.
  const Event& newest(int i) const { return e_[((head_ - 1 - i) % kMax + kMax) % kMax]; }

  size_t save(uint8_t* out, size_t cap) const {
    if (cap < kBlobBytes) return 0;
    out[0] = kBlobVersion; out[1] = (uint8_t)n_; out[2] = (uint8_t)head_; out[3] = 0;
    memcpy(out + 4, e_, sizeof e_);
    return kBlobBytes;
  }
  bool load(const uint8_t* in, size_t len) {
    if (len != kBlobBytes || in[0] != kBlobVersion || in[1] > kMax || in[2] >= kMax) return false;
    n_ = in[1]; head_ = in[2];
    memcpy(e_, in + 4, sizeof e_);
    for (int i = 0; i < kMax; ++i) e_[i].call[sizeof e_[i].call - 1] = 0;
    return true;
  }

 private:
  Event e_[kMax] = {};
  int n_ = 0, head_ = 0;
};

inline const char* errnoName(int e) {
  switch (e) {
    case 5: return "EIO";            // FR_DISK_ERR / FR_INT_ERR
    case 116: return "ETIMEDOUT";    // FR_TIMEOUT (newlib value)
    case 28: return "ENOSPC";
    case 19: return "ENODEV";        // FR_NOT_READY
    case 9: return "EBADF";
    case 13: return "EACCES";
    case 23: return "ENFILE";
    case 2: return "ENOENT";
    case 12: return "ENOMEM";
    case 0: return "";
    default: return "?";
  }
}

// One readable line. age_s: seconds since the event (UINT32_MAX: unknown).
inline void line(const Event& e, uint32_t age_s, char* b, size_t cap) {
  char age[16];
  if (age_s == UINT32_MAX) snprintf(age, sizeof age, "--");
  else if (age_s < 120) snprintf(age, sizeof age, "%us", (unsigned)age_s);
  else if (age_s < 7200) snprintf(age, sizeof age, "%um", (unsigned)(age_s / 60));
  else if (age_s < 172800) snprintf(age, sizeof age, "%uh", (unsigned)(age_s / 3600));
  else snprintf(age, sizeof age, "%ud", (unsigned)(age_s / 86400));
  if (e.lba) {
    snprintf(b, cap, "%s %s r%d lba %lu n%lu busy %ums st %04X #%u %ukHz", age, e.call, e.ret,
             (unsigned long)e.lba, (unsigned long)e.req, (unsigned)e.busy_ms, (unsigned)e.status,
             (unsigned)e.retry, (unsigned)e.sd_khz);
  } else {
    snprintf(b, cap, "%s %s r%d e%d%s%s @%luKB %lu/%lu #%u heap %uK/%uK", age, e.call, e.ret, e.err,
             e.err ? " " : "", errnoName(e.err), (unsigned long)e.off_kb, (unsigned long)e.put,
             (unsigned long)e.req, (unsigned)e.retry, (unsigned)e.heap_kb, (unsigned)e.largest_kb);
  }
}

// ---- the downloader's recovery after a failed write ---------------------------------
// Each failure: close, reopen, true size from the card, truncate to the last whole 8 KB,
// resume at once (silent). Two failures at the same place: remount the card first. Still
// failing there after a remount: the card has a bad spot under the file's next cluster
// (FatFs re-uses the cluster already linked to the file, so every retry hits it); set the
// .part aside (it keeps that cluster out of use) and fetch the region again. After 5
// silent recoveries the user sees the error, with a countdown and "Retry now".
constexpr uint32_t kChunk = 8192;
constexpr int kSilentMax = 5;

inline uint64_t truncateTo(uint64_t size_on_card) { return size_on_card & ~(uint64_t)(kChunk - 1); }

enum Action : uint8_t { kResume = 0, kRemountResume, kQuarantineRestart, kShowError };

class Recovery {
 public:
  void reset() { n_ = 0; same_ = 0; last_off_ = ~0ull; remounted_ = false; quarantined_ = false; }
  // A write failed with the file at fail_off (bytes). What to do next.
  Action onFail(uint64_t fail_off) {
    const bool same = last_off_ != ~0ull && truncateTo(fail_off) == truncateTo(last_off_);
    same_ = same ? same_ + 1 : 1;
    last_off_ = fail_off;
    if (++n_ > kSilentMax) return kShowError;
    if (same_ >= 3 && remounted_ && !quarantined_) { quarantined_ = true; same_ = 0; return kQuarantineRestart; }
    if (same_ >= 2 && !remounted_) { remounted_ = true; return kRemountResume; }
    return kResume;
  }
  // Data went to the card past the failing spot: the next failure is a new problem.
  void onProgress(uint64_t off) {
    if (last_off_ != ~0ull && off >= truncateTo(last_off_) + 4 * kChunk) { same_ = 0; remounted_ = false; }
  }
  int used() const { return n_; }
  bool userVisible() const { return n_ > kSilentMax; }
 private:
  int n_ = 0, same_ = 0;
  uint64_t last_off_ = ~0ull;
  bool remounted_ = false, quarantined_ = false;
};

// ---- what the Download card shows ----------------------------------------------------
struct DlUi { bool retry_now; uint32_t countdown_s; };
// error: an error message is on screen. next_try_ms: when the automatic retry runs
// (0 = none scheduled). A visible error always has "Retry now"; a countdown while one is due.
inline DlUi dlUi(bool error, bool paused, uint32_t next_try_ms, uint32_t now_ms) {
  DlUi u{false, 0};
  if (!error) return u;
  u.retry_now = true;
  if (!paused && next_try_ms && (int32_t)(next_try_ms - now_ms) > 0) u.countdown_s = (next_try_ms - now_ms + 999) / 1000;
  return u;
}

// "Around me" in the region picker: the position to use, or the message when there is none.
inline const char* aroundMeNoPosText() {
  return "Needs a GPS fix or a location set by hand (long-press the map).";
}

}  // namespace apexsdlog
