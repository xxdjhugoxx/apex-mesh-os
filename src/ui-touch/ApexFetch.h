// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.5: the parallel map download's pure parts (host-testable, no Arduino).
//
// Why parallel: lwIP in this framework is built with a 5760-byte TCP receive window, so one
// connection moves at most 5.7 KB per round trip (about 190 KB/s at 30 ms to the map host,
// and much less while Wi-Fi power save holds packets until the next beacon). The download
// therefore fetches 512 KB pieces with HTTP Range on 2-3 keep-alive connections at once, into
// PSRAM buffers, while a writer task puts finished pieces on the card in order.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace apexfetch {

// ---- the URL of a pack: "http://host[:port]/path" ----
struct Url { char host[64]; uint16_t port; char path[96]; };
inline bool parseUrl(const char* u, Url& out) {
  memset(&out, 0, sizeof out);
  if (strncmp(u, "http://", 7)) return false;
  const char* h = u + 7;
  const char* slash = strchr(h, '/');
  const char* colon = strchr(h, ':');
  if (!slash) return false;
  const char* hend = (colon && colon < slash) ? colon : slash;
  if (hend == h || (size_t)(hend - h) >= sizeof out.host) return false;
  memcpy(out.host, h, hend - h);
  out.port = 80;
  if (colon && colon < slash) {
    const long p = strtol(colon + 1, nullptr, 10);
    if (p <= 0 || p > 65535) return false;
    out.port = (uint16_t)p;
  }
  if (strlen(slash) >= sizeof out.path) return false;
  snprintf(out.path, sizeof out.path, "%s", slash);
  return true;
}

