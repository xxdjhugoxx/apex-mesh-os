// SPDX-License-Identifier: MIT
// APEX Mesh OS - per-message delivery status for sent direct messages.
//
// Pure logic, header-only, host-testable (test/test_apex_delivery.cpp). It only
// OBSERVES what MeshCore already does: a message was queued (expected ACK +
// packet hash), the packet went on air (Dispatcher::logTx), a repeater echo of it
// was heard (wadamesh's retry observer), its ACK arrived (MyMesh::processAck).
// It never sends, retries, or changes packets / crypto / ACK handling. wadamesh's
// own firmware retry train (CompanionRetryPolicy) stays in charge of resending;
// this table just turns "no ACK after the app-style wait" into Failed so the
// bubble offers the existing tap-to-resend.
//
//   Sending   -> handed to MeshCore, not on air yet
//   Sent      -> transmitted at least once
//   Repeated  -> a repeater re-broadcast of our packet was heard
//   Delivered -> ACK matched (round trip + hops recorded); a late ACK still wins
//   Failed    -> no ACK within the wait (3 x MeshCore's est_timeout, 20..120 s)
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace apex {

enum class DState : uint8_t { None = 0, Sending, Sent, Repeated, Delivered, Failed };

static const int DLV_KEY = 8;     // == MAX_HASH_SIZE (packet hash bytes)
static const int DLV_SLOTS = 24;  // recent sent DMs tracked (RAM only)

struct DEntry {
  bool used;
  DState st;
  uint32_t ack;            // expected ACK (MeshCore's 4-byte CRC)
  uint8_t key[DLV_KEY];    // packet hash of the TXT_MSG (retry key)
  uint32_t queued_ms;
  uint32_t deadline_ms;
  uint32_t rtt_ms;         // ACK round trip (Delivered)
  uint8_t hops;            // hops the ACK came back over; 0xFF = unknown
  uint8_t repeats;         // echoes heard
  uint32_t seq;            // age for slot reuse
};

// How long to wait for an ACK before calling it Failed: the phone app's three
// attempts of est_timeout each, never less than 20 s, never more than 2 min.
inline uint32_t ackWaitMs(uint32_t est_timeout) {
  uint32_t w = est_timeout * 3u;
  if (w < 20000u) w = 20000u;
  if (w > 120000u) w = 120000u;
  return w;
}

inline const char* dstateLabel(DState s) {
  switch (s) {
    case DState::Sending:   return "Sending";
    case DState::Sent:      return "Sent";
    case DState::Repeated:  return "Repeated";
    case DState::Delivered: return "Delivered";
    case DState::Failed:    return "Failed";
    default:                return "";
  }
}

class DeliveryTable {
  DEntry _e[DLV_SLOTS];
  uint32_t _seq = 0;
  uint32_t _gen = 0;   // bumps on every visible change (UI redraw trigger)

  static bool reached(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }
  DEntry* byKey(const uint8_t* key) {
    if (!key) return nullptr;
    for (auto& e : _e) if (e.used && memcmp(e.key, key, DLV_KEY) == 0) return &e;
    return nullptr;
  }

public:
  DeliveryTable() { clear(); }
  void clear() { memset(_e, 0, sizeof(_e)); _seq = 0; _gen++; }
  uint32_t generation() const { return _gen; }

  // sendMessage() succeeded: ack + packet hash are known, packet is queued.
  void onQueued(uint32_t ack, const uint8_t* key, uint32_t est_timeout, uint32_t now) {
    if (ack == 0) return;
    DEntry* slot = nullptr;
    for (auto& e : _e) if (e.used && e.ack == ack) { slot = &e; break; }   // same message re-queued
    if (!slot) for (auto& e : _e) if (!e.used) { slot = &e; break; }
    if (!slot) {   // evict the oldest
      slot = &_e[0];
      for (auto& e : _e) if (e.seq < slot->seq) slot = &e;
    }
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->st = DState::Sending;
    slot->ack = ack;
    if (key) memcpy(slot->key, key, DLV_KEY);
    slot->queued_ms = now;
    slot->deadline_ms = now + ackWaitMs(est_timeout);
    slot->hops = 0xFF;
    slot->seq = ++_seq;
    _gen++;
  }

  // Dispatcher::logTx for a packet with this hash.
  bool onTx(const uint8_t* key) {
    DEntry* e = byKey(key);
    if (!e || e->st != DState::Sending) return false;
    e->st = DState::Sent;
    _gen++;
    return true;
  }

  // A repeater re-broadcast of our packet was heard.
  bool onEcho(const uint8_t* key) {
    DEntry* e = byKey(key);
    if (!e) return false;
    if (e->repeats < 255) e->repeats++;
    if (e->st == DState::Sending || e->st == DState::Sent) e->st = DState::Repeated;
    _gen++;
    return true;
  }

  // ACK matched. Late ACKs (after Failed) still flip to Delivered.
  bool onAck(uint32_t ack, uint32_t rtt_ms, uint8_t hops) {
    if (ack == 0) return false;
    for (auto& e : _e) {
      if (!e.used || e.ack != ack) continue;
      if (e.st == DState::Delivered) return true;
      e.st = DState::Delivered;
      e.rtt_ms = rtt_ms;
      e.hops = hops;
      _gen++;
      return true;
    }
    return false;
  }

  // Call often. Returns the ACK of ONE message that just timed out (0 if none).
  uint32_t tick(uint32_t now) {
    for (auto& e : _e) {
      if (!e.used) continue;
      if (e.st == DState::Sending || e.st == DState::Sent || e.st == DState::Repeated) {
        if (reached(now, e.deadline_ms)) {
          e.st = DState::Failed;
          _gen++;
          return e.ack;
        }
      }
    }
    return 0;
  }

  const DEntry* find(uint32_t ack) const {
    if (ack == 0) return nullptr;
    for (auto& e : _e) if (e.used && e.ack == ack) return &e;
    return nullptr;
  }
};

// Bubble foot text for a sent DM. Returns false when the table knows nothing
// (the caller keeps wadamesh's own text).
inline bool formatDmFoot(char* out, size_t cap, const DEntry* e, const char* ts) {
  if (!out || cap == 0) return false;
  out[0] = '\0';
  if (!e) return false;
  const char* sep = (ts && ts[0]) ? " \xC2\xB7 " : "";
  if (!ts) ts = "";
  switch (e->st) {
    case DState::Sending:
      snprintf(out, cap, "Sending...%s%s", sep, ts);
      return true;
    case DState::Sent:
      snprintf(out, cap, "Sent, waiting for ACK%s%s", sep, ts);
      return true;
    case DState::Repeated:
      snprintf(out, cap, "Repeated (heard %u)%s%s", (unsigned)e->repeats, sep, ts);
      return true;
    case DState::Delivered: {
      char hop[16] = "";
      if (e->hops == 0) snprintf(hop, sizeof hop, ", direct");
      else if (e->hops != 0xFF) snprintf(hop, sizeof hop, ", %u hop%s", (unsigned)e->hops, e->hops == 1 ? "" : "s");
      snprintf(out, cap, "Delivered %u.%u s%s%s%s", (unsigned)(e->rtt_ms / 1000),
               (unsigned)((e->rtt_ms % 1000) / 100), hop, sep, ts);
      return true;
    }
    case DState::Failed:
      snprintf(out, cap, "Failed: no ACK, tap to retry");
      return true;
    default:
      return false;
  }
}

// The single table the firmware writes (MyMesh) and the UI reads (same loop task).
DeliveryTable& deliveryTable();

}  // namespace apex
