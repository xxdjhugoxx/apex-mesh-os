// SPDX-License-Identifier: MIT
// APEX Mesh OS: forward declarations for the hooks UITask.cpp calls before
// apex/ApexUi.inc (the implementation) is included further down the file.
// Only ever included from UITask.cpp, and only when APEX_EXTRAS is set.
#pragma once

#ifndef APEX_VERSION
#define APEX_VERSION "0.3"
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
