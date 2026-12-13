// SPDX-License-Identifier: MIT
#pragma once
// APEX Mesh OS - privacy classification of a conversation (pure logic, host-testable).

#include <stdint.h>
#include <string.h>

namespace apex {

enum class Privacy : uint8_t {
  Private = 0,   // LOCK: DM, or channel with a custom (random) key
  Public         // WARNING: anyone can read (Public key, zero key, hashtag/name-derived key)
};

enum class ChannelKeyKind : uint8_t {
  Custom = 0,    // looks random: private
  PublicDefault, // MeshCore's well-known Public channel key
  Zero,          // empty / all-zero key
  NameDerived    // key == sha256("#name") or sha256("name"): anyone who knows the name can read
};

// sha256(dest, dest_len, msg, msg_len) - same signature shape as mesh::Utils::sha256
typedef void (*Sha256Fn)(uint8_t* dest, size_t dest_len, const uint8_t* msg, int msg_len);

// MeshCore public channel PSK, 8b3387e9c5cdea6ac9e5edbaa115cd72
extern const uint8_t PUBLIC_CHANNEL_KEY[16];

// secret: 32 bytes as stored in GroupChannel (16-byte keys are zero padded)
ChannelKeyKind classifyChannelKey(const char* name, const uint8_t* secret, Sha256Fn sha);
inline Privacy channelPrivacy(ChannelKeyKind k) { return k == ChannelKeyKind::Custom ? Privacy::Private : Privacy::Public; }
const char* keyKindLabel(ChannelKeyKind k);

// Builds meshcore://channel/add?name=<urlenc>&secret=<32 hex> (MeshCore app QR format). Returns length.
int buildChannelShareUrl(char* dest, int dest_size, const char* name, const uint8_t* secret16);

// lowercase hex, dest must hold len*2+1
void toHexLower(char* dest, const uint8_t* src, int len);

}  // namespace apex
