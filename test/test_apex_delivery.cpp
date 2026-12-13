// SPDX-License-Identifier: MIT
//
// APEX Mesh OS: host test for the sent-DM delivery table (src/ui-touch/ApexDelivery.h).
// The table only observes MeshCore (queue, TX, echo, ACK) and turns a missing
// ACK into Failed; these are the transitions the chat bubbles show.
//
//   c++ -std=c++17 -Wall -Wextra -I src test/test_apex_delivery.cpp -o /tmp/apexdlv && /tmp/apexdlv

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ui-touch/ApexDelivery.h"

using namespace apex;

static void key(uint8_t* k, uint8_t v) { memset(k, v, DLV_KEY); }

int main() {
  // Happy path: Sending -> Sent -> Repeated -> Delivered (rtt + hops)
  {
    DeliveryTable t;
    uint8_t k[DLV_KEY]; key(k, 0x11);
    t.onQueued(0xA1A1A1A1u, k, 4000, 1000);
    assert(t.find(0xA1A1A1A1u)->st == DState::Sending);
    uint8_t other[DLV_KEY]; key(other, 0x22);
    assert(!t.onTx(other));                                  // someone else's packet
    assert(t.onTx(k) && t.find(0xA1A1A1A1u)->st == DState::Sent);
    assert(!t.onTx(k));                                      // a retransmit does not go back
    assert(t.onEcho(k) && t.find(0xA1A1A1A1u)->st == DState::Repeated);
    t.onEcho(k);
    assert(t.find(0xA1A1A1A1u)->repeats == 2);
    assert(t.onAck(0xA1A1A1A1u, 2300, 2));
    const DEntry* e = t.find(0xA1A1A1A1u);
    assert(e->st == DState::Delivered && e->rtt_ms == 2300 && e->hops == 2);
    char f[96];
    assert(formatDmFoot(f, sizeof f, e, "21:30"));
    assert(strcmp(f, "Delivered 2.3 s, 2 hops \xC2\xB7 21:30") == 0);
    assert(t.tick(10000000) == 0);                          // delivered never times out
  }
  // No ACK: Failed after 3 x est_timeout (min 20 s), reported once
  {
    DeliveryTable t;
    uint8_t k[DLV_KEY]; key(k, 0x33);
    t.onQueued(0xB2u, k, 4000, 0);                           // 3 x 4 s = 12 s -> clamped to 20 s
    t.onTx(k);
    assert(t.tick(19999) == 0);
    assert(t.tick(20000) == 0xB2u);
    assert(t.find(0xB2u)->st == DState::Failed);
    assert(t.tick(30000) == 0);                              // reported once
    char f[96];
    formatDmFoot(f, sizeof f, t.find(0xB2u), "");
    assert(strcmp(f, "Failed: no ACK, tap to retry") == 0);
    // ...and a late ACK still wins
    assert(t.onAck(0xB2u, 25000, 0xFF));
    assert(t.find(0xB2u)->st == DState::Delivered);
    formatDmFoot(f, sizeof f, t.find(0xB2u), "");
    assert(strcmp(f, "Delivered 25.0 s") == 0);              // unknown hops: not shown
  }
  // Wait window bounds
  {
    assert(ackWaitMs(0) == 20000u);
    assert(ackWaitMs(10000) == 30000u);
    assert(ackWaitMs(100000) == 120000u);
  }
  // Direct ACK with zero hops reads "direct"; unknown ACKs are ignored
  {
    DeliveryTable t;
    uint8_t k[DLV_KEY]; key(k, 0x44);
    t.onQueued(0xC3u, k, 1000, 0);
    assert(!t.onAck(0xDEADu, 100, 0));
    assert(!t.onAck(0, 100, 0));
    assert(t.onAck(0xC3u, 900, 0));
    char f[96];
    formatDmFoot(f, sizeof f, t.find(0xC3u), "");
    assert(strcmp(f, "Delivered 0.9 s, direct") == 0);
  }
  // A queued-again ack (same message re-registered) reuses its slot, and the table
  // evicts the oldest when full
  {
    DeliveryTable t;
    uint8_t k[DLV_KEY];
    for (int i = 0; i < DLV_SLOTS + 5; ++i) { key(k, (uint8_t)i); t.onQueued(1000u + i, k, 1000, (uint32_t)i); }
    assert(t.find(1000u) == nullptr);                        // oldest five evicted
    assert(t.find(1004u) == nullptr);
    assert(t.find(1005u) != nullptr && t.find(1000u + DLV_SLOTS + 4) != nullptr);
    const uint32_t g = t.generation();
    key(k, 0x77);
    t.onQueued(1010u, k, 1000, 50);                          // same ack again: no new slot
    assert(t.generation() != g);
    assert(t.find(1010u)->st == DState::Sending);
    t.onQueued(0, k, 1000, 0);                               // ack 0 is never tracked
    assert(t.find(0) == nullptr);
  }
  // Nothing known -> caller keeps wadamesh's own text
  {
    char f[16];
    assert(!formatDmFoot(f, sizeof f, nullptr, ""));
    assert(strcmp(dstateLabel(DState::Repeated), "Repeated") == 0);
  }
  // Sending text, and Repeated text with its count
  {
    DeliveryTable t;
    uint8_t k[DLV_KEY]; key(k, 0x55);
    t.onQueued(0xE5u, k, 1000, 0);
    char f[96];
    formatDmFoot(f, sizeof f, t.find(0xE5u), "09:05");
    assert(strcmp(f, "Sending... \xC2\xB7 09:05") == 0);
    t.onEcho(k);   // an echo before our own logTx (possible ordering) still counts
    formatDmFoot(f, sizeof f, t.find(0xE5u), "");
    assert(strcmp(f, "Repeated (heard 1)") == 0);
  }
  printf("test_apex_delivery: all passed\n");
  return 0;
}
