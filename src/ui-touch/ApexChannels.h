#pragma once
// APEX Mesh OS 0.4.7: channels in your area (MIT).
//   - a per-state channel directory: name, kind, key (or the hashtag it derives from), purpose,
//     source. On R2 next to the maps catalog (channels/<ST>.txt; channels/<ST>.json for people),
//     plus a built-in copy for Florida.
//   - MeshCore facts used here (checked in MeshCore/src/helpers/BaseChatMesh.cpp and Mesh.h):
//       the Public channel uses the well-known key 8b3387e9c5cdea6ac9e5edbaa115cd72;
//       a hashtag channel's key is the first 16 bytes of sha256("#name");
//       a channel's 1-byte hash is sha256(key)[0] and is the first payload byte of every
//       group packet (PAYLOAD_TYPE_GRP_TXT / GRP_DATA), in the clear.
//   - "Heard nearby": count received group packets per channel hash (passive: nothing is
//     decrypted, nothing is sent) and name the hashes that match the directory or a list of
//     common hashtags. One byte means 1-in-256 collisions: the screen says "probably".
// Pure logic: the caller passes the sha256 (MeshCore's on the device, a host one in tests).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>

namespace apexch {

typedef void (*Sha256Fn)(uint8_t* dest, size_t dest_len, const uint8_t* msg, int msg_len);

enum Kind : uint8_t { kPublic = 0, kPrivate = 1, kHashtag = 2 };

struct Entry {
  char name[32];       // "Public", "FloridaMesh", "#emergency"
  Kind kind;
  uint8_t key[16];     // the 128-bit channel key (derived for hashtags)
  uint8_t hash;        // sha256(key)[0]
  char purpose[72];
  char source[48];
};

inline int hexNib(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}
inline bool hex16(const char* s, uint8_t* out) {
  for (int i = 0; i < 16; ++i) {
    const int a = hexNib(s[2 * i]), b = a < 0 ? -1 : hexNib(s[2 * i + 1]);
    if (a < 0 || b < 0) return false;
    out[i] = (uint8_t)(a << 4 | b);
  }
  return s[32] == 0 || s[32] == '|';
}
inline void toHex(const uint8_t* k, char* out) {   // 33 bytes
  static const char* h = "0123456789abcdef";
  for (int i = 0; i < 16; ++i) { out[2 * i] = h[k[i] >> 4]; out[2 * i + 1] = h[k[i] & 15]; }
  out[32] = 0;
}

// A hashtag name as MeshCore keys it: lower case, with its '#'. "Emergency" -> "#emergency".
inline bool hashtagName(const char* in, char* out, size_t cap) {
  if (!in || !cap) return false;
  size_t k = 0;
  if (in[0] != '#') { if (k + 1 >= cap) return false; out[k++] = '#'; }
  for (const char* q = in; *q && k + 1 < cap; ++q) out[k++] = (char)tolower((unsigned char)*q);
  out[k] = 0;
  return k > 1;
}
inline void hashtagKey(const char* tag, uint8_t* key16, Sha256Fn sha) {
  char t[40];
  hashtagName(tag, t, sizeof t);
  sha(key16, 16, (const uint8_t*)t, (int)strlen(t));
}
inline uint8_t channelHash(const uint8_t* key16, Sha256Fn sha) {
  uint8_t h[1];
  sha(h, 1, key16, 16);
  return h[0];
}

// One directory line: name|kind|key_hex|purpose|source   (kind: public, private, hashtag; the
// key is empty for a hashtag, derived from the name). Lines starting with '#' followed by a
// space, and empty lines, are comments.
inline bool parseLine(const char* line, Entry& e, Sha256Fn sha) {
  if (!line || !line[0] || (line[0] == '#' && line[1] == ' ')) return false;
  const char* f[5] = {};
  size_t len[5] = {};
  const char* p = line;
  for (int i = 0; i < 5; ++i) {
    f[i] = p;
    const char* bar = strchr(p, '|');
    const char* end = bar ? bar : p + strlen(p);
    while (end > p && (end[-1] == '\r' || end[-1] == '\n')) --end;
    len[i] = (size_t)(end - p);
    if (!bar) { for (int j = i + 1; j < 5; ++j) { f[j] = end; len[j] = 0; } break; }
    p = bar + 1;
  }
  if (!len[0] || len[0] >= sizeof e.name || !len[1]) return false;
  memset(&e, 0, sizeof e);
  memcpy(e.name, f[0], len[0]);
  if (!strncmp(f[1], "public", len[1])) e.kind = kPublic;
  else if (!strncmp(f[1], "private", len[1])) e.kind = kPrivate;
  else if (!strncmp(f[1], "hashtag", len[1])) e.kind = kHashtag;
  else return false;
  if (e.kind == kHashtag) {
    char t[sizeof e.name];
    if (!hashtagName(e.name, t, sizeof t)) return false;
    snprintf(e.name, sizeof e.name, "%s", t);
    hashtagKey(e.name, e.key, sha);
  } else {
    if (len[2] != 32) return false;
    char k[33];
    memcpy(k, f[2], 32); k[32] = 0;
    if (!hex16(k, e.key)) return false;
  }
  e.hash = channelHash(e.key, sha);
  const size_t pl = len[3] < sizeof e.purpose - 1 ? len[3] : sizeof e.purpose - 1;
  memcpy(e.purpose, f[3], pl);
  const size_t sl = len[4] < sizeof e.source - 1 ? len[4] : sizeof e.source - 1;
  memcpy(e.source, f[4], sl);
  return true;
}

// The Florida directory built into the firmware (Florida Mesh, areyoumeshingwith.us; same radio
// preset as the T-Deck default for Florida: 910.525 MHz, BW 62.5, SF7, CR5). The same text is
// channels/FL.txt on the map server.
static const char kFloridaDir[] =
  "Public|public|8b3387e9c5cdea6ac9e5edbaa115cd72|The default MeshCore channel: anyone can read it|MeshCore\n"
  "FloridaMesh|private|e9a7128005b364ae010dd6330d693fa6|Florida Mesh statewide chat|areyoumeshingwith.us\n"
  "#emergency|hashtag||Emergencies: keep it clear for real ones|areyoumeshingwith.us\n"
  "#weather|hashtag||Weather reports and alerts|areyoumeshingwith.us\n"
  "#testing|hashtag||Range and radio tests|areyoumeshingwith.us\n"
  "#weekly-mesh-net|hashtag||Weekly net: Mondays 8 PM local (South Florida)|areyoumeshingwith.us\n";

// Common hashtags tried against unknown hashes ("Heard nearby"); state and county names are
// added by the caller from the installed maps.
static const char* const kCommonTags[] = {
  "#emergency", "#weather", "#testing", "#test", "#mesh", "#meshcore", "#general", "#chat",
  "#local", "#help", "#sos", "#news", "#ham", "#offgrid", "#hurricane", "#florida", "#usa",
};
static const int kCommonTagN = (int)(sizeof kCommonTags / sizeof kCommonTags[0]);

// Parse a whole directory text into `out` (up to cap entries). Returns the count.
inline int parseDir(const char* text, Entry* out, int cap, Sha256Fn sha) {
  int n = 0;
  char line[256];
  const char* p = text;
  while (p && *p && n < cap) {
    const char* nl = strchr(p, '\n');
    const size_t l = nl ? (size_t)(nl - p) : strlen(p);
    const size_t c = l < sizeof line - 1 ? l : sizeof line - 1;
    memcpy(line, p, c); line[c] = 0;
    if (parseLine(line, out[n], sha)) ++n;
    p = nl ? nl + 1 : nullptr;
  }
  return n;
}

// ---- Heard nearby --------------------------------------------------------------------------
struct Heard {
  uint16_t count[256];
  uint32_t last_s[256];   // seconds (any clock that only goes forward)
  void clear() { memset(this, 0, sizeof *this); }
  void note(uint8_t hash, uint32_t now_s) { if (count[hash] < 0xFFFF) ++count[hash]; last_s[hash] = now_s; }
  // Forget what was last heard more than `max_age_s` ago (call once a minute or so).
  void age(uint32_t now_s, uint32_t max_age_s) {
    for (int i = 0; i < 256; ++i) if (count[i] && now_s - last_s[i] > max_age_s) { count[i] = 0; last_s[i] = 0; }
  }
};
// What a heard hash probably is: an index into `dir`, or a common hashtag (its name in `tag`),
// or nothing (an unknown, private channel). `own` marks hashes of channels already joined.
struct Guess { int dir = -1; char tag[32] = ""; };
inline Guess guess(uint8_t hash, const Entry* dir, int n, const char* const* extra, int n_extra, Sha256Fn sha) {
  Guess g;
  for (int i = 0; i < n; ++i) if (dir[i].hash == hash) { g.dir = i; return g; }
  for (int pass = 0; pass < 2; ++pass) {
    const char* const* list = pass ? extra : kCommonTags;
    const int m = pass ? n_extra : kCommonTagN;
    for (int i = 0; i < m && list; ++i) {
      uint8_t k[16];
      hashtagKey(list[i], k, sha);
      if (channelHash(k, sha) == hash) { hashtagName(list[i], g.tag, sizeof g.tag); return g; }
    }
  }
  return g;
}
// The group payload's channel hash, from a raw received packet (MeshCore wire format v1): header,
// optional 4-byte transport codes, path length byte, path, then the payload. -1 when it is not a
// group packet or too short.
inline int groupHashOf(const uint8_t* raw, int len) {
  if (!raw || len < 3) return -1;
  const uint8_t route = raw[0] & 0x03, type = (raw[0] >> 2) & 0x0F;
  if (type != 0x05 && type != 0x06) return -1;   // PAYLOAD_TYPE_GRP_TXT / GRP_DATA
  const bool transport = route == 0x00 || route == 0x03;   // ROUTE_TYPE_TRANSPORT_FLOOD / _DIRECT
  const int ps = 1 + (transport ? 4 : 0);
  if (ps >= len) return -1;
  const uint8_t plb = raw[ps];
  const int pay = ps + 1 + (int)(plb & 0x3F) * (int)(((plb >> 6) & 0x03) + 1);
  if (pay >= len) return -1;
  return raw[pay];
}

// The share URL the MeshCore app understands.
inline void shareUrl(const Entry& e, char* out, size_t cap) {
  char hx[33];
  toHex(e.key, hx);
  char nm[64];
  size_t k = 0;
  for (const char* q = e.name; *q && k + 4 < sizeof nm; ++q) {
    const unsigned char c = (unsigned char)*q;
    if (isalnum(c) || c == '-' || c == '_' || c == '.') nm[k++] = (char)c;
    else { snprintf(nm + k, sizeof nm - k, "%%%02X", c); k += 3; }
  }
  nm[k] = 0;
  snprintf(out, cap, "meshcore://channel/add?name=%s&secret=%s", nm, hx);
}

}  // namespace apexch