// ---- the answer's header block (everything up to the blank line) ----
struct Head {
  int status = 0;
  int64_t length = -1;            // Content-Length, -1 if absent
  bool has_range = false;         // Content-Range: bytes from-to/total
  uint64_t from = 0, to = 0, total = 0;
  bool close = false;             // Connection: close (or HTTP/1.0 without keep-alive)
};
inline bool hdrIs(const char* line, const char* name) {
  const size_t n = strlen(name);
  for (size_t i = 0; i < n; ++i) {
    char a = line[i], b = name[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    if (a != b) return false;
  }
  return line[n] == ':';
}
inline const char* hdrVal(const char* line) {
  const char* v = strchr(line, ':') + 1;
  while (*v == ' ' || *v == '\t') ++v;
  return v;
}
// `blk` is the header block (NUL-terminated, CRLF lines). False if the status line is bad.
inline bool parseHead(const char* blk, Head& h) {
  h = Head();
  int major = 0, minor = 0;
  if (sscanf(blk, "HTTP/%d.%d %d", &major, &minor, &h.status) != 3) return false;
  bool keep_alive_hdr = false;
  h.close = (major == 1 && minor == 0);
  const char* p = strstr(blk, "\r\n");
  while (p && p[2] && !(p[2] == '\r' && p[3] == '\n')) {
    const char* line = p + 2;
    char buf[160];
    const char* e = strstr(line, "\r\n");
    const size_t n = e ? (size_t)(e - line) : strlen(line);
    snprintf(buf, sizeof buf, "%.*s", (int)(n < sizeof buf - 1 ? n : sizeof buf - 1), line);
    if (hdrIs(buf, "content-length")) h.length = strtoll(hdrVal(buf), nullptr, 10);
    else if (hdrIs(buf, "content-range")) {
      unsigned long long a = 0, b = 0, t = 0;
      if (sscanf(hdrVal(buf), "bytes %llu-%llu/%llu", &a, &b, &t) == 3 && a <= b && b < t) {
        h.has_range = true; h.from = a; h.to = b; h.total = t;
      }
    } else if (hdrIs(buf, "connection")) {
      const char* v = hdrVal(buf);
      if (!strncmp(v, "close", 5) || !strncmp(v, "Close", 5)) h.close = true;
      if (!strncmp(v, "keep-alive", 10) || !strncmp(v, "Keep-Alive", 10)) keep_alive_hdr = true;
    }
    p = e;
  }
  if (keep_alive_hdr) h.close = false;
  return true;
}
// The answer to "Range: bytes=from-to" is exactly that piece.
inline bool rangeOk(const Head& h, uint64_t from, uint64_t to, uint64_t total) {
  return h.status == 206 && h.has_range && h.from == from && h.to == to && h.total == total &&
         (h.length < 0 || (uint64_t)h.length == to - from + 1);
}
// End of the header block in buf[0..n): index just past "\r\n\r\n", or -1.
inline int headEnd(const char* buf, int n) {
  for (int i = 3; i < n; ++i)
    if (buf[i - 3] == '\r' && buf[i - 2] == '\n' && buf[i - 1] == '\r' && buf[i] == '\n') return i + 1;
  return -1;
}

// ---- pieces: [start, end) cut into `seg`-byte pieces; failed pieces go back to the front ----
class Pieces {
 public:
  void init(uint64_t start, uint64_t end, uint32_t seg) {
    start_ = start; end_ = end; seg_ = seg; next_ = 0; nretry_ = 0;
    count_ = end > start ? (int)((end - start + seg - 1) / seg) : 0;
  }
  int count() const { return count_; }
  uint64_t from(int i) const { return start_ + (uint64_t)i * seg_; }
  uint64_t to(int i) const { uint64_t t = from(i) + seg_; return (t > end_ ? end_ : t) - 1; }   // inclusive
  uint32_t len(int i) const { return (uint32_t)(to(i) - from(i) + 1); }
  // Next piece to fetch, -1 if none left. Retries first (lowest index first, so the writer,
  // which needs pieces in order, is never left waiting on a late one).
  int take() {
    if (nretry_) {
      int best = 0;
      for (int k = 1; k < nretry_; ++k) if (retry_[k] < retry_[best]) best = k;
      const int i = retry_[best];
      retry_[best] = retry_[--nretry_];
      return i;
    }
    return next_ < count_ ? next_++ : -1;
  }
  bool giveBack(int i) { if (nretry_ >= kMaxRetry) return false; retry_[nretry_++] = i; return true; }
  bool allTaken() const { return next_ >= count_ && !nretry_; }
 private:
  static constexpr int kMaxRetry = 8;
  uint64_t start_ = 0, end_ = 0;
  uint32_t seg_ = 1;
  int count_ = 0, next_ = 0, nretry_ = 0;
  int retry_[kMaxRetry] = {};
};

// How many connections and buffers fit: free PSRAM -> (conns, slots). 0 conns = single stream.
struct Budget { int conns; int slots; };
inline Budget budget(uint32_t free_psram, uint32_t seg) {
  const uint32_t keep = 1536u * 1024u;   // left for the map tiles, LVGL and the rest
  if (free_psram < keep + 3 * seg) return Budget{0, 0};
  const int slots = (int)((free_psram - keep) / seg);
  if (slots >= 4) return Budget{3, 4};
  return Budget{2, 3};
}

// ---- speed over the last ~10 s (what the Download card shows) ----
class Rate {
 public:
  void reset(uint32_t now_ms, uint64_t bytes) { n_ = 0; push(now_ms, bytes, true); }
  // Feed the running byte count (any time; samples are kept >= 1 s apart).
  void push(uint32_t now_ms, uint64_t bytes, bool force = false) {
    if (!force && n_ && now_ms - t_[(h_ + n_ - 1) % kN] < 1000) return;
    if (n_ == kN) { h_ = (h_ + 1) % kN; --n_; }
    t_[(h_ + n_) % kN] = now_ms; b_[(h_ + n_) % kN] = bytes; ++n_;
  }
  // Bytes per second over the window; 0 until 3 s of data.
  uint32_t bps() const {
    if (n_ < 2) return 0;
    const int last = (h_ + n_ - 1) % kN;
    const uint32_t dt = t_[last] - t_[h_];
    if (dt < 3000 || b_[last] < b_[h_]) return 0;
    return (uint32_t)((b_[last] - b_[h_]) * 1000ull / dt);
  }
  // Seconds left for `left` bytes at the current rate (0 = unknown).
  uint32_t eta(uint64_t left) const { const uint32_t r = bps(); return r ? (uint32_t)(left / r) : 0; }
 private:
  static constexpr int kN = 11;
  uint32_t t_[kN] = {};
  uint64_t b_[kN] = {};
  int h_ = 0, n_ = 0;
};
// "3.4 MB/min" (one decimal under 10, else whole).
inline void mbPerMin(uint32_t bps, char* out, size_t cap) {
  const double m = bps * 60.0 / 1048576.0;
  if (m < 10) snprintf(out, cap, "%.1f MB/min", m);
  else snprintf(out, cap, "%.0f MB/min", m);
}

}  // namespace apexfetch
