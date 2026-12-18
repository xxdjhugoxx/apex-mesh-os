# APEX Mesh OS: known bugs (0.4.8 stability release)

Every bug reported since 0.4.0 that has not been confirmed fixed on a real T-Deck.
Each entry: what you see, steps, cause, fix, the automated test, and the step in
DEVICE-TEST.md "0.4.8 full check" (O.n) that confirms it on hardware.

Status words:
- **fixed**: fixed in code, the automated test passes, hardware check pending.
- **open**: not fixed yet.
- **confirmed**: checked on the T-Deck by Hugo.

## Found in the 0.4.8.1 field test (18 Dec 2026), in 0.4.8.3

> **Release gate:** 0.4.8.3 goes up as TEST after a short robot run (10 min monkey, 2 min walk per condition,
> plus the 12-hour soak). Before it becomes the default: the full 30-minute robot run and Hugo's 3-hour device check.

### B26. The T-Deck hangs and restarts itself about every 2 hours — open (instrumented)
- **Seen:** SD error log `loop r-1 e116 ETIMEDOUT @0KB 0/0 #0 heap 32K/23K` at 2 h, 4 h and 6 h: the hang
  watchdog (0.4.8) found the loop task stuck for 45 s and restarted it. The heap figures are from 8 s after
  the restart (when the line is written), not from the hang.
- **Cause:** not found yet. The watchdog only knew the phase "loop": no periodic job was named. Checked in code
  and not a 2-hour timer: adverts (off by default), contact purge (hourly), RTC re-sync (hourly), GPS time sync
  (30 min), version check (6 h), Wi-Fi rejoin (10/30 s), the channels "heard" ageing (2 h, but only when the
  list is open). 12 hours of timers in the simulator (soak-12h) showed no stall and no memory growth.
- **0.4.8.3:** every loop section (19 UI checkpoints, Wi-Fi, mesh, MQTT, sensors, sleep) and every periodic job
  (APEX download, team, card test, USB, SD log save, contacts save, sync history, advert...) names itself, so the
  hang report says "job @section". A crash report is written to /APEX/reports by itself (B28).
- **Next:** the report or core dump from the T-Deck names the job; fix that job.
- **Test:** robot soak-12h (12 device hours at x120: loop beats, memory); hardware: on for 3 hours.

### B27. Locate zoom: Medium and Far do nothing — fixed
- **Cause:** the setting saved the choice but never redrew the row, so it kept showing Close.
- **Fix:** the row shows the pick and a toast confirms it; Close/Medium/Far follow the zoom rule (B29).
- **Test:** test_apex_v0483 (Locate zoom table); hardware: Settings > Offline maps > Locate zoom, then Locate.

### B28. Crash reports to the SD card by themselves — new
- /APEX/reports/<date-time>-<version>/summary.txt + core.elf, newest 10 kept, background task, 20 s deadline.
- **Test:** test_apex_v0483 (folder names, keep 10, summary text, cut buffers).

### B29. Zoom rule: never enlarged tiles (Hugo's decision) — fixed
- Max zoom = the deepest installed pack covering the centre (state 14, county 16, city 17), else 7. + dimmed at the
  limit with a one-time hint; no "Detail limit: enlarged" badge; panning past a pack's edge steps back.
- **Test:** test_apex_v0483 (state only, state + county, no pack, pan across an edge); robot: FAIL if any render
  is above the available zoom or draws an enlarged tile.

### B30. Channel status said "no channel ACK" — fixed
- "Sent · no repeat heard yet", then "Repeated ×N" (display only; packet format, ACK, routing unchanged).

## Found in the 0.4.8 field test (17 Dec 2026), fixed in 0.4.8.1

> **Release gate:** 0.4.8.1 was published as TEST after a short robot run (10 min monkey, 2 min walk per
> condition). Before it becomes the installer default, the full 30-minute robot run (32 runs) must pass, plus Hugo's 5-step device test.

### B24. Starting a map download over Wi-Fi restarts the T-Deck — fixed
- **Evidence:** Hugo's core dump (`apex-crash.elf`), decoded against v0.4.8 rebuilt from the tag with the release
  settings (same size, same code bytes) with `scripts/apex/coredump-bt.py` (own unwinder + addr2line).
