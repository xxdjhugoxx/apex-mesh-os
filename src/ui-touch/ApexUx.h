#pragma once
// APEX Mesh OS 0.4.6: the pure parts of the map + UX update (no LVGL, no files), so
// test/test_apex_v046.cpp can run them on the host.
//   - which zoom the map may reach, and which ancestor tile may stand in (overzoom)
//   - the gray overview under the color regions
//   - Locate / Follow / Re-center state machine and the "Locate zoom" setting
//   - the screen brightness owner (auto-dim, screensaver, wake)
//   - the chat privacy chip
// MIT, APEX Mesh OS.
#include <stdint.h>

namespace apexux {

constexpr uint8_t kOverviewMax = 7;    // the world + USA overview map: z0..7
constexpr uint8_t kZoomMax     = 19;   // the UI's deepest level
constexpr uint8_t kZoomMin     = 3;

// ---- Zoom ---------------------------------------------------------------------------
// deepest = the deepest installed level at the map centre (a region's max zoom, 7 where only
// the overview covers it, 0 where nothing does).
// 0.4.8.3 zoom rule (Hugo, 2026-12-18): never enlarged tiles. The map stops at the deepest pack
// covering the centre (state 14, county 16, city 17); with no pack there, at the overview's 7.
// (Online browsing has its own limit: the caller skips this.)
inline uint8_t zoomCap(uint8_t deepest) {
  if (deepest <= kOverviewMax) return kOverviewMax;
  return deepest > kZoomMax ? kZoomMax : deepest;
}
// The bitmask of levels the zoom controls may use (bit z = level z allowed).
inline uint32_t zoomLevels(uint8_t deepest) {
  const uint8_t top = zoomCap(deepest);
  return ((1u << (top + 1)) - 1) & ~((1u << kZoomMin) - 1);
}
// The deepest pack covering a point. get(i, box) fills pack i's box; a pack without bounds
// (has_bounds false) covers everywhere. Same rule as the map's apexPmMaxZoomAt.
struct PackBox { int32_t min_lat_e7, max_lat_e7, min_lon_e7, max_lon_e7; uint8_t max_zoom; bool has_bounds; };
template <class Get>
inline uint8_t deepestAt(int n, int32_t lat_e7, int32_t lon_e7, Get get) {
  uint8_t z = 0;
  for (int i = 0; i < n; ++i) {
    PackBox b;
    get(i, b);
    if (b.has_bounds && (lat_e7 < b.min_lat_e7 || lat_e7 > b.max_lat_e7 || lon_e7 < b.min_lon_e7 || lon_e7 > b.max_lon_e7)) continue;
    if (b.max_zoom > z) z = b.max_zoom;
  }
  return z;
}
// At the limit: the + button is dimmed and a tap says why.
inline bool atZoomLimit(uint8_t z, uint8_t deepest) { return z >= zoomCap(deepest); }
// The zoom after the centre moved (a pan, Go to): past the new limit it steps back to it
// (a county z16 panned into state-only coverage lands on 14); never deeper than before.
inline uint8_t zoomAfterMove(uint8_t z, uint8_t deepest_here) {
  const uint8_t cap = zoomCap(deepest_here);
  return z > cap ? cap : z;
}

// Overzoom: may tile z be drawn enlarged from an ancestor at level src_z? 0.4.8.3 zoom rule:
// never. A gap (a pan across a pack's edge) shows the light "Not downloaded" pattern, which
// says what it is; an enlarged tile looks like real detail and is not.
inline bool overzoomSourceOk(uint8_t, uint8_t) { return false; }

// Archive order at low zoom: the gray overview wins over a region for a tile that is not
// entirely inside that region (a state pack's z5 tile is mostly empty outside the state).
inline bool overviewFirst(uint8_t z, bool tile_inside_region) { return z <= kOverviewMax && !tile_inside_region; }

// The overview is drawn gray: luminance, lifted and squeezed into a calm light-gray band, so
// the downloaded regions (full color) stand out. 0..255 in, 0..255 out.
inline uint8_t overviewGray(uint8_t r, uint8_t g, uint8_t b) {
  const uint32_t y = (77u * r + 150u * g + 29u * b) >> 8;   // BT.601 luma
  return (uint8_t)(92u + y * 140u / 255u);                     // 92..232
}

// ---- Locate zoom (Settings > Offline maps > Locate zoom) ------------------------------
enum LocateZoom : uint8_t { kClose = 0, kMedium = 1, kFar = 2 };
// 0.4.8.3: Close = the most detail here (the zoom limit: a state 14, a county 16, a city 17).
// Medium = the town (13). Far = the area (11). Always capped by the zoom limit, never enlarged.
inline uint8_t locateZoom(uint8_t choice, uint8_t deepest) {
  const uint8_t cap = zoomCap(deepest);
  uint8_t want = choice == kFar ? 11 : choice == kMedium ? 13 : cap;
  if (want > cap) want = cap;
  if (want < kZoomMin) want = kZoomMin;
  return want;
}
inline const char* locateZoomName(uint8_t choice) {
  return choice == kFar ? "Far" : choice == kMedium ? "Medium" : "Close";
}

// ---- Locate / Follow / Re-center -----------------------------------------------------
// Google-Maps style: Locate centres on me and turns Follow on. Any drag or zoom by hand
// turns Follow off and shows Re-center; Re-center centres on me and turns Follow back on.
// With Follow off the map never moves by itself.
struct Follow {
  bool on = false;          // the map keeps me centred
  bool recenter = false;    // the blue Re-center button shows
  bool gray = false;        // the last Locate used the hand-set mark / last fix (no live fix)

