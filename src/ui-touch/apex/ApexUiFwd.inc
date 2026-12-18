#include "../ApexHangWatch.h"   // 0.4.8
// 0.4.8.3: run a periodic job under a name, so a hang report says which job was stuck.
#define AX_PH(name, call) do { apexHangPhase(name); call; apexHangPhase(nullptr); } while (0)
// 0.4.8.3 (map speed): the installed-pack list and its directory caches are read by the map tile
// worker too. Every reader on another task and every writer holds this lock (recursive).
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
static SemaphoreHandle_t apexPmMutex() {
  static SemaphoreHandle_t m = nullptr;   // made on the loop task, before the worker exists
  if (!m) m = xSemaphoreCreateRecursiveMutex();
  return m;
}
struct ApexPmLock {
  ApexPmLock() { if (SemaphoreHandle_t m = apexPmMutex()) xSemaphoreTakeRecursive(m, portMAX_DELAY); }
  ~ApexPmLock() { if (SemaphoreHandle_t m = apexPmMutex()) xSemaphoreGiveRecursive(m); }
  ApexPmLock(const ApexPmLock&) = delete;
  ApexPmLock& operator=(const ApexPmLock&) = delete;
};
// SPDX-License-Identifier: MIT
// APEX Mesh OS: forward declarations for the hooks UITask.cpp calls before
// apex/ApexUi.inc (the implementation) is included further down the file.
// Only ever included from UITask.cpp, and only when APEX_EXTRAS is set.
#pragma once
#include "../../helpers/ApexTimeSource.h"

#ifndef APEX_VERSION
#define APEX_VERSION "0.4.8.3"
#endif
#ifndef APEX_WADA_BASE
#define APEX_WADA_BASE "beta_112"
#endif

// Bubble foot for an outgoing message: Sending / Sent / Repeated / Delivered
// (round trip, hops) / Failed for a DM, "heard N, no ACK" for a channel.
// Returns false to keep wadamesh's own text.
static bool apexChatFoot(const UITask::UIMessage& m, bool channel_mode, char* text, size_t cap,
                         uint32_t* fg, uint8_t* dots, const char* ts);
// Lock / warning badge on a chat-list row's avatar.
static void apexRowBadge(lv_obj_t* row, bool channel, const char* thread_name, lv_coord_t av_x,
                         lv_coord_t av_size);
// One-time "this is public" confirm before the first send on a public channel.
// True = the send was held for the confirm.
static bool apexGatePublicSend(const ChannelDetails& cd);
// Boot: load APEX prefs (before lv_init; no LVGL calls).
static void apexInit();
// Once the UI is built: start the APEX tick.
static void apexStartTick();
// Battery of a repeater, from wadamesh's repeater admin status (for the Nodes view).
static void apexNoteBattery(const uint8_t* pub, uint16_t batt_mv);
// The QR (meshcore://channel/add) under wadamesh's "Share channel" key.
static void apexChannelShareQr(lv_obj_t* body, int y, const char* name, const uint8_t secret[16]);
// After "Create private channel": open the share sheet with its QR.
static void apexAfterChannelCreate(const char* name, const uint8_t secret[16]);
// Settings > Display > Launcher: the "Home style" row (APEX tiles / wadamesh).
static void apexLauncherRows(lv_obj_t* card, lv_coord_t inner_w);

// ---- 0.3 (implementation: apex/ApexV03.inc) ----
static void apexTeamDrawMarkers(lv_obj_t* parent, double cwx, double cwy);
static void apexTeamFreeMarkers();
static void apexSelfDrawMarkers(lv_obj_t* parent, double cwx, double cwy);   // 0.4.3
static void apexSelfFreeMarkers();
static bool apexMyPosition(double* lat, double* lon);   // 0.4.4: fix, else hand-set, else last fix
static const char* apexMapNoTilesText();
static void apexAboutRows();
static void apexBuildStorageSettings();
static void apexBuildMapsSettings();
static void apexBuildTeamSettings();
static void apexBuildLicensesSettings();
static void apexV03Init();
static void apexV03Tick();

// ---- 0.4 (apex/ApexV04.inc) ----
// The map: may a missing tile be fetched over Wi-Fi while browsing? (off by default)
static bool apexFetchWhileBrowsing();
// Multi-region PMTiles: draw z/x/y from whichever installed region holds it.
static bool apexPmLoad(uint8_t z, int32_t x, int32_t y, uint8_t** out, size_t* out_len);
static bool apexPmHas(uint8_t z, int32_t x, int32_t y);
// Area zoom cap: the levels the map may use at its centre (0 = no limit).
static uint32_t apexZoomLevels();
static void apexReportTick();
static bool apexTwBeginRender();                                                // 0.4.8.3 map speed (ApexTileWorker.inc)
static int apexTwGet(uint8_t z, int32_t x, int32_t y, uint8_t* dst, size_t cap);
static void apexTwAfterRender(uint8_t z, double cwx, double cwy, uint32_t levels);
static void apexTwInvalidate();
static bool apexTwBusy();                         // 0.4.8.3: crash reports to the SD card (ApexReports.inc)
static void apexZoomBtnsSync();                        // 0.4.8.3: + dimmed at the zoom limit
static void apexZoomLimitHint();                       // 0.4.8.3: + tapped at the limit
static void apexZoomSteppedBack(uint8_t from, uint8_t to);   // 0.4.8.3: panned past a pack's edge
// A missing tile: a calm grid in the slot buffer.
static void apexPlaceholderTile(uint8_t* rgb565, size_t cap);
// After renderMapTiles: the small note / "max detail" hint / Download maps button.
static void apexMapAfterRender(int n_placeholder, int n_overzoom);
// The map's bottom line while regions download / where nothing is installed.
static bool apexMapInfoTail(char* tail, size_t cap);
// Settings > Clock: time source, DST mode, quick fix.
static void apexClockRows();
// First-boot wizard: 0.4 steps (time & zone = 3, offline maps = 4). True when handled.
static bool apexSetupStep(int step, lv_coord_t sw, lv_coord_t sh, lv_coord_t btn_y);
static bool apexWzSkipToTime();   // the wizard's Skip: still asks for the time zone (0.4.1)
static const int kApexSetupLast = 5;   // the stock Wi-Fi & Bluetooth step comes last

