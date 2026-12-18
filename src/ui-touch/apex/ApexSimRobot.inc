// SPDX-License-Identifier: MIT
// APEX Mesh OS 0.4.8: the simulator robot (WADA_WEB only; nothing of it is in the firmware).
// Included from UITask.cpp after ApexUsb.inc. Driven by scripts/apex/robot.sh.
//
//   APEX_ROBOT=walk     press every visible button / switch / field / tab once per screen (by its
//                       text), go back (Esc, then the bottom tabs) when a screen is done
//   APEX_ROBOT=monkey   seeded random taps, holds, drags, keys, Esc, tab switches, sleep/wake; never
//                       Restart / Power off / Format / Shut down / Reboot / Factory / Erase / Wipe
//   APEX_ROBOT_SEED=N   the random seed (a failure replays with the same seed)
//   APEX_ROBOT_SEC=N    how long (seconds of run time), then "[robot] DONE" and exit(0)
//   APEX_ROBOT_SLEEP=1  also put the screen to sleep and wake it every ~45 s
//   APEX_ROBOT=soak     0.4.8.3: the T-Deck left on (with APEX_SIM_TIME_SCALE=N the device clocks run N
//                       times fast: 12 h of timers in minutes). Every real ~2 s an Esc, now and then the
//                       Map / Channels / Home tabs. APEX_ROBOT_SEC is REAL seconds here. Reports:
//                       [robot] soak hour <h> heap <KB>   each device hour
//                       [robot] FAIL loop blocked ...      no loop pass for 2 real seconds
//                       [robot] FAIL heap grew ...         more than 4 MB from device hour 2 to the end
//
// What it reports on stdout (robot.sh turns these into pass / fail):
//   [robot] FAIL text "<label>"   an upstream name (Kaj, wadamesh, MESHCOMOD; not the GPL credit) or a
//                                  LAN address shown to the user, or a 0,0 position
//   [robot] FAIL stuck <screen>    nothing to tap and Esc does not leave, for 8 s
//   [robot] WARN clipped|overlap|noeffect|errnoaction ...   for review, not a failure
//   [robot] beat <steps> <screen>  every 2 s (robot.sh: no beat for 20 s = a hang)
// The wizard reopening, crashes and hangs are found by robot.sh from the [setup] lines, the exit
// status and the beats.
#if defined(WADA_WEB) && APEX_EXTRAS
#include <set>
#include <string>
#include <vector>
#include <cstdlib>
void webPointer(bool down, int x, int y);   // web/platform/WebTouch.cpp
void webKeyPush(int code);                  // web/platform/WebKeyboard.cpp
extern "C" unsigned long wadaRealMillis(void);   // web/compat/src/arduino_host.cpp (unscaled)
// Bytes in use: AddressSanitizer's own count when the simulator runs under it (mallinfo reads 0
// there), else glibc's.
#include <malloc.h>
extern "C" size_t __sanitizer_get_current_allocated_bytes() __attribute__((weak));
static size_t apexRobotHeap() {
  if (__sanitizer_get_current_allocated_bytes) return __sanitizer_get_current_allocated_bytes();
  return (size_t)mallinfo2().uordblks;
}
#define APEX_ROBOT_HEAP() apexRobotHeap()