- **Cause:** the crashed task is the Wi-Fi library's own (`wifi`/ppTask): `abort()` in `pm_set_sleep_type`.
  The map worker (`apexmaps`) had just called `WiFi.setSleep(false)` (`ApexWifiFast`, added in 0.4.7) at the start
  of the download. "No power save" is illegal while the Bluetooth controller runs, and the Wi-Fi library aborts
  instead of refusing (main.cpp already said so for the association path). Only 0.4.7 and 0.4.8 do it.
- **Not the cause:** the 0.4.8 hang watchdog. `apex_hang` was asleep in `vTaskDelay`; `loopTask` was drawing.
- **Fix:** `ApexWifiFast` never sets `WIFI_PS_NONE` while Bluetooth runs (`apexboot::downloadPowerSave`); it only
  prefers Wi-Fi in the coexistence arbiter. On-device Wi-Fi downloads are also hidden for now (`APEX_WIFI_MAP_DL=0`).
- **Tests:** `test_apex_v0481` (the power-save rule); robot condition `sd-half-download`.

### B25. Boot loop with the SD card in; none without it — fixed
- **Cause:** the queued download (`dl_q` in the `apex` prefs, kept in the T-Deck's internal flash) resumed at every
  boot once a card was mounted (the download supervisor needs a card), and hit B24 again: restart, resume, restart.
  With no card the supervisor never starts, so no loop. The card itself was fine: Hugo's second card (overview +
  6 states, about 1.9 GB, written by the installer) has every pack at its exact catalog size, no `.part`, no APEX
  prefs file; it looped for the same reason (the queue is in the T-Deck, not on the card).
- **Fix:**
  - B24 fixed, and with Wi-Fi downloads off a leftover queue is dropped at boot and never resumed;
  - **boot-loop guard** (`ApexBootGuard`): crash restarts are counted in RTC memory; after 2 in a row the T-Deck
    starts in **safe mode** (no map scan, no download, no Wi-Fi) with "Skip the SD card this time", "Clear pending
    downloads", "Export crash report", "Restart normally"; 90 s up clears the count;
  - the last crash (reset reason, task, PC, backtrace, hang phase, ELF hash) is printed on USB serial at boot, so the
    installer's Logs & Console shows it; the crash report's empty "firmware:" line now names the version and build;
  - Storage names a damaged or incomplete pack ("Florida map is damaged or incomplete: delete /MAPS/florida-state
    and copy it again"); the scan already skipped them.
- **Tests:** `test_apex_v0481`: Hugo's exact card (the 7 packs' real headers and root directories from the map
  server, exact sizes) is read as 7 installed maps and tile lookups survive; empty files, every cut inside the header
  and root directory, a download cut at 74 %, a garbage header, a 2^40 directory length, wrong region.txt and 25 000
  fuzzed headers and directories never crash (ASan/UBSan) and are never called installed. Robot conditions
  `sd-damaged-pack`, `sd-half-download`, `safe-mode`.
- **Device check:** flash 0.4.8.1 with Erase, card with maps in, restart 3 times: no loop.

### B23. Windows shows "USB Drive (D:)" with no size bar (USB drive mode) — hidden
- **Status:** USB drive mode is hidden from Storage, Offline maps and the setup wizard (`APEX_SHOW_USB_DRIVE=0`;
  the code stays). Maps go on through the computer's card reader: the installer's Step 5 writes the card itself.
  Same symptom as B5; to be fixed on hardware before it comes back.

## Found in the 0.4.7 field test (17 Dec 2026)

### B1. Later on "Offline maps" restarts setup at Welcome — fixed
- **Steps:** a fresh install, then setup: Get Started, Next, Next, time zone, Next, Later on Offline maps (Wi-Fi).
- **Cause:** the T-Deck restarted. Later opens "Channels in your area", whose list builder (`apexChBuild`) kept
  about 5.5 KB of temporary lists on the UI task's stack (8-9 KB in all). The stack overflowed, the T-Deck
  rebooted, setup was not marked done, so it opened again at Welcome. It looked like a UI loop; it was a crash.
- **Fix:** the lists live in one heap block, allocated once. Setup-done is written through at once (B3).
- **Tests:**
  - `scripts/apex/test-wizard-walk.sh` (Later, Skip, Back paths, with and without a card, then a restart:
    the wizard must not open again);
  - `scripts/apex/check-stack-frames.sh` (fails the release when any function puts 2 KB or more on the
    UI stack; the simulator cannot see a stack overflow, so this reads the firmware itself).
- **Device check:** O.2.

