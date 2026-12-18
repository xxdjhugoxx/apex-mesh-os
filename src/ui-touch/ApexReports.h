// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.3: crash reports on the SD card, written by themselves after any crash,
// watchdog restart, hang restart or safe-mode boot (Hugo, 2026-12-18).
//   /APEX/reports/<YYYY-MM-DD-HHMM>-<version>/summary.txt   what happened, in plain text
//   /APEX/reports/<...>/core.elf                            the raw coredump (when there is one)
//   /APEX/reports/index.txt                                 the folders, oldest first (keeps 10)
// Decode on a computer: scripts/apex/coredump-bt.py <report folder> <firmware.elf> [addr2line]
// Pure (no Arduino): host-tested in test/test_apex_v0483.cpp.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <time.h>

namespace apexrep {

constexpr const char* kDir = "/APEX/reports";
constexpr int kKeep = 10;
constexpr uint32_t kStartAfterMs = 20000;   // after boot: the card is mounted, the UI is up
constexpr uint32_t kDeadlineMs = 20000;     // the writer gives up after this (never blocks anything)
constexpr int kLogLines = 20;

// Why this boot gets a report.
struct Trigger { bool crash_reset, coredump, hang, safe_mode; };
inline bool wanted(const Trigger& t) { return t.crash_reset || t.coredump || t.hang || t.safe_mode; }

// The folder name: the local date and time of the boot after the crash, then the version.
// t == nullptr (clock not set yet): "boot-<n>-<version>", n counting reports on this device.
inline void folderName(char* out, size_t cap, const struct tm* t, uint32_t n, const char* version) {
  char v[24];
  size_t j = 0;
  for (const char* p = version ? version : "unknown"; *p && j + 1 < sizeof v; ++p)   // a safe file name
    v[j++] = (*p == '/' || *p == '\\' || *p == ' ' || *p == ':') ? '-' : *p;
  v[j] = 0;
  if (t) snprintf(out, cap, "%04d-%02d-%02d-%02d%02d-%s", t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, v);
  else snprintf(out, cap, "boot-%04u-%s", (unsigned)(n % 10000u), v);
}

// index.txt (one folder per line, oldest first) after adding `name`: how many of the oldest
// lines go (their folders are deleted) so kKeep remain. Lines past the cap are ignored.
inline int toDrop(int lines_before) {
  const int after = lines_before + 1;
  return after > kKeep ? after - kKeep : 0;
}

// What the report says. Text fields may be empty; pc == 0: no coredump summary.
struct Info {
  const char* product;          // "APEX Mesh OS"
  const char* version;          // "0.4.8.3"
  const char* build;            // "Dec 19 2026 10:00:00, ELF sha256 1a2b..."
  const char* reset;            // "panic", "task watchdog", ...
  const char* boot_summary;     // the boot guard's line: "wifi: abort at 0x42210d47"
  const char* hang_phase;       // "ctpurge @ui:timers" (a hang restart), else ""
  const char* wdt;              // "Task watchdog: CPU0=... CPU1=..." or ""
  uint8_t crash_count; bool safe_mode;
  const char* task; uint32_t pc; const uint32_t* bt; int bt_n; bool bt_corrupt;   // coredump summary
  bool prev_valid; uint32_t prev_up_s, prev_heap_int, prev_largest_int, prev_psram; uint8_t prev_state;
  uint32_t heap_int, largest_int, heap_psram;   // now (after the restart)
  const char* const* log; int log_n;            // SD error log lines, newest first
  bool core_saved; uint32_t core_bytes;
};

inline void stateText(uint8_t s, char* out, size_t cap) {
  snprintf(out, cap, "GPS %s, Wi-Fi %s%s, Bluetooth %s%s, SD card %s, screen %s",
           (s & 2) ? "fix" : (s & 1) ? "no fix now (had one)" : "no fix",
           (s & 4) ? "on" : "off", (s & 8) ? " (connected)" : "",
           (s & 16) ? "on" : "off", (s & 32) ? " (phone connected)" : "",
           (s & 64) ? "in" : "out", (s & 128) ? "off" : "on");
}

inline void fmtUptime(uint32_t s, char* out, size_t cap) {
  if (s >= 3600) snprintf(out, cap, "%luh %02lum %02lus", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
  else snprintf(out, cap, "%lum %02lus", (unsigned long)(s / 60), (unsigned long)(s % 60));
}

// The summary.txt text. Returns the length written (always NUL-terminated, cut at cap).
struct Buf {
  char* out; size_t cap; size_t n;
  void add(const char* fmt, ...) __attribute__((format(printf, 2, 3))) {
    if (n + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int w = vsnprintf(out + n, cap - n, fmt, ap);
    va_end(ap);
    if (w > 0) n += (size_t)w < cap - n ? (size_t)w : cap - n - 1;
  }
};
inline const char* nz(const char* p) { return p ? p : ""; }

inline size_t summary(const Info& i, char* out, size_t cap) {
  if (!out || !cap) return 0;
  out[0] = 0;
  Buf bb = { out, cap, 0 };
  bb.add("%s crash report\n", nz(i.product));
  bb.add("version: %s\n", nz(i.version));
  if (i.build && i.build[0]) bb.add("build: %s\n", i.build);
  bb.add("reset reason: %s\n", nz(i.reset));
  if (i.hang_phase && i.hang_phase[0]) bb.add("hang: the loop was stuck in \"%s\" for 45 s, the watchdog restarted it\n", i.hang_phase);
  if (i.boot_summary && i.boot_summary[0]) bb.add("crash: %s\n", i.boot_summary);
  if (i.wdt && i.wdt[0]) bb.add("%s\n", i.wdt);
  bb.add("crash restarts in a row: %u%s\n", (unsigned)i.crash_count, i.safe_mode ? " (safe mode)" : "");
  if (i.pc) {
    bb.add("task: %s\n", nz(i.task));
    bb.add("PC: 0x%08lx\n", (unsigned long)i.pc);
    bb.add("%s", "backtrace:");
    for (int k = 0; k < i.bt_n && k < 16; ++k) bb.add(" 0x%08lx", (unsigned long)i.bt[k]);
    bb.add("%s\n", i.bt_corrupt ? " (corrupted)" : "");
  } else {
    bb.add("%s", "task: (no core dump)\n");
  }
  char b[160];
  if (i.prev_valid) {
    fmtUptime(i.prev_up_s, b, sizeof b);
    bb.add("uptime before the restart: %s\n", b);
    bb.add("heap before the restart: internal %lu KB free (largest block %lu KB), PSRAM %lu KB free\n",
        (unsigned long)(i.prev_heap_int / 1024), (unsigned long)(i.prev_largest_int / 1024), (unsigned long)(i.prev_psram / 1024));
    stateText(i.prev_state, b, sizeof b);
    bb.add("before the restart: %s\n", b);
  } else {
    bb.add("%s", "uptime before the restart: unknown\n");
  }
  bb.add("heap now: internal %lu KB free (largest block %lu KB), PSRAM %lu KB free\n",
      (unsigned long)(i.heap_int / 1024), (unsigned long)(i.largest_int / 1024), (unsigned long)(i.heap_psram / 1024));
  bb.add("core dump: %s", i.core_saved ? "core.elf" : "none");
  if (i.core_saved) bb.add(" (%lu bytes)", (unsigned long)i.core_bytes);
  bb.add("\n\nSD error log (last %d, newest first):\n", i.log_n < kLogLines ? i.log_n : kLogLines);
  for (int k = 0; k < i.log_n && k < kLogLines; ++k) bb.add("  %s\n", nz(i.log[k]));
  if (!i.log_n) bb.add("%s", "  (empty)\n");
  bb.add("\nDecode: scripts/apex/coredump-bt.py <this folder> <firmware.elf of %s>\n", nz(i.version));
  return bb.n;
}

}  // namespace apexrep