  // Locate (or Re-center). has_live: a GPS fix; has_other: a mark or a last fix.
  // Returns false when there is nowhere to go (the caller says so).
  bool locate(bool has_live, bool has_other) {
    if (!has_live && !has_other) return false;
    gray = !has_live;
    on = has_live;            // following a mark that never moves means nothing: just centre
    recenter = false;
    return true;
  }
  // A drag, a zoom step, a pan key, a Go to jump: the user moved the map.
  void manual(bool has_pos) {
    on = false;
    recenter = has_pos;
  }
  // Should a new position move the map? Only while following, at least `min_m` away.
  bool shouldMove(double dist_m, double min_m = 5.0) const { return on && dist_m >= min_m; }
  // A fix came (or went): a gray locate becomes a live follow only by a new Locate tap.
  void fixLost() { if (on) { on = false; recenter = true; } }
};

// ---- Screen brightness ----------------------------------------------------------------
// One owner of the backlight. The user's level (NVS) is what the screen shows whenever it
// is on, except: the screensaver and idle dimming lower it ONLY when Auto-dim is on.
// Wake, unlock and the screensaver ending always go back to the user's level.
enum DimAfter : uint8_t { kDim30s = 0, kDim1m = 1, kDim2m = 2, kDim5m = 3, kDimNever = 4 };
inline uint32_t dimAfterMs(uint8_t d) {
  switch (d) {
    case kDim30s: return 30000u;
    case kDim1m:  return 60000u;
    case kDim2m:  return 120000u;
    case kDim5m:  return 300000u;
    default:      return 0;   // never
  }
}
constexpr uint8_t kSsaverDimPct = 40;
constexpr uint8_t kIdleDimPct   = 30;
struct Dim {
  uint8_t user = 100;       // the user's level, 5..100
  bool    autodim = false;  // Hugo: off (100%, never dimmed)
  uint8_t after = kDimNever;
  // The level the backlight should be at. screen_on: lit at all (off = 0 is handled by the
  // screen-off code, not here). idle_ms: since the last input.
  uint8_t target(bool screen_on, bool ssaver_on, uint32_t idle_ms) const {
    const uint8_t u = user < 5 ? 5 : (user > 100 ? 100 : user);
    if (!screen_on) return u;   // remembered for the wake
    if (!autodim) return u;
    if (ssaver_on) return u < kSsaverDimPct ? u : kSsaverDimPct;
    const uint32_t ms = dimAfterMs(after);
    if (ms && idle_ms >= ms) return u < kIdleDimPct ? u : kIdleDimPct;
    return u;
  }
};

// ---- Chat privacy chip ----------------------------------------------------------------
// state: 0 private DM, 1 private channel, 2 public channel, 3 hashtag channel.
struct Chip { const char* text; bool warn; const char* help; };
inline Chip privacyChip(int state) {
  switch (state) {
    case 0:  return { "Private", false, "Direct message: end-to-end encrypted. Only this contact can read it." };
    case 1:  return { "Private", false, "Private channel: only people with this channel's key can read it." };
    case 3:  return { "Hashtag", true,  "Hashtag channel: anyone who knows the name can read it. Don't share private info." };
    default: return { "Public",  true,  "Anyone on the mesh can read this channel. Don't share private info." };
  }
}

// ---- GPS details (basic) --------------------------------------------------------------
// Horizontal accuracy from HDOP: about 2.5 m of user-range error per unit of HDOP (a typical
// single-band L1 receiver). hdop10 in tenths; 255 / 0 = not reported -> 0 (unknown).
inline uint32_t accuracyFt(int hdop10) {
  if (hdop10 <= 0 || hdop10 >= 255) return 0;
  const double m = hdop10 / 10.0 * 2.5;
  return (uint32_t)(m * 3.28084 + 0.5);
}
inline const char* compass8(double deg) {
  static const char* const k8[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
  if (deg != deg) return "";
  while (deg < 0) deg += 360.0;
  return k8[((int)((deg + 22.5) / 45.0)) & 7];
}

}  // namespace apexux