// ---- 0.4.1 (apex/ApexV041.inc) ----
// GPS: the Quick Settings / GPS page line gets " · 3/9 sats"; Settings > GPS gets the
// satellites card; the status bar's GPS glyph and its clock while searching.
static void apexGpsStatusSuffix(char* s, size_t cap, int n);
static void apexGpsPageCard();
static void apexSbGpsSetup(lv_obj_t* icon);
static void apexSbGpsUpdate(lv_obj_t* icon);
static void apexSbClockText(char* buf, size_t cap);
// Map: the corner and placeholder text while the GPS has no fix.
static bool apexMapInfoCorner(char* b, size_t cap, bool have_pos);
static bool apexMapNoCenterText(char* b, size_t cap);
static bool apexGpsNoFixText(char* b, size_t cap, bool long_form);
// Time zone: Home banner (and its refresh).
static void apexTzBannerHome(lv_obj_t* root);
static void apexTzBannerRefresh();
// Lock screen.
static void apexLockAugment();
static void apexLockRefresh();
static void apexLockHidden();
static void apexLockUnlocked();
static void apexV041Tick();
#if defined(WADA_WEB)
static bool apexSim41Open(const char* pg);
#endif
// A map download finished: the lock screen's notification list.
static void apexNoteMapDone(const char* text);

// 0.4.5: the map with no GPS (apex/ApexV045.inc)
static int apexMapChooseView();               // sets the map centre/zoom; never 0,0
static void apexMarkSet(double lat, double lon, bool from_profile);
static void apexMapControls(lv_obj_t* parent);
static void apexPinsDraw(lv_obj_t* parent, double cwx, double cwy);
static void apexCoverageDraw(lv_obj_t* parent, double cwx, double cwy);   // 0.4.8.2
static void apexLongPressMenu();
static void apexLastRegionSet(const char* id);
static void apexV045Tick();
static bool s_ax_pick_mark = false;           // the pick bar was opened by "Mark me here"
#if defined(WADA_WEB)
static bool apexV045SimOpen(const char* pg);
#endif

// 0.4.6: map + UX (apex/ApexV046.inc)
static bool s_ax_pm_gray = false;             // the last tile came from the overview archive
static bool apexTileGray(uint8_t z);
static void apexGrayPixels(lv_color_t* px, int n);
static void apexFollowManual();
static void apexLocate(bool keep_zoom);
static void apexZoomButtonsPlace();
static void apexRightColumnPlace();
static void apexMapControls6(lv_obj_t* parent);
static lv_obj_t* apexBlueDot(lv_obj_t* parent, int sx, int sy);
static uint8_t apexAreaMaxZoom();
static void apexBrightTick(uint32_t now, bool screen_off, bool ssaver_on, uint32_t last_input_ms);
static void apexDimRows(lv_obj_t* card);
static void apexCcAutoDimCb(lv_event_t* e);
static bool apexAutoDimOn();
static void apexLocateZoomRow(lv_obj_t* card);
static void apexGpsDetailsOpen();
// 0.4.7: full GPS details (apex/ApexV047.inc)
static void apexGps7Open();
static void apexGps7Close();
static void apexV047Tick();
#if defined(WADA_WEB)
static bool apexV047SimOpen(const char* pg);
#endif
bool luaHostMeshSendChannel(const char* chan_name, const char* text);
// 0.4.7: channels in your area (apex/ApexChannels.inc)
static void apexChDiscoverCb(lv_event_t* e);
static void apexChDiscoverOpen(bool wizard, void (*after)());
#if defined(WADA_WEB)
static bool apexChSimOpen(const char* pg);
#endif
static void apexV046Tick();
#if defined(WADA_WEB)
static bool apexV046SimOpen(const char* pg);
#endif

// 0.4.5: USB drive mode (apex/ApexUsb.inc). 0.4.8.1: hidden from Storage, Offline maps and the setup wizard
// until B23 is fixed on hardware; the code stays and builds. Build with -D APEX_SHOW_USB_DRIVE=1 to show it again.
#ifndef APEX_SHOW_USB_DRIVE
#define APEX_SHOW_USB_DRIVE 0
#endif
// 0.4.8.1: map downloads over Wi-Fi on the T-Deck itself are hidden for now (maps go on from a computer: the
// installer, step 5). The code stays; -D APEX_WIFI_MAP_DL=1 brings the menus and the download queue back.
#ifndef APEX_WIFI_MAP_DL
#define APEX_WIFI_MAP_DL 0
#endif
// 0.4.8.1: safe mode's "Skip the SD card this time": this boot, the map code leaves the card alone.
static bool s_ax_skip_sd = false;
static bool apexUsbOwnsCard();
static void apexRobotTick();   // 0.4.8: the simulator robot (ApexSimRobot.inc; empty on the device)
static void apexUsbStartCb(lv_event_t* e);
static void apexUsbTick();
static void apexUsbNewMapsTick();
#if defined(WADA_WEB)
static bool apexUsbSimOpen(const char* pg);
#endif
static bool s_usb_serial_gone = false;   // 0.4.5: TinyUSB took the USB port; serial is back after a restart