namespace apexrobot {
static uint32_t s_rng = 1;
static uint32_t rnd() { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static uint32_t rnd(uint32_t n) { return n ? rnd() % n : 0; }

struct Cand { lv_obj_t* o; lv_area_t a; std::string sig; };

static bool interactive(lv_obj_t* o) {
  if (!lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE)) return false;
  if (lv_obj_has_state(o, LV_STATE_DISABLED)) return false;
  if (lv_obj_check_type(o, &lv_btn_class) || lv_obj_check_type(o, &lv_switch_class) ||
      lv_obj_check_type(o, &lv_checkbox_class) || lv_obj_check_type(o, &lv_dropdown_class) ||
      lv_obj_check_type(o, &lv_slider_class) || lv_obj_check_type(o, &lv_textarea_class) ||
      lv_obj_check_type(o, &lv_btnmatrix_class) || lv_obj_check_type(o, &lv_roller_class))
    return true;
  return o->spec_attr && o->spec_attr->event_dsc_cnt > 0;   // a plain object with a click handler (rows, tiles)
}
// The first label text under o (the button's caption), for signatures and messages.
static void firstText(lv_obj_t* o, std::string& out, int depth = 0) {
  if (!out.empty() || depth > 4) return;
  if (lv_obj_check_type(o, &lv_label_class)) { const char* t = lv_label_get_text(o); if (t && t[0]) out = t; return; }
  if (lv_obj_check_type(o, &lv_textarea_class)) { out = "[field]"; return; }
  const uint32_t n = lv_obj_get_child_cnt(o);
  for (uint32_t i = 0; i < n && out.empty(); ++i) firstText(lv_obj_get_child(o, i), out, depth + 1);
}
// Would a tap at the middle of `vis` reach o (or something inside it)? Not when a keyboard,
// a sheet or a toast covers it.
static bool onTop(lv_obj_t* o, const lv_area_t& vis) {
  lv_point_t p = {(lv_coord_t)((vis.x1 + vis.x2) / 2), (lv_coord_t)((vis.y1 + vis.y2) / 2)};
  lv_obj_t* hit = lv_indev_search_obj(lv_layer_sys(), &p);
  if (!hit) hit = lv_indev_search_obj(lv_layer_top(), &p);
  if (!hit) hit = lv_indev_search_obj(lv_scr_act(), &p);
  for (lv_obj_t* h = hit; h; h = lv_obj_get_parent(h)) if (h == o) return true;
  return false;
}
static void collect(lv_obj_t* o, const lv_area_t& clip, std::vector<Cand>& v) {
  if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
  lv_area_t a; lv_obj_get_coords(o, &a);
  lv_area_t vis;
  if (!_lv_area_intersect(&vis, &a, &clip)) return;
  if (lv_area_get_width(&vis) >= 6 && lv_area_get_height(&vis) >= 6 && interactive(o) && onTop(o, vis)) {
    Cand c{o, vis, ""};
    firstText(o, c.sig);
    if (c.sig.size() > 40) c.sig.resize(40);
    char pos[24]; snprintf(pos, sizeof pos, "@%d,%d", (int)(a.x1 / 16), (int)(a.y1 / 16));
    if (c.sig.empty()) c.sig = pos;
    v.push_back(c);
  }
  const uint32_t n = lv_obj_get_child_cnt(o);
  for (uint32_t i = 0; i < n; ++i) collect(lv_obj_get_child(o, i), vis, v);
}
// The layer the user can touch: a modal on the top layer covers the screen under it.
// The topmost visible child of the top layer that covers most of the screen (a modal, the
// wizard, a full-screen page), or null.
static lv_obj_t* bigOverlay() {
  lv_obj_t* top = lv_layer_top();
  for (int i = (int)lv_obj_get_child_cnt(top) - 1; i >= 0; --i) {
    lv_obj_t* c = lv_obj_get_child(top, i);
    if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
    lv_area_t a; lv_obj_get_coords(c, &a);
    if ((int32_t)lv_area_get_width(&a) * lv_area_get_height(&a) >= 320 * 240 / 2) return c;
  }
  return nullptr;
}
// The layer the user can touch: a big overlay covers the screen under it; small ones (the
// keyboard, a toast) are touched together with the screen.
static lv_obj_t* activeRoot() { return bigOverlay() ? lv_layer_top() : lv_scr_act(); }
static std::string screenName() {
  if (lv_obj_t* o = bigOverlay()) {
    std::string t; firstText(o, t);
    return "overlay:" + t.substr(0, 30);
  }
  char b[32]; snprintf(b, sizeof b, "tab%d", (int)getActiveTab());
  return b;
}

// ---- text checks ----
static std::set<std::string> s_reported;
static void report(const char* kind, const std::string& what) {
  std::string k = std::string(kind) + "|" + what;
  if (!s_reported.insert(k).second) return;
  printf("[robot] %s %s \"%s\"\n", strncmp(kind, "WARN", 4) ? "FAIL" : "WARN", kind + (strncmp(kind, "WARN", 4) ? 0 : 5), what.c_str());
  fflush(stdout);
}
static bool icontains(const std::string& s, const char* w) {
  std::string a = s; for (auto& c : a) c = (char)tolower((unsigned char)c);
  return a.find(w) != std::string::npos;
}
static void scanText(lv_obj_t* o, int depth = 0) {
  if (!o || depth > 40 || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
  const char* t = nullptr;
  if (lv_obj_check_type(o, &lv_label_class)) t = lv_label_get_text(o);
  else if (lv_obj_check_type(o, &lv_textarea_class)) t = lv_textarea_get_text(o);
  // The owner's saved node name in upgrade data (older simulators' demo default) is user data.
  static const char* own = getenv("APEX_ROBOT_OWN_NAME");
  if (t && t[0] && own && own[0] && strstr(t, own)) t = nullptr;
  if (t && t[0]) {
    std::string s(t);
    const bool credit = icontains(s, "gpl") || icontains(s, "based on") || icontains(s, "license");
    if (!credit) {
      static const char* kUp[] = {"wadamesh", "kaj ", "kaj t-deck", "meshcomod"};
      for (const char* w : kUp) {
        if (!icontains(s, w)) continue;
        std::string low = s; for (auto& c : low) c = (char)tolower((unsigned char)c);
        const size_t at = low.find(w), from = at > 30 ? at - 30 : 0;
        std::string ctx = s.substr(from, 70);
        for (auto& c : ctx) if (c == '\n') c = '|';
        report("text", std::string(w) + " in: " + ctx);
        break;
      }
    }
    if (s.find("192.168.") != std::string::npos && s.find("192.168.x.x") == std::string::npos) report("lan", s.substr(0, 80));
    if (s.find("0.000000, 0.000000") != std::string::npos || s.find("0.0000, 0.0000") != std::string::npos) report("zero-position", s.substr(0, 80));
    // Text cut off: a wrapped label taller than a parent that does not scroll.
    lv_obj_t* p = lv_obj_get_parent(o);
    if (p && !lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE)) {
      lv_area_t a, pa; lv_obj_get_coords(o, &a); lv_obj_get_coords(p, &pa);
      const bool parent_on_screen = pa.x1 >= 0 && pa.y1 >= 0 && pa.x2 <= 319 && pa.y2 <= 239;
      const bool wraps = lv_obj_check_type(o, &lv_label_class) && lv_label_get_long_mode(o) == LV_LABEL_LONG_WRAP;
      if (parent_on_screen && wraps && (a.y2 > pa.y2 + 2 || a.x2 > pa.x2 + 2)) report("WARN clipped", s.substr(0, 60));
    }
    const std::string l = s;
    if ((icontains(l, "error") || icontains(l, "failed") || icontains(l, "could not")) && p) {
      std::vector<Cand> c; lv_area_t big = {0, 0, 4000, 4000};
      collect(lv_obj_get_parent(p) ? lv_obj_get_parent(p) : p, big, c);
      if (c.empty()) report("WARN errnoaction", s.substr(0, 60));
    }
  }
  const uint32_t n = lv_obj_get_child_cnt(o);
  for (uint32_t i = 0; i < n; ++i) scanText(lv_obj_get_child(o, i), depth + 1);
}
// A cheap picture of what is on screen: object count, texts and states.
static uint32_t treeHash(lv_obj_t* o, int depth = 0) {
  if (!o || depth > 40 || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return 0;
  uint32_t h = 2166136261u ^ (uint32_t)lv_obj_get_state(o) ^ (uint32_t)lv_obj_get_child_cnt(o);
  if (lv_obj_check_type(o, &lv_label_class)) for (const char* t = lv_label_get_text(o); t && *t; ++t) h = (h ^ (uint8_t)*t) * 16777619u;
  lv_area_t a; lv_obj_get_coords(o, &a); h ^= (uint32_t)(a.y1 * 31 + a.x1);
  const uint32_t n = lv_obj_get_child_cnt(o);
  for (uint32_t i = 0; i < n; ++i) h = h * 31 + treeHash(lv_obj_get_child(o, i), depth + 1);
  return h;
}

// ---- the run ----
enum Mode { kOffMode, kWalk, kMonkey, kSoak };
static Mode s_mode = kOffMode;
static uint32_t s_end_ms = 0, s_next_ms = 0, s_steps = 0, s_beat_ms = 0, s_stuck_since = 0, s_sleep_at = 0;
static bool s_pressed = false, s_sleep = false, s_asleep = false;
static uint32_t s_release_ms = 0;
static int s_drag_x1 = -1, s_drag_y1 = -1;
static std::set<std::string> s_done;     // walk: "screen|button" pressed
static std::string s_last_sig, s_last_screen;
static uint32_t s_last_hash = 0;
static int s_esc_run = 0, s_tab_next = 0;

static void tap(int x, int y, uint32_t hold_ms) { webPointer(true, x, y); s_pressed = true; s_release_ms = millis() + hold_ms; }

static void init() {
  const char* m = getenv("APEX_ROBOT");
  if (!m) return;
  s_mode = !strcmp(m, "walk") ? kWalk : !strcmp(m, "monkey") ? kMonkey : !strcmp(m, "soak") ? kSoak : kOffMode;
  if (s_mode == kOffMode) return;
  s_rng = getenv("APEX_ROBOT_SEED") ? (uint32_t)strtoul(getenv("APEX_ROBOT_SEED"), nullptr, 10) : 1u;
  if (!s_rng) s_rng = 1;
  const uint32_t sec = getenv("APEX_ROBOT_SEC") ? (uint32_t)atoi(getenv("APEX_ROBOT_SEC")) : 120u;
  s_end_ms = millis() + 6000 + sec * 1000u;
  s_next_ms = millis() + 6000;   // after boot and the sim seeding
  s_sleep = getenv("APEX_ROBOT_SLEEP") != nullptr;
  s_sleep_at = millis() + 45000;
  printf("[robot] start mode=%s seed=%u sec=%u\n", m, (unsigned)s_rng, (unsigned)sec);
}

static void stepWalk(std::vector<Cand>& c, const std::string& scr) {
  for (const Cand& k : c) {
    const std::string key = scr + "|" + k.sig;
    if (s_done.count(key)) continue;
    s_done.insert(key);
    s_last_sig = key;
    const int x = (k.a.x1 + k.a.x2) / 2, y = (k.a.y1 + k.a.y2) / 2;
    // A map canvas (big, no text) gets a long-press too, once.
    const bool big = lv_area_get_width(&k.a) > 200 && lv_area_get_height(&k.a) > 120;
    tap(x, y, big ? 1300 : 70);
    s_esc_run = 0;
    return;
  }
  // Everything here pressed: move on. A forward button first (finishes the wizard and dialogs,
  // alternating so both Next and Later/Skip paths are walked), else Esc twice, then the tabs.
  static const char* kFwd[] = {"Finish", "Done", "Next", "OK", "Get Started", "Later", "Skip", "Close", "Start", "Yes"};
  static uint32_t fwd_turn = 0;
  for (int pass = 0; pass < 2; ++pass)
    for (size_t w = 0; w < sizeof kFwd / sizeof *kFwd; ++w) {
      const char* want = kFwd[(w + fwd_turn) % (sizeof kFwd / sizeof *kFwd)];
      for (const Cand& k : c) {
        if (k.sig.find(want) == std::string::npos) continue;
        ++fwd_turn;
        s_last_sig = scr + "|" + k.sig;
        tap((k.a.x1 + k.a.x2) / 2, (k.a.y1 + k.a.y2) / 2, 70);
        s_esc_run = 0;
        return;
      }
    }
  s_last_sig.clear();
  if (s_esc_run < 2) { webKeyPush(0x1B); ++s_esc_run; return; }
  static const int kTabX[] = {32, 96, 160, 224, 288};
  tap(kTabX[s_tab_next++ % 5], 228, 70);
  s_esc_run = 0;
}

// 0.4.8: the monkey never presses these (a restart / power off / format ends or wipes the run; the
// walk still presses each once). Matched on the button's caption, any case.
static bool dangerous(const std::string& sig) {
  static const char* kNo[] = {"restart", "power off", "format", "shut down", "reboot", "factory", "erase", "wipe"};
  std::string low = sig; for (auto& ch : low) ch = (char)tolower((unsigned char)ch);
  for (const char* w : kNo) if (low.find(w) != std::string::npos) return true;
  return false;
}
static std::vector<lv_area_t> s_danger;   // this step's dangerous buttons (monkey)
static bool inDanger(int x, int y) {
  for (const lv_area_t& a : s_danger) if (x >= a.x1 - 3 && x <= a.x2 + 3 && y >= a.y1 - 3 && y <= a.y2 + 3) return true;
  return false;
}
static uint32_t s_skipped = 0;

static void stepMonkey(std::vector<Cand>& c) {
  s_danger.clear();
  for (size_t i = 0; i < c.size();) {
    if (dangerous(c[i].sig)) { s_danger.push_back(c[i].a); c.erase(c.begin() + (long)i); } else ++i;
  }
  if (c.empty()) { webKeyPush(0x1B); return; }   // only dangerous buttons here: back out
  uint32_t r = rnd(100);
  // A free tap / press / drag that would land on a dangerous button becomes a tap on a safe one.
  if (r >= 55 && r < 82 && !s_danger.empty()) {
    const int x = (int)rnd(320), y = (int)rnd(240);
    if (inDanger(x, y)) { ++s_skipped; r = 0; }
    else if (r < 70) { tap(x, y, 60); return; }
    else if (r < 75) { tap(x, y, 1300); return; }
  }
  if (r < 55 && !c.empty()) {
    const Cand& k = c[rnd((uint32_t)c.size())];
    s_last_sig = k.sig;
    tap(k.a.x1 + (int)rnd((uint32_t)lv_area_get_width(&k.a)), k.a.y1 + (int)rnd((uint32_t)lv_area_get_height(&k.a)), 60);
  } else if (r < 70) {
    tap((int)rnd(320), (int)rnd(240), 60);                    // anywhere
  } else if (r < 75) {
    tap((int)rnd(320), (int)rnd(240), 1300);                  // a long press
  } else if (r < 82) {
    const int x0 = (int)rnd(320), y0 = (int)rnd(240);         // a drag (pan, scroll, swipe)
    const int x1 = (int)rnd(320), y1 = (int)rnd(240);
    if (inDanger(x0, y0) || inDanger(x1, y1)) { ++s_skipped; return; }
    webPointer(true, x0, y0); s_pressed = true; s_release_ms = millis() + 300;
    s_drag_x1 = x1; s_drag_y1 = y1;
  } else if (r < 87) {
    webKeyPush(0x1B);                                         // Esc / back
  } else if (r < 92) {
    static const int kTabX[] = {32, 96, 160, 224, 288};
    tap(kTabX[rnd(5)], 228, 60);                              // a bottom tab
  } else if (r < 96) {
    static const char* kTxt[] = {"hi", "Test 123", "a", "\x0D", "\x08", "x"};
    for (const char* p = kTxt[rnd(6)]; *p; ++p) webKeyPush((uint8_t)(*p == 0x0D && !s_danger.empty() ? 0x1B : *p));
  } else {
    static const int kKeys[] = {0xB4, 0xB5, 0xB6, 0xB7, 0x0D, 0x09};
    const int key = kKeys[rnd(6)];
    webKeyPush(key == 0x0D && !s_danger.empty() ? 0x1B : key);                                // trackball / keys
  }
}

// 0.4.8.3: the soak run (see the top). Real time paces it; the device clock may run fast.
static void soakTick() {
  static uint32_t end_real = 0, next_real = 0, last_pass = 0, last_hour = 0, hour2_kb = 0, steps = 0, beat = 0;
  static bool started = false;
  const uint32_t real = (uint32_t)wadaRealMillis(), dev = millis();
  if (!started) {
    started = true;
    const uint32_t sec = getenv("APEX_ROBOT_SEC") ? (uint32_t)atoi(getenv("APEX_ROBOT_SEC")) : 120u;
    end_real = real + 6000 + sec * 1000u;
    next_real = real + 6000;
    last_pass = real;
    printf("[robot] soak start: device clock x%lu\n", (unsigned long)(dev / (real ? real : 1)));
  }
  // The loop's beat: this runs from a 20 ms LVGL timer, so every loop pass reaches it.
  if (real - last_pass > 2000)
    printf("[robot] FAIL loop blocked %u ms real (%u s device time) at device hour %u\n", (unsigned)(real - last_pass),
           (unsigned)((real - last_pass) * (dev / (real ? real : 1)) / 1000u), (unsigned)(dev / 3600000u));
  last_pass = real;
  const uint32_t hour = dev / 3600000u;
  if (hour != last_hour) {
    last_hour = hour;
    const uint32_t kb = (uint32_t)(APEX_ROBOT_HEAP() / 1024u);
    if (hour == 2) hour2_kb = kb;
    printf("[robot] soak hour %u heap %u KB\n", (unsigned)hour, (unsigned)kb);
    fflush(stdout);
  }
  if ((int32_t)(real - end_real) >= 0) {
    const uint32_t kb = (uint32_t)(APEX_ROBOT_HEAP() / 1024u);
    if (hour2_kb && kb > hour2_kb + 4096u) printf("[robot] FAIL heap grew %u KB -> %u KB from device hour 2 to %u\n", (unsigned)hour2_kb, (unsigned)kb, (unsigned)hour);
    if (hour < 12 && getenv("APEX_SIM_TIME_SCALE")) printf("[robot] FAIL soak reached only device hour %u (need 12)\n", (unsigned)hour);
    printf("[robot] DONE steps=%u screens=0 skipped=0 device_hours=%u\n", (unsigned)steps, (unsigned)hour);
    fflush(stdout);
    std::exit(0);
  }
  if ((int32_t)(real - next_real) < 0) return;
  next_real = real + 2000;
  ++steps;
  if (g_lv.task && g_lv.task->isScreenOff()) g_lv.task->wakeScreen();
  static const int kTabs[] = {MAP_TAB_INDEX, HOME_TAB_INDEX, 1, MAP_TAB_INDEX, HOME_TAB_INDEX};
  if (steps % 5 == 0 && !anyPopupOpen()) goToTab(kTabs[(steps / 5) % 5]);
  else webKeyPush(0x1B);
  if (real - beat > 2000) { beat = real; printf("[robot] beat %u soak h%u\n", (unsigned)steps, (unsigned)hour); fflush(stdout); }
}

static void tick() {
  static bool inited = false;
  if (!inited) { inited = true; init(); }
  if (s_mode == kOffMode) return;
  if (s_mode == kSoak) { soakTick(); return; }
  const uint32_t now = millis();
  if (s_pressed) {
    if (s_drag_x1 >= 0) webPointer(true, s_drag_x1, s_drag_y1);
    if ((int32_t)(now - s_release_ms) < 0) return;
    webPointer(false, 0, 0);
    s_pressed = false; s_drag_x1 = s_drag_y1 = -1;
    s_next_ms = now + (s_mode == kWalk ? 450 : 180);
    return;
  }
  if ((int32_t)(now - s_end_ms) >= 0) {
    printf("[robot] DONE steps=%u screens=%u skipped=%u\n", (unsigned)s_steps, (unsigned)s_done.size(), (unsigned)s_skipped);
    fflush(stdout);
    std::exit(0);
  }
  if ((int32_t)(now - s_next_ms) < 0) return;
  // Screen sleep / wake in the middle of things.
  if (s_sleep && g_lv.task && (int32_t)(now - s_sleep_at) >= 0) {
    if (!s_asleep) { g_lv.task->sleepScreen(); s_asleep = true; s_sleep_at = now + 2500; printf("[robot] sleep\n"); }
    else { g_lv.task->wakeScreen(); s_asleep = false; s_sleep_at = now + 45000; printf("[robot] wake\n"); }
    s_next_ms = now + 600;
    return;
  }
  if (g_lv.task && g_lv.task->isScreenOff()) { g_lv.task->wakeScreen(); s_next_ms = now + 400; return; }
  lv_obj_t* root = activeRoot();
  const std::string scr = screenName();
  // What the last press did.
  const uint32_t h = treeHash(root) ^ treeHash(lv_layer_top());
  if (s_mode == kWalk && !s_last_sig.empty() && h == s_last_hash && scr == s_last_screen && !anyPopupOpen())
    report("WARN noeffect", s_last_sig);
  s_last_hash = h; s_last_screen = scr;
  scanText(lv_scr_act());
  scanText(lv_layer_top());
  std::vector<Cand> c;
  lv_area_t full = {0, 0, 319, 239};
  collect(root, full, c);
  if (c.empty()) {
    if (!s_stuck_since) s_stuck_since = now;
    else if (now - s_stuck_since > 8000) report("stuck", scr);
    webKeyPush(0x1B);
    s_next_ms = now + 500;
    return;
  }
  s_stuck_since = 0;
  ++s_steps;
  if (s_mode == kWalk) stepWalk(c, scr); else stepMonkey(c);
  if (now - s_beat_ms > 2000) { s_beat_ms = now; printf("[robot] beat %u %s\n", (unsigned)s_steps, scr.c_str()); fflush(stdout); }
  if (!s_pressed) s_next_ms = now + (s_mode == kWalk ? 450 : 180);
}
}  // namespace apexrobot
// Its own 20 ms timer (the APEX ticks run once a second).
static void apexRobotTick() {
  static bool made = false;
  if (made || !getenv("APEX_ROBOT")) return;
  made = true;
  lv_timer_create([](lv_timer_t*) { apexrobot::tick(); }, 20, nullptr);
}
#else
static void apexRobotTick() {}
#endif
