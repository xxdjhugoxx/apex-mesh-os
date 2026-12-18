// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8.3: the map's decoded-tile cache and the worker's queue (map speed).
// The loop task never reads the card or decodes a PNG for the map any more: it asks the
// cache; a miss is queued for the tile worker (its own task), which reads + decodes into the
// entry's PSRAM buffer; the next render copies the finished tile in (a 128 KB memcpy).
// The tiles one zoom step in and out are queued too (prefetch), so a zoom step finds them ready.
// Pure bookkeeping (no locking, no Arduino): the caller holds its lock around every call except
// the buffer copies (see the ownership rules on State). Host-tested in test/test_apex_v0483.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace apextc {

enum State : uint8_t {
  kEmpty = 0,
  kQueued,    // waiting for the worker; the loop may drop or reuse it
  kLoading,   // the worker owns the entry AND its buffer; the loop never touches either
  kReady,     // buffer holds the decoded tile; only the loop changes it (the worker never writes it)
  kMissing,   // no pack holds it (the loop draws its own stand-in)
};
enum Prio : uint8_t { kPrefetch = 0, kVisible = 1 };

struct Entry {
  uint8_t z = 0;
  int32_t x = 0, y = 0;
  State st = kEmpty;
  Prio prio = kPrefetch;
  bool gray = false;        // drawn gray (the overview): already applied to the buffer
  uint32_t gen = 0;         // storage generation when queued
  uint32_t epoch = 0;       // render pass that last wanted it (visible)
  uint32_t lru = 0;         // last use
  uint8_t* buf = nullptr;   // 256x256 RGB565, owned by the glue (PSRAM)
};

template <int N>
class Cache {
 public:
  static constexpr int kN = N;
  Entry e[N];
  uint32_t gen = 1, epoch = 1, clock = 1;

  // A new render pass. Visible requests from older passes that the worker has not taken are
  // dropped (a zoom step or pan made them stale); prefetches stay.
  void beginRender() {
    ++epoch;
    for (Entry& x : e)
      if (x.st == kQueued && x.prio == kVisible && x.epoch != epoch) x.st = kEmpty;
  }
  // The card changed (remount, new pack, style): everything is stale. Entries the worker is
  // loading are left to it; it sees the generation moved and discards its result.
  void invalidate() {
    ++gen;
    for (Entry& x : e) if (x.st != kLoading) x.st = kEmpty;
  }
  int find(uint8_t z, int32_t x, int32_t y) const {
    for (int i = 0; i < N; ++i)
      if (e[i].st != kEmpty && e[i].gen == gen && e[i].z == z && e[i].x == x && e[i].y == y) return i;
    return -1;
  }
  // What the loop gets for a wanted tile: 1 ready (index in *idx: copy its buffer), 0 queued or
  // loading (draw nothing new; ask again on the next pass), -1 no pack has it, -2 the cache is
  // full of work (do it the old way, synchronously).
  int request(uint8_t z, int32_t x, int32_t y, Prio p, int* idx) {
    int i = find(z, x, y);
    if (i >= 0) {
      Entry& c = e[i];
      c.lru = ++clock;
      if (p == kVisible) { c.prio = kVisible; c.epoch = epoch; }
      if (idx) *idx = i;
      if (c.st == kReady) return 1;
      if (c.st == kMissing) return -1;
      return 0;
    }
    i = victim(p);
    if (i < 0) return -2;
    Entry& c = e[i];
    c.z = z; c.x = x; c.y = y; c.st = kQueued; c.prio = p; c.gray = false;
    c.gen = gen; c.epoch = (p == kVisible) ? epoch : 0; c.lru = ++clock;
    if (idx) *idx = i;
    return 0;
  }
  // The worker: the next job (visible first, newest first), now kLoading; -1 = nothing to do.
  int take() {
    int best = -1;
    for (int i = 0; i < N; ++i) {
      const Entry& c = e[i];
      if (c.st != kQueued || c.gen != gen || !c.buf) continue;
      if (best < 0 || c.prio > e[best].prio || (c.prio == e[best].prio && c.lru > e[best].lru)) best = i;
    }
    if (best >= 0) e[best].st = kLoading;
    return best;
  }
  // The worker is done with entry i (queued under generation g). Returns false when the result
  // is stale (the card changed meanwhile): the entry is emptied.
  bool finish(int i, uint32_t g, bool found, bool gray) {
    Entry& c = e[i];
    if (c.st != kLoading) return false;
    if (g != gen) { c.st = kEmpty; return false; }
    c.st = found ? kReady : kMissing;
    c.gray = gray;
    return true;
  }
  int count(State s) const { int n = 0; for (const Entry& x : e) if (x.st == s) ++n; return n; }
  int pendingVisible() const {
    int n = 0;
    for (const Entry& x : e) if ((x.st == kQueued || x.st == kLoading) && x.prio == kVisible && x.epoch == epoch && x.gen == gen) ++n;
    return n;
  }

 private:
  // A slot for a new request: empty first, then the least recently used ready/missing entry, then
  // (for a visible request) the oldest queued prefetch. Never a loading entry, never a visible
  // request of this pass, never an entry without a buffer.
  int victim(Prio p) {
    int best = -1;
    for (int pass = 0; pass < 3 && best < 0; ++pass)
      for (int i = 0; i < N; ++i) {
        const Entry& c = e[i];
        if (!c.buf) continue;
        bool ok = false;
        if (pass == 0) ok = c.st == kEmpty || c.gen != gen;
        else if (pass == 1) ok = (c.st == kReady || c.st == kMissing) && !(c.prio == kVisible && c.epoch == epoch);
        else ok = p == kVisible && c.st == kQueued && c.prio == kPrefetch;
        if (ok && c.st != kLoading && (best < 0 || c.lru < e[best].lru)) best = i;
      }
    return best;
  }
};

// The prefetch ring: the tiles a zoom step in (z+1) or out (z-1) will need around the centre
// (world pixel cwx, cwy at zoom z, a w x h screen). Fills out[] with {z, x, y}; returns how many.
struct Key { uint8_t z; int32_t x, y; };
inline int prefetchKeys(uint8_t z, double cwx, double cwy, int w, int h, uint8_t zmin, uint8_t zmax, Key* out, int cap) {
  int n = 0;
  for (int d = 1; d >= -1; d -= 2) {   // in first: that is where a zoom step needs to be sharp
    const int nz = (int)z + d;
    if (nz < (int)zmin || nz > (int)zmax) continue;
    const double s = d > 0 ? 2.0 : 0.5;
    const double cx = cwx * s, cy = cwy * s;
    const long n_tiles = 1L << nz;
    const int32_t x0 = (int32_t)((cx - w / 2) / 256.0), x1 = (int32_t)((cx + w / 2) / 256.0);
    const int32_t y0 = (int32_t)((cy - h / 2) / 256.0), y1 = (int32_t)((cy + h / 2) / 256.0);
    for (int32_t ty = y0; ty <= y1; ++ty)
      for (int32_t tx = x0; tx <= x1; ++tx) {
        if (tx < 0 || ty < 0 || tx >= n_tiles || ty >= n_tiles || n >= cap) continue;
        out[n++] = { (uint8_t)nz, tx, ty };
      }
  }
  return n;
}

}  // namespace apextc
