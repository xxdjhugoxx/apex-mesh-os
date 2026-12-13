// SPDX-License-Identifier: MIT
//
// APEX Mesh OS: host test for the channel privacy classifier and the channel
// share URL (src/ui-touch/ApexPrivacy.*). Ported from APEX v1's gtest suite,
// plus the lowercase hashtag rule the MeshCore app and wadamesh use.
//
//   c++ -std=c++17 -Wall -Wextra -I src test/test_apex_privacy.cpp -o /tmp/apexpriv && /tmp/apexpriv

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#define APEX_HOST_TEST 1
#include "ui-touch/ApexPrivacy.cpp"   // pure logic, compiled right here

using namespace apex;

namespace {
const uint32_t K[64] = {
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,0xd807aa98,0x12835b01,
  0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,
  0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,
  0x06ca6351,0x14292967,0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,0x19a4c116,0x1e376c08,
  0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,
  0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
void realSha256(uint8_t* dest, size_t dest_len, const uint8_t* msg, int msg_len) {
  uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
  std::vector<uint8_t> m(msg, msg + msg_len);
  uint64_t bits = (uint64_t) msg_len * 8;
  m.push_back(0x80);
  while (m.size() % 64 != 56) m.push_back(0);
  for (int i = 7; i >= 0; i--) m.push_back((uint8_t)(bits >> (i * 8)));
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (m[off+i*4] << 24) | (m[off+i*4+1] << 16) | (m[off+i*4+2] << 8) | m[off+i*4+3];
    for (int i = 16; i < 64; i++) {
      uint32_t s0 = rotr(w[i-15],7) ^ rotr(w[i-15],18) ^ (w[i-15] >> 3);
      uint32_t s1 = rotr(w[i-2],17) ^ rotr(w[i-2],19) ^ (w[i-2] >> 10);
      w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for (int i = 0; i < 64; i++) {
      uint32_t S1 = rotr(e,6) ^ rotr(e,11) ^ rotr(e,25);
      uint32_t ch = (e & f) ^ (~e & g);
      uint32_t t1 = hh + S1 + ch + K[i] + w[i];
      uint32_t S0 = rotr(a,2) ^ rotr(a,13) ^ rotr(a,22);
      uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      uint32_t t2 = S0 + mj;
      hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
  }
  uint8_t out[32];
  for (int i = 0; i < 8; i++) { out[i*4]=h[i]>>24; out[i*4+1]=h[i]>>16; out[i*4+2]=h[i]>>8; out[i*4+3]=h[i]; }
  memcpy(dest, out, dest_len < 32 ? dest_len : 32);
}

}  // namespace

int main() {
  // SHA-256 sanity ("abc")
  {
    uint8_t h[32];
    realSha256(h, 32, (const uint8_t*)"abc", 3);
    char hex[65]; toHexLower(hex, h, 32);
    assert(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
  }
  // MeshCore's Public key is public, whatever the channel is called
  {
    uint8_t secret[32] = {0};
    memcpy(secret, PUBLIC_CHANNEL_KEY, 16);
    assert(classifyChannelKey("Public", secret, realSha256) == ChannelKeyKind::PublicDefault);
    assert(channelPrivacy(classifyChannelKey("Anything", secret, realSha256)) == Privacy::Public);
  }
  // Hashtag keys (sha256("#name")[:16]) are public: #test -> 9cd8fcf2...
  {
    const uint8_t k[16] = {0x9c,0xd8,0xfc,0xf2,0x2a,0x47,0x33,0x3b,0x59,0x1d,0x96,0xa2,0xb8,0x48,0xb7,0x3f};
    uint8_t secret[32] = {0};
    memcpy(secret, k, 16);
    assert(classifyChannelKey("#test", secret, realSha256) == ChannelKeyKind::NameDerived);
    assert(classifyChannelKey("test", secret, realSha256) == ChannelKeyKind::NameDerived);    // stored without '#'
    assert(classifyChannelKey("#Test", secret, realSha256) == ChannelKeyKind::NameDerived);   // key from the lowercase name
    assert(classifyChannelKey("TEST", secret, realSha256) == ChannelKeyKind::NameDerived);
    assert(classifyChannelKey("##test", secret, realSha256) == ChannelKeyKind::NameDerived);
    assert(classifyChannelKey("other", secret, realSha256) == ChannelKeyKind::Custom);
  }
  // Zero key is public; a random key is private
  {
    uint8_t secret[32] = {0};
    assert(classifyChannelKey("x", secret, realSha256) == ChannelKeyKind::Zero);
    for (int i = 0; i < 16; i++) secret[i] = (uint8_t)(i * 37 + 11);
    assert(classifyChannelKey("Family", secret, realSha256) == ChannelKeyKind::Custom);
    assert(channelPrivacy(ChannelKeyKind::Custom) == Privacy::Private);
    // a 32-byte (256-bit) key is never one of the well-known 128-bit ones
    uint8_t big[32]; for (int i = 0; i < 32; i++) big[i] = (uint8_t)(i + 1);
    assert(classifyChannelKey("Family", big, realSha256) == ChannelKeyKind::Custom);
  }
  // Share URL: the MeshCore app's QR format
  {
    char url[160];
    buildChannelShareUrl(url, sizeof(url), "Public", PUBLIC_CHANNEL_KEY);
    assert(strcmp(url, "meshcore://channel/add?name=Public&secret=8b3387e9c5cdea6ac9e5edbaa115cd72") == 0);
    buildChannelShareUrl(url, sizeof(url), "My Fam#1", PUBLIC_CHANNEL_KEY);
    assert(strcmp(url, "meshcore://channel/add?name=My+Fam%231&secret=8b3387e9c5cdea6ac9e5edbaa115cd72") == 0);
    char small[20];
    const int n = buildChannelShareUrl(small, sizeof(small), "Public", PUBLIC_CHANNEL_KEY);   // truncates, never overflows
    assert(n == (int)sizeof(small) - 1 && small[sizeof(small) - 1] == '\0');
  }
  printf("test_apex_privacy: all passed\n");
  return 0;
}