### B2. Skip on the first setup page also restarts setup — fixed (cause shared with B1/B3)
- **Steps:** a fresh install, then Skip on Welcome.
- **Cause:**
  - Skip shows only the time zone, then Home. The simulator walk shows no UI path back to Welcome.
  - On the device the same T-Deck had the B1 crash and the B4 drive-mode state, so a crash and restart
    soon after Skip reopened setup: "setup done" sat in the prefs writer's 750 ms queue and was lost.
  - The photo of Settings > Diagnostics > Last reset will confirm which one.
- **Fix:** setup-done is flushed to storage right away (`touchPrefsSetSetupDone`), plus B1 and B4.
- **Test:** test-wizard-walk.sh path SKIP_P1, with no SD card and with one, then a relaunch.
- **Device check:** O.1.

### B3. A restart right after setup brings the wizard back — fixed
- **Cause:** the prefs file backend writes after 750 ms of quiet, so a crash inside that window lost "setup done".
- **Fix:** written through (`touchPrefsFlush(2000)`) when setup is marked done.
- **Test:** test-wizard-walk.sh "half" path: the power goes in the middle of setup, the wizard resumes and
  finishes, and the next start stays on Home.

### B4. "No SD card" after the wizard (after USB drive mode + Write maps) — fixed
- **Steps:** USB drive mode, write maps from the installer, then a restart (the B1 crash). The T-Deck says "No SD card".
- **Cause:** the boot check, the setup maps step and drive mode only read the "mounted" flag. Nothing mounted
  the card on that path: a fresh boot into setup never ran the mount, so a good card showed as missing.
- **Fix:**
  - `apexSdEnsureMounted()` runs the full mount (all 7 steps) before any "no card" verdict: at boot, on the
    setup maps step, and before drive mode starts.
  - Storage > "Check the card again" now does a full remount (unmount, then mount at a safe clock) and says
    "Card mounted" or "No card found: push it in until it clicks".
- **Tests:**
  - host test `test_apex_v048` (drive mode, then a restart without Done: the card is mounted);
  - robot conditions nosd / sdempty / sdflorida.
- **Device check:** O.4, O.5.

### B5. Windows shows "USB Drive (D:)" with no size bar — fixed
- **Cause, two ways to get there:**
  1. Drive mode started with no card mounted (B4). USB came up with no card behind it, an empty drive.
  2. A restart while drive mode was on: the USB port stays routed to the drive (those routing bits survive a
     software or crash restart), so the computer keeps an empty drive and USB serial is gone.
- **Fix:**
  - Drive mode refuses to start without a mounted card: "No SD card found, so USB drive mode did not start...".
  - At boot the USB routing goes back to normal, and the SD error log notes "usb left on".
- **Test:** host test (state machine: start, then no card, gives kFailed and back to normal).
- **Device check:** O.6, O.9.

### B6. The T-Deck freezes in USB drive mode with no card or a card that stops answering — fixed
- **Symptom:** the screen is stuck, no touch or trackball; only reset helps.
- **Cause, two parts:**
  1. The computer's reads and writes went through the 0.4.4 write hook: 3 retries, each one re-initialising
     the card, all holding the shared SPI bus (the card and the LoRa radio share it). With a missing or dead
     card, Windows retries without end, so the UI/radio loop waited on the bus almost all the time.
  2. The task watchdog only watched the idle task, never the UI/radio loop. A stuck loop was never caught.
- **Fix:**
  - Drive mode reads and writes straight to the driver, with no retries (the computer retries itself).
  - After 4 failures in a row, or one transfer over 3 s, the drive goes "no media" at once; the T-Deck ends
    drive mode and says "The SD card stopped answering...".
  - New hang watchdog: if the loop stops for 45 s, it notes what it was doing ("sd mount", "usb drive done",
    ...) and restarts with a crash report. After the restart, the SD error log and a message say where it was stuck.
- **Tests:**
  - host test (the hang rule: pause, wrap-around);
  - the robot's "beat" lines (a run with no beat for 20 s fails);
  - the firmware build.
- **Device check:** O.7, O.8.

### B7. Drive mode vs. giving the card back: a transfer in flight — fixed
- **Cause:** Done released the card driver while the computer could still be reading. The old "busy" flag
  had a gap, so a read could run on a released driver (a hang or a crash).
- **Fix:** one lock. A computer transfer waits at most 200 ms for it; giving back waits up to 3 s.
- **Test:** code review plus robot; hardware O.6 (Done in the middle of a copy).

### B8. A card named MESHCOMOD shows that upstream name on the computer — fixed
- **Fix:** drive mode renames a card called MESHCOMOD (or unnamed) to APEX; any other name the owner gave stays.
- **Device check:** O.6.

