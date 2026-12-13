// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the APEX Mesh OS authors. Ported from APEX Mesh OS v1 (pure logic, host-tested).
#if APEX_EXTRAS || defined(APEX_HOST_TEST)
#include "ApexPrivacy.h"

namespace apex {

const uint8_t PUBLIC_CHANNEL_KEY[16] = {
  0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a, 0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72
};

static bool keyMatchesHashOf(const uint8_t* secret, const char* s, int len, Sha256Fn sha) {
  uint8_t h[16];
  sha(h, sizeof(h), (const uint8_t*) s, len);
  return memcmp(h, secret, 16) == 0;
}

ChannelKeyKind classifyChannelKey(const char* name, const uint8_t* secret, Sha256Fn sha) {
  static const uint8_t zero[16] = {0};
  bool second_half_zero = memcmp(&secret[16], zero, 16) == 0;

  if (second_half_zero && memcmp(secret, zero, 16) == 0) return ChannelKeyKind::Zero;
  if (second_half_zero && memcmp(secret, PUBLIC_CHANNEL_KEY, 16) == 0) return ChannelKeyKind::PublicDefault;

  if (second_half_zero && sha && name && name[0]) {
    int n = strlen(name);
    if (n > 31) n = 31;
    if (keyMatchesHashOf(secret, name, n, sha)) return ChannelKeyKind::NameDerived;   // "#test" or "test" as stored
    // "#" + lowercase name: how the MeshCore app and wadamesh derive hashtag keys
    // ("#Mesh" and "mesh" both join sha256("#mesh")).
    const char* body = name;
    int bn = n;
    while (bn > 0 && *body == '#') { body++; bn--; }
    char tmp[34];
    tmp[0] = '#';
    for (int i = 0; i < bn; i++) tmp[1 + i] = body[i];
    if (keyMatchesHashOf(secret, tmp, bn + 1, sha)) return ChannelKeyKind::NameDerived;
    for (int i = 0; i < bn; i++) { char c = tmp[1 + i]; if (c >= 'A' && c <= 'Z') tmp[1 + i] = (char)(c + 32); }
    if (keyMatchesHashOf(secret, tmp, bn + 1, sha)) return ChannelKeyKind::NameDerived;
  }
  return ChannelKeyKind::Custom;
}

const char* keyKindLabel(ChannelKeyKind k) {
  switch (k) {
    case ChannelKeyKind::Custom:        return "Private key";
    case ChannelKeyKind::PublicDefault: return "Public channel";
    case ChannelKeyKind::Zero:          return "No key";
    case ChannelKeyKind::NameDerived:   return "Hashtag key";
  }
  return "?";
}

void toHexLower(char* dest, const uint8_t* src, int len) {
  static const char* hx = "0123456789abcdef";
  for (int i = 0; i < len; i++) {
    dest[i * 2] = hx[src[i] >> 4];
    dest[i * 2 + 1] = hx[src[i] & 0x0F];
  }
  dest[len * 2] = 0;
}

int buildChannelShareUrl(char* dest, int dest_size, const char* name, const uint8_t* secret16) {
  static const char* prefix = "meshcore://channel/add?name=";
  static const char* hx = "0123456789ABCDEF";
  int i = 0;
  auto put = [&](char c) { if (i < dest_size - 1) dest[i++] = c; };
  for (const char* p = prefix; *p; p++) put(*p);
  for (const unsigned char* p = (const unsigned char*) name; *p; p++) {
    unsigned char c = *p;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      put(c);
    } else if (c == ' ') {
      put('+');
    } else {
      put('%'); put(hx[c >> 4]); put(hx[c & 0x0F]);
    }
  }
  for (const char* p = "&secret="; *p; p++) put(*p);
  char h[33];
  toHexLower(h, secret16, 16);
  for (int k = 0; k < 32; k++) put(h[k]);
  dest[i] = 0;
  return i;
}

}  // namespace apex
#endif  // APEX_EXTRAS
