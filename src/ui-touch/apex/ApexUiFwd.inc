// SPDX-License-Identifier: MIT
// APEX Mesh OS: forward declarations for the hooks UITask.cpp calls before
// apex/ApexUi.inc (the implementation) is included further down the file.
// Only ever included from UITask.cpp, and only when APEX_EXTRAS is set.
#pragma once
#include "../../helpers/ApexTimeSource.h"

#ifndef APEX_VERSION
#define APEX_VERSION "0.4"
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
static const int kApexSetupLast = 5;   // the stock Wi-Fi & Bluetooth step comes last