### B9. MSC errors were invisible — fixed
- **Fix:** the SD error log (Storage > SD error log) now records, for drive mode:
  - start, start refused, eject, unplug, card lost;
  - read and write sector errors (with the LBA), "busy" refusals;
  - the remount result, "usb left on", and a hang report.

### B17. Chat list times stay in the old time zone — fixed
- **Steps:** have chats, then pick or change the time zone (setup, Settings > Clock). The thread rows keep
  the old zone (UTC on a fresh install) until a restart; the open chat and the clock are right.
- **Cause:** the list redraws only when its "change signature" changes, and the signature left out the
  zone, the 12/24 h setting and the date. The same gap kept a row from yesterday showing "HH:MM" instead of
  its date after midnight.
- **Fix:** the signature includes the zone, the 12/24 h setting and the local date; a zone change also
  redraws the list at once.
- **Test:** the simulator, before and after: rows match the clock after the zone is set in the same run.
- **Device check:** O.3.

### B19. "SD /meshcomod" (an upstream name) on Settings > Diagnostics > System Information — fixed
- **Found by:** the robot (monkey, Wi-Fi condition).
- **Fix:** the page says "SD card". The folder itself keeps its name: renaming it would move the owner's data,
  not something for a stability release.

### B20. Crash: typing an emoji after its text field was closed — fixed
- **Found by:** the robot (monkey, no SD card): AddressSanitizer use-after-free in `accentBoxMaybeShow`.
- **Cause:** the keyboard still pointed at a text field whose screen had been closed; the emoji picker typed into
  another field and the accent popup read the deleted one.
- **Fix:** the accent popup checks that the keyboard's field still exists, and lets go of it if not.
- **On the device:** the same pattern would read freed memory: a random crash while typing.

### B21. Crash inside LVGL border drawing (simulator, twice) — fixed
- **Found by:** the robot (monkey, upgrade from 0.4.7), twice in 30-minute runs (robot-full3, then the
  re-run after B22): SEGV in `lv_draw_mask_free_param` from `draw_border_generic` (line 1363), drawing an
  outline (called through the wallpaper draw hook `auroraDrawRect`).
- **Cause (LVGL 8.3 bug, also in the device build):** `draw_border_generic()` creates the outer radius mask
  only when the outer radius is above 0, but its normal path ends by freeing `mask_rout_param` without
  checking. With a square outer edge that struct is uninitialised stack. If the leftover bytes look like a
  radius mask, LVGL follows a garbage pointer. That is why it was rare and did not repeat on demand: it
  depends on what an earlier call left on the stack. On the T-Deck it would be a crash (LoadProhibited) and
  a restart.
- **Fix:** `scripts/build/patch_lvgl_border_mask.py` adds the same `mask_rout_id != LV_MASK_ID_INV` check
  that the function's other path already has. It runs on the apex_tdeck build (pre-script, fail-closed
  if LVGL changes) and on the simulator's LVGL (`web/fetch-deps.sh`). Self-test:
  `python3 scripts/build/patch_lvgl_border_mask.py --self-test`.
- **Also changed:** `auroraFill` gives its corner-cache entry back when LVGL has no free mask slot (a small
  leak found while looking; not the cause).
- **Test:** upgrade-v0.4.7 again for 30 minutes (walk + monkey), then the full robot gate.

### B22. Offline maps stays on "Asking the map server..." forever (0.4.7, Wi-Fi working) — fixed
- **Reported:** Hugo, 0.4.7 on a phone hotspot. The level rows show, the list never comes. (Reported as "B20";
  B20 was already taken.)
- **Checked:**
  - The server: `curl -sI http://maps.apexhq.cloud/catalog.txt` is 200 over plain HTTP, no redirect.
  - The catalog: 27.7 KB, 142 regions + 142 `#sha256` lines since the all-states / counties / cities publish.
- **Causes (code):**
  1. One map worker does both downloads and catalog fetches. While a region downloads (hundreds of MB, an
     hour on a hotspot) a catalog request waits for the whole download. The screen had no deadline, so it
     said "Asking the map server..." until then.
  2. If the worker task could not start (low internal RAM with Wi-Fi on), the request was never answered,
     with the same message forever.
  3. The firmware kept at most 128 regions. With today's catalog, 0.4.7 silently loses 13 states
     (Pennsylvania to Wyoming) and the USA overview.
  4. The catalog was read one byte per call (~28 000 calls), slow on a weak link (capped at 15 s, then partial).
