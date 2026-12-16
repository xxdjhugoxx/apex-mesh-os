// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.7 host tests: the channel directory (Florida built in), hashtag keys and
// channel hashes as MeshCore makes them, "heard nearby" matching, the share URL.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vector>
#include "ApexChannels.h"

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

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
using namespace apexch;

int main() {
  static Entry d[16];
  const int n = parseDir(kFloridaDir, d, 16, realSha256);
  CHECK(n == 6);
  CHECK(!strcmp(d[0].name, "Public") && d[0].kind == kPublic && d[0].hash == 17);
  CHECK(!strcmp(d[1].name, "FloridaMesh") && d[1].kind == kPrivate && d[1].hash == 115);
  CHECK(!strcmp(d[2].name, "#emergency") && d[2].kind == kHashtag && d[2].hash == 104);
  char hx[33];
  toHex(d[2].key, hx);
  CHECK(!strcmp(hx, "e1ad578d25108e344808f30dfdaaf926"));                 // sha256("#emergency")[:16]
  CHECK(!strcmp(d[5].name, "#weekly-mesh-net") && strstr(d[5].purpose, "Mondays 8 PM"));
  CHECK(!strcmp(d[1].source, "areyoumeshingwith.us"));
  // Hashtag rules: lower case, '#' added.
  uint8_t k[16];
  hashtagKey("Test", k, realSha256);
  toHex(k, hx);
  CHECK(!strcmp(hx, "9cd8fcf22a47333b591d96a2b848b73f"));
  char t[32];
  CHECK(hashtagName("Weather", t, sizeof t) && !strcmp(t, "#weather"));
  // Bad lines are skipped.
  Entry e;
  CHECK(!parseLine("Bad|private|1234|x|y", e, realSha256));
  CHECK(!parseLine("Bad|secret|e9a7128005b364ae010dd6330d693fa6|x|y", e, realSha256));
  CHECK(!parseLine("# a comment", e, realSha256));
  CHECK(!parseLine("", e, realSha256));
  CHECK(parseLine("#Local|hashtag||Town chat|me", e, realSha256) && !strcmp(e.name, "#local"));
  // Heard nearby: a group packet (flood, no transport codes, 2-hop path) for #weather.
  Heard hd; hd.clear();
  std::vector<uint8_t> pkt = { (uint8_t)(0x05 << 2 | 0x01), 0x02, 0xAA, 0xBB, 3, 0x11, 0x22, 0x33 };
  const int gh = groupHashOf(pkt.data(), (int)pkt.size());
  CHECK(gh == 3);
  hd.note((uint8_t)gh, 100); hd.note((uint8_t)gh, 160);
  CHECK(hd.count[gh] == 2);
  Guess g = guess((uint8_t)gh, d, n, nullptr, 0, realSha256);
  CHECK(g.dir == 3);                                   // #weather is in the Florida directory
  g = guess((uint8_t)gh, d, 0, nullptr, 0, realSha256);
  CHECK(g.dir < 0 && !strcmp(g.tag, "#weather"));      // without the directory: the common list
  const char* extra[] = { "Broward" };
  uint8_t bk[16]; hashtagKey("broward", bk, realSha256);
  g = guess(channelHash(bk, realSha256), d, 0, extra, 1, realSha256);
  CHECK(g.tag[0] == '#');   // #broward, or a common tag sharing its 1-byte hash
  // Transport-coded flood: 4 more bytes before the path length.
  std::vector<uint8_t> tp = { (uint8_t)(0x05 << 2 | 0x00), 1, 2, 3, 4, 0x00, 0x42, 0x01 };
  CHECK(groupHashOf(tp.data(), (int)tp.size()) == 0x42);
  std::vector<uint8_t> dm = { (uint8_t)(0x02 << 2 | 0x01), 0x00, 0x42 };   // a DM: not a group packet
  CHECK(groupHashOf(dm.data(), (int)dm.size()) == -1);
  std::vector<uint8_t> shortp = { (uint8_t)(0x05 << 2 | 0x01), 0x05, 1, 2 };
  CHECK(groupHashOf(shortp.data(), (int)shortp.size()) == -1);
  hd.age(200, 30);
  CHECK(hd.count[gh] == 0);
  // Share URL.
  char url[128];
  shareUrl(d[1], url, sizeof url);
  CHECK(!strcmp(url, "meshcore://channel/add?name=FloridaMesh&secret=e9a7128005b364ae010dd6330d693fa6"));
  shareUrl(d[2], url, sizeof url);
  { const char* pre = "meshcore://channel/add?name=%23emergency&secret="; CHECK(!strncmp(url, pre, strlen(pre)) && strlen(url) == strlen(pre) + 32); }
  printf("test_apex_channels: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
