#pragma once
// APEX Mesh OS 0.4.7: "Heard nearby" (MIT). MyMesh::logRxRaw() hands every received frame here;
// a group packet's first payload byte (the channel hash, sent in the clear) is counted. Nothing is
// decrypted and nothing is sent. The Channels > Discover screen reads the counts.
#include <Arduino.h>
#include "ApexChannels.h"

inline apexch::Heard& apexHeard() { static apexch::Heard h; return h; }
inline void apexHeardFrame(const uint8_t* raw, int len) {
  const int h = apexch::groupHashOf(raw, len);
  if (h >= 0) apexHeard().note((uint8_t)h, millis() / 1000u);
}
