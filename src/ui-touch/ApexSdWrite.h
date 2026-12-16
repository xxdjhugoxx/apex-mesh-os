#pragma once
// APEX 0.4.3: microSD write decisions for the map downloader and the Storage tools.
// Pure (no Arduino), so the host tests cover every branch.
//
// - classify(): why a write failed. "Card full" ONLY when the volume really lacks
//   the room; everything else is a write error, a busy bus or a card that stopped
//   answering, each with its own plain message (0.4.2 said "(full?)" for all of them).
// - planResume()/rangeIgnored()/lengthOk(): resume from the last good byte over a
//   plain-HTTP Range request.
// - retryDelayMs(): 3 automatic retries with backoff, then the user taps Retry.
// - alignedTake(): bytes to the next chunk boundary, so FatFs writes whole sectors
//   straight from the bounce buffer (multi-block CMD25) instead of many single-sector
//   read-modify-writes.
// - FormatGate: the two confirmations before "Format card".
#include <errno.h>
#include <stdint.h>
#include <stddef.h>

namespace apexsd {

enum Fail : uint8_t { kNone = 0, kFull, kWriteErr, kCardGone, kBusy };

constexpr uint64_t kUnknown = ~0ull;

// err: errno after the failed write (vfs_fat maps FRESULT: FR_DISK_ERR/FR_INT_ERR->EIO,
// FR_TIMEOUT->ETIMEDOUT, FR_NOT_READY->ENODEV, disk full->ENOSPC).
// free_bytes: the volume's free space now (kUnknown when it could not be read).
// need_bytes: what the file still needs. slack: one cluster (FAT chain + directory).
inline Fail classify(int err, uint64_t free_bytes, uint64_t need_bytes, bool mounted, uint32_t slack = 32768) {
  if (!mounted || err == ENODEV || err == ENXIO || err == EBADF) return kCardGone;
  if (free_bytes != kUnknown) {
    if (free_bytes < need_bytes + slack) return kFull;
  } else if (err == ENOSPC) {
    return kFull;
  }
  if (err == ETIMEDOUT) return kBusy;
  return kWriteErr;
}

inline const char* message(Fail f) {
  switch (f) {
    case kFull:     return "SD card full - delete a region or use a bigger card";
    case kCardGone: return "SD card not answering - reinsert it, then tap Retry";
    case kBusy:     return "SD card busy - tap Retry";
    case kWriteErr: return "SD card write error - tap Retry";
    default:        return "";
  }
}

// Automatic retries after a failed write: 5 s, 15 s, 45 s. 0 = stop and wait for the user.
constexpr int kAutoRetries = 3;
inline uint32_t retryDelayMs(int failures_so_far) {
  if (failures_so_far < 1 || failures_so_far > kAutoRetries) return 0;
  uint32_t d = 5000;
  for (int i = 1; i < failures_so_far; ++i) d *= 3;
  return d;
}
// A full card does not get better by retrying.
inline bool autoRetry(Fail f, int failures_so_far) {
  return f != kFull && retryDelayMs(failures_so_far) != 0;
}

struct Resume { uint64_t offset; bool discard; };
// The .part file on the card vs the catalog size.
inline Resume planResume(uint64_t part_size, uint64_t total) {
  if (part_size > total) return { 0, true };   // not this pack: start over
  return { part_size, false };
}
// The server answered 200 to a Range request: it sent the whole file, start over.
inline bool rangeIgnored(int http_code, uint64_t offset) { return http_code == 200 && offset > 0; }
// Content-Length must be exactly what is still missing (-1: server did not say).
inline bool lengthOk(int64_t content_len, uint64_t total, uint64_t offset) {
  return content_len < 0 || (offset <= total && (uint64_t)content_len == total - offset);
}

// Bytes to take so the file offset lands on the next chunk boundary (chunk: power of 2).
inline size_t alignedTake(uint64_t file_off, size_t chunk) {
  return chunk - (size_t)(file_off & (uint64_t)(chunk - 1));
}

inline uint32_t kbPerSec(uint64_t bytes, uint32_t ms) {
  if (!ms) ms = 1;
  return (uint32_t)(bytes * 1000ull / 1024ull / ms);
}

// Format: FAT32 with 32 KB clusters on cards up to 32 GB; bigger cards are refused
// (exFAT territory: format those on a PC).
constexpr uint64_t kFormatMaxBytes = 32ull * 1000ull * 1000ull * 1000ull + 512ull * 1024ull * 1024ull;  // "32 GB" cards are 31.x GB
inline bool formatAllowed(uint64_t card_bytes) { return card_bytes > 0 && card_bytes <= kFormatMaxBytes; }
inline uint32_t formatClusterBytes(uint64_t card_bytes) { return formatAllowed(card_bytes) ? 32768u : 0u; }

// Two confirmations: Ask1 "erases EVERYTHING", Ask2 "really format?", then Go.
class FormatGate {
 public:
  enum Step : uint8_t { kIdle, kAsk1, kAsk2, kGo };
  bool start(uint64_t card_bytes) { step_ = formatAllowed(card_bytes) ? kAsk1 : kIdle; return step_ == kAsk1; }
  // The user confirmed the current question. True once the format may run.
  bool confirm() {
    if (step_ == kAsk1) step_ = kAsk2;
    else if (step_ == kAsk2) step_ = kGo;
    return step_ == kGo;
  }
  void cancel() { step_ = kIdle; }
  // The format consumed the permission (one format per two confirmations).
  bool take() { if (step_ != kGo) return false; step_ = kIdle; return true; }
  Step step() const { return step_; }
 private:
  Step step_ = kIdle;
};

}  // namespace apexsd