- **Fixes:**
  - A catalog request is answered between download chunks, with its own connection.
  - The screen stops waiting after 30 s and says why: Wi-Fi off, no answer, HTTP error, or low memory.
    "Check server" tries again.
  - The worker failing to start is reported at once.
  - Block reads into a line reader (no whole-file buffer); the wizard shows the KB received.
  - Room for 512 regions (PSRAM). Regions over the limit are counted and shown, never dropped silently.
  - The setup list shows at most 80 rows (around me, then states); every area stays in Map > Download maps,
    by level.
  - `#sha256` lines are skipped as before.
- **Tests:**
  - `test_apex_catalog_size`: today's catalog in 7 block sizes, CRLF, a junk line, a 3x catalog (426
    regions), and over the limit.
  - Robot conditions catalog-live and catalog-3x (State and County lists open with all rows).
  - `tools/release.sh` stops if the live catalog has more regions than the firmware limit, or if
    catalog.txt is not 200 over plain HTTP.
  - `tools/publish-maps.sh` refuses to publish more regions than the limit.
- **Server side, for 0.4.7 (published 2026-12-17):** catalog.txt is now widest first (overview, the 51
  states + DC, counties, cities; `#sha256` lines last, as before). 0.4.7 keeps the first 128: now the
  overview + all 51 states + 67 counties + 9 cities (before: 38 states, no overview). Same 285 lines,
  same bytes. Checked:
  - the 0.4.7 simulator, through 0.4.7's own read loop: old order 23/67/38/0 kept, new order 9/67/51 + overview;
  - the installer's parser (also used by Write maps): the same 142 regions and 142 hashes either way.
  `tools/publish-maps.sh --reorder-catalog` does this without touching the packs. The generator
  (`map_server.py`) writes this order, and `tools/release.sh` fails if a state comes after line 128.
- **0.4.7 devices:** the server cannot fix the wait (it is in the firmware). Only updating to 0.4.8 fixes it.
  Turning Wi-Fi off and on or restarting does not help while a download is queued: pause the download first,
  then Check server.

## Older field reports, fixed but not yet confirmed on the T-Deck

| # | Report | Fixed in | Check |
|---|---|---|---|
| B10 | "Update (keeps data)" bricked the T-Deck | 0.4.1: Update disabled on the installer; release.sh validates every manifest | O.0 (install with erase only) |
| B11 | Clock in UTC after a fresh install; no "Time zone not set" banner on Map | 0.4.1 / 0.4.2 | O.1, O.3 |
| B12 | GPS icon flapping between Fix and Searching | 0.4.2: 30 s hysteresis (host test) | O.10 |
| B13 | Map "Download maps" button did nothing | 0.4.2 | O.11 |
| B14 | SD write error E5 at 74 % of Florida; no Retry button | 0.4.4: silent recovery, Retry now + countdown (host tests) | O.12 |
| B15 | "Around me" with no fix said "Nothing on the server" | 0.4.4 | O.11 |
| B16 | Upstream double-diamond logo on the lock screen | 0.4.1 | O.13 |

## Open

| # | Bug | Status |
|---|---|---|
| B18 | Low battery and sleep/wake with real power states | the simulator has no battery, so on hardware only: O.14 |

## How bugs are found automatically (release gate)

`tools/release.sh` stops the release unless all of these pass:
1. **Host tests** `scripts/run-host-tests.sh` (includes test_apex_v048).
2. **Stack frames** `scripts/apex/check-stack-frames.sh`.
3. **Wizard walk** `scripts/apex/test-wizard-walk.sh`.
4. **Robot** `scripts/apex/robot.sh`:
   - *Walk:* presses every button, switch and tab once.
   - *Monkey:* random taps, holds, drags, keys, Esc, tab changes, sleep/wake, with a fixed seed so a
     failure replays.
   - *Conditions:* fresh, no SD, empty SD, SD with Florida, no GPS, GPS fix, sleep/wake, no SD + no Wi-Fi +
     GPS, and the saved data of 0.4.4 and 0.4.7 (upgrade).
   - *Fails on:* a crash, a hang, the wizard opening by itself, a screen with nothing to tap that Esc does not
     leave, an upstream name (Kaj, wadamesh, MESHCOMOD; the GPL credit is allowed), a LAN address, a 0,0
     position.
   - *Lists for review:* buttons with no visible effect, cut-off text, error text with no button.
