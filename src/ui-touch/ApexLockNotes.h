// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.1: the lock screen's notification list (at most 3, newest first).
//
// Two sources: unread conversations (a DM or a channel, from the inbox) and events the
// firmware raises (a team member's alert, low battery, a map download that finished).
// Events are kept here in a small ring; the lock screen merges them with the unread
// conversations by time and shows the newest three. Pure logic, host-tested in
// test/test_apex_v041.cpp.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace apexnotes {

enum Kind : uint8_t { kDm = 0, kChannel = 1, kTeam = 2, kBattery = 3, kMapDone = 4 };

struct Note {
  Kind     kind = kDm;
  uint32_t ts = 0;        // when (device clock, seconds); newer is larger
  uint32_t seq = 0;       // order of arrival, breaks ties
  int16_t  thread = -1;   // inbox thread to open (kDm / kChannel), else -1
  char     title[28] = "";
  char     text[56] = "";
};

inline void set(Note& n, Kind k, uint32_t ts, const char* title, const char* text, int thread = -1) {
  n.kind = k;
  n.ts = ts;
  n.thread = (int16_t)thread;
  snprintf(n.title, sizeof n.title, "%s", title ? title : "");
  snprintf(n.text, sizeof n.text, "%s", text ? text : "");
  for (char* q = n.text; *q; ++q) if (*q == '\n' || *q == '\r' || *q == '\t') *q = ' ';
}

// Newer first: by time, then by arrival.
inline bool newer(const Note& a, const Note& b) {
  return a.ts != b.ts ? a.ts > b.ts : a.seq > b.seq;
}

class Feed {
 public:
  static constexpr int kCap = 8;
  void clear() { _n = 0; _gen++; }
  // Adds an event; a repeat of the newest same-kind event with the same title replaces it
  // (a battery that stays low, a second alert from the same member).
  void push(Kind k, uint32_t ts, const char* title, const char* text) {
    Note n;
    set(n, k, ts, title, text);
    n.seq = ++_seq;
    for (int i = 0; i < _n; ++i)
      if (_e[i].kind == k && !strcmp(_e[i].title, n.title)) { _e[i] = n; _gen++; return; }
    if (_n < kCap) _e[_n++] = n;
    else {
      int old = 0;
      for (int i = 1; i < _n; ++i) if (newer(_e[old], _e[i])) old = i;
      _e[old] = n;
    }
    _gen++;
  }
  int count() const { return _n; }
  const Note& at(int i) const { return _e[i]; }
  uint32_t gen() const { return _gen; }   // changes on every push / clear (redraw guard)
 private:
  Note _e[kCap];
  int _n = 0;
  uint32_t _seq = 0;
  uint32_t _gen = 0;
};

// The newest `cap` of events + conversations, newest first. Returns how many.
inline int newest(const Feed& events, const Note* convs, int nconv, Note* out, int cap) {
  int k = 0;
  auto add = [&](const Note& n) {
    if (cap <= 0) return;
    if (k < cap) { out[k++] = n; }
    else {
      int old = 0;
      for (int i = 1; i < k; ++i) if (newer(out[old], out[i])) old = i;
      if (newer(n, out[old])) out[old] = n; else return;
    }
  };
  for (int i = 0; i < events.count(); ++i) add(events.at(i));
  for (int i = 0; i < nconv; ++i) add(convs[i]);
  for (int i = 1; i < k; ++i)
    for (int j = i; j > 0 && newer(out[j], out[j - 1]); --j) { Note x = out[j]; out[j] = out[j - 1]; out[j - 1] = x; }
  return k;
}

}  // namespace apexnotes
