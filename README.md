# APEX Mesh OS

**Off-grid team messaging and maps for the LilyGo T-Deck / T-Deck Plus, on the MeshCore LoRa mesh.**

APEX Mesh OS is a touchscreen + keyboard firmware for the LilyGo T-Deck. It talks to any MeshCore network and to the
MeshCore phone apps, and adds a team-first home screen, delivery tracking, privacy guards, offline maps from your
own map server, and team position sharing that ATAK can read.

Based on MeshCore (MIT) and wadamesh (GPL-3.0).

- **One-click install:** https://APEX_GH_OWNER.github.io/apex-mesh-os/ (Chrome or Edge on a PC)
- **Releases:** https://github.com/APEX_GH_OWNER/apex-mesh-os/releases

## Features
- **APEX home**: tile grid with unread badges, live mini-map, RSSI/SNR graphs, node and repeater counts.
- **Delivery status** on every message: Sending, Sent, Repeated (heard N), Delivered (round trip, hops), Failed (tap to retry).
- **Privacy guards**: lock / warning badges on chats, a "Public: anyone can read" pill, a one-time warning before
  the first send on a public or #hashtag channel, and a QR to share a private channel.
- **Nodes view**: who is online, route, battery of repeaters.
- **Offline maps** on the microSD card, synced automatically over home Wi-Fi from an APEX map server you run
  yourself (OpenStreetMap data rendered on your own PC), or copied from a PC.
- **Team tracking**: shares your GPS position only on a **private** team channel (Public is blocked) in the
  MeshCore TEAM `#TEL`/`#CAP` text format, which MeshCore Open TAK and its ATAK plugin display. Team members appear
  on the T-Deck map with name, fix age, distance and direction.
- **Storage page**: SD card present, FAT32 check, size, free space, maps and history usage.
- Everything from wadamesh: chat, channels, contacts, map, repeater admin, signal tools, Wi-Fi/BLE companion
  (the MeshCore phone app connects at the same time), keyboard, trackball navigation.
- **No phone-home**: no update checks, no app store, no telemetry, no upstream services. Updates are flashed over USB.

## Supported devices
- LilyGo **T-Deck** and **T-Deck Plus** (ESP32-S3, SX1262). One image for both; GPS is used when present
  (T-Deck Plus, or an external GPS).
- Default radio: US/Canada narrow (910.525 MHz, BW 62.5 kHz, SF7). Change it in the first-boot wizard or Settings > Radio.

## microSD card
Maps and message history live on the microSD card. **Use a 32 GB (or smaller) card, formatted FAT32; SanDisk
recommended.** Without a card everything except offline maps works, and the device tells you what to buy.
A large map pack is tens of thousands of small files: on a 32 KB-cluster card each takes 32 KB (a full South
Florida pack, 81k tiles, is about 2.6 GB on the card).

## Install / update
### Easiest: web installer
Open https://APEX_GH_OWNER.github.io/apex-mesh-os/ in Chrome or Edge, put the T-Deck in boot mode
(below), click **Install** (first time, erases the device) or **Update** (keeps contacts, channels and chats).

### Boot mode (needed for any flashing)
1. Power switch ON. 2. Hold the **centre of the trackball** pressed. 3. Plug in USB-C (or press the **reset**
button on the left side). 4. Release the trackball; the screen stays dark.

### Manual (esptool-js or esptool.py), files from the release
| File | Address | When |
|---|---|---|
| `apex-mesh-os-vX.Y.Z-tdeck.bin` | `0x0` | First install (Erase Flash first if coming from other firmware) |
| `otadata-blank.bin` + `apex-mesh-os-vX.Y.Z-tdeck-app.bin` | `0xE000` + `0x10000` | Update without erasing (keeps all data) |

esptool-js: https://espressif.github.io/esptool-js/ , baud 921600, Connect, add the rows above, Program, then reset.

## Maps for you and your friends
Map packs are **not** in this repo or the releases. Two ways to get them:
1. **Copy a card**: unzip a pack zip (made by `render_pack.py --zip`) to the root of a FAT32 card, so it has
   `MAPS/osm/{z}/{x}/{y}.png`; then Map > Options > tile source microSD.
2. **Run your own APEX map server** on any Linux PC with Docker and Python 3 + Pillow:
   ```
   cd scripts/apex/maps
   python3 render_pack.py --prepare --region south-florida --work ~/apex-maps --zip   # Geofabrik extract -> tiles
   python3 map_server.py --port 8097 --packs ~/apex-maps/packs                     # serve on the LAN
   ```
   Edit `regions.json` for your own area (any Geofabrik extract). On the T-Deck: Settings > APEX > Offline maps >
   server `your-pc-ip:8097` > Check server > pick the region > home Wi-Fi > Auto-sync.

Tiles are rendered from OpenStreetMap data (c) OpenStreetMap contributors, ODbL, with the OpenMapTiles schema and
style (c) OpenMapTiles / MapTiler, CC-BY 4.0. Nothing is downloaded from openstreetmap.org's tile servers.

## ATAK
Phones run **MeshCore Open TAK** (Android) + its ATAK plugin; the T-Deck shares its own GPS position on the
private team channel. The T-Deck's Bluetooth serves one phone app at a time (MeshCore app or Open TAK).

## Building
PlatformIO: `pio run -e apex_tdeck -t mergebin` (outputs in `.pio/build/apex_tdeck/`). Optional:
`APEX_MAP_SERVER=host:port` presets the map server address. Host tests: `scripts/run-host-tests.sh`.
APEX code is behind `-D APEX_EXTRAS=1` (files `src/ApexBrand.h`, `src/ui-touch/Apex*`, `src/ui-touch/apex/`,
`scripts/apex/`), so the upstream wadamesh environments still build unchanged.
Upstream wadamesh documentation: [README.wadamesh.md](README.wadamesh.md).

## License and credits
APEX Mesh OS is free software under the **GNU GPL v3.0 or later** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)).
It contains code from **MeshCore** (MIT, Scott Powell / rippleradios.com) and **wadamesh** (GPL-3.0-or-later,
ALLFATHER-BV); APEX's own files are MIT (SPDX headers), combined under the GPL. Anyone who distributes or sells
APEX Mesh OS binaries or devices with it must also provide the complete corresponding source under the GPL.
The device itself lists the licenses under Settings > Device > Open-source licenses.
