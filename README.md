# APEX Mesh OS for MeshCore

**MeshCore firmware for the LilyGo T-Deck / T-Deck Plus. Works with the MeshCore network and the MeshCore phone
app. This is NOT Meshtastic.** Off-grid team messaging and maps on the MeshCore LoRa mesh.

APEX Mesh OS is a touchscreen + keyboard firmware for the LilyGo T-Deck. It talks to any MeshCore network and to the
MeshCore phone apps, and adds a team-first home screen, delivery tracking, privacy guards, offline maps from your
own map server, and team position sharing that ATAK can read.

Based on MeshCore (MIT) and wadamesh (GPL-3.0).

- **One-click install:** https://xxdjhugoxx.github.io/apex-mesh-os/ (Chrome or Edge on a PC). Pick a version:
  **Stable** (tested on a T-Deck) or **Beta** (for testers, may have bugs). Until a version is marked Stable,
  every version is a Beta.
- **Releases:** https://github.com/xxdjhugoxx/apex-mesh-os/releases

## Features
- **APEX home**: tile grid with unread badges, live mini-map, RSSI/SNR graphs, node and repeater counts.
- **Delivery status** on every message: Sending, Sent, Repeated (heard N), Delivered (round trip, hops), Failed (tap to retry).
- **Privacy guards**: lock / warning badges on chats, a "Public: anyone can read" pill, a one-time warning before
  the first send on a public or #hashtag channel, and a QR to share a private channel.
- **Nodes view**: who is online, route, battery of repeaters.
- **Offline-first maps** on the microSD card, by region: City (15 mi, street to house level), County, State,
  Country. One file per region, downloaded over Wi-Fi from an APEX map server you run yourself (OpenStreetMap data
  rendered on your own PC), resumable, with size vs free space shown first. Nothing streams while you browse; the
  zoom stops at the most detailed level installed, and areas you have not downloaded say so instead of going white.
- **Team tracking**: shares your GPS position only on a **private** team channel (Public is blocked) in the
  MeshCore TEAM `#TEL`/`#CAP` text format, which MeshCore Open TAK and its ATAK plugin display. Team members appear
  on the T-Deck map with name, fix age, distance and direction.
- **Storage page**: card size vs usable volume (warns about old partitions), FAT32 check, real cluster size,
  free space, maps and history usage.
- **Time that is right**: time zones with automatic daylight saving (POSIX rules), time from Wi-Fi or GPS,
  a DST Auto/On/Off switch and a one-tap +/- 1 hour fix; the first-boot wizard suggests the zone from GPS.
- Everything from wadamesh: chat, channels, contacts, map, repeater admin, signal tools, Wi-Fi/BLE companion
  (the MeshCore phone app connects at the same time), keyboard, trackball navigation.
- **No phone-home**: no update checks, no app store, no telemetry, no upstream services. Updates are flashed over USB.

## Supported devices
- LilyGo **T-Deck** and **T-Deck Plus** (ESP32-S3, SX1262). One image for both; GPS is used when present
  (T-Deck Plus, or an external GPS).
- Default radio: US/Canada narrow (910.525 MHz, BW 62.5 kHz, SF7). Change it in the first-boot wizard or Settings > Radio.

## microSD card
Maps and message history live on the microSD card. **Use a 16 or 32 GB card, formatted FAT32 as ONE volume
(SD Card Formatter); SanDisk recommended.** A card that once held a Raspberry Pi system has old partitions the
T-Deck cannot use: Settings > APEX > Storage warns about it. A county is 30-110 MB, a 15-mile city 100-170 MB.

## Install / update
### Easiest: web installer
Open https://xxdjhugoxx.github.io/apex-mesh-os/ in Chrome or Edge, put the T-Deck in boot mode
(below), pick a version and click **Install**. Install erases the T-Deck (contacts, channels, chats and settings on
the device; the microSD card is not touched). When it says done, **unplug the USB cable and press reset** (or switch
the T-Deck off and on): a dark screen right after flashing means the chip is still in boot mode.

> The installer's **Update (keeps data)** button is switched off for now. An update from 0.3 to 0.4 through it left
> a T-Deck with a dark screen, and updating without erasing is not proven on hardware yet. It comes back once it
> is. Updating by hand (table below) is for advanced users; if the screen stays dark, install the full image.

### Boot mode (needed for any flashing)
1. Power switch ON. 2. Hold the **centre of the trackball** pressed. 3. Plug in USB-C (or press the **reset**
button on the left side). 4. Release the trackball; the screen stays dark.

### Manual (esptool-js or esptool.py), files from the release
| File | Address | When |
|---|---|---|
| `apex-mesh-os-vX.Y.Z-tdeck.bin` | `0x0` | First install (Erase Flash first if coming from other firmware) |
| `otadata-blank.bin` + `apex-mesh-os-vX.Y.Z-tdeck-app.bin` | `0xE000` + `0x10000` | Update without erasing (advanced, not proven yet: see above) |

esptool-js: https://espressif.github.io/esptool-js/ , baud 921600, Connect, add the rows above, Program, then unplug and press reset.

## Maps for you and your friends
Map packs are **not** in this repo or the releases. Each region is one PMTiles file:
1. **Run your own APEX map server** on any Linux PC with Docker and Python 3 + Pillow (`scripts/apex/maps/`):
   ```
   python3 catalog.py ...            # regions: counties, cities (15 mi), state, country, with tile counts
   python3 render_catalog.py --catalog catalog.json --work ~/apex-maps --threads 3   # -> packs-v4/<id>.pmtiles
   python3 map_server.py --port 8097 --regions ~/apex-maps/packs-v4                  # /catalog.txt, /packs/<id>.pmtiles
   ```
   On the T-Deck: Settings > APEX > Offline maps > server `your-pc-ip:8097` > Check server > Add a region.
2. **Copy from a PC**: put `<id>.pmtiles` on the FAT32 card as `MAPS/<id>/<id>.pmtiles`.

Tiles are rendered from OpenStreetMap data (c) OpenStreetMap contributors, ODbL, with the OpenMapTiles schema and
style (c) OpenMapTiles / MapTiler, CC-BY 4.0. Nothing is downloaded from openstreetmap.org's tile servers.

## ATAK
Phones run **MeshCore Open TAK** (Android) + its ATAK plugin; the T-Deck shares its own GPS position on the
private team channel. The T-Deck's Bluetooth serves one phone app at a time (MeshCore app or Open TAK).

## Building
PlatformIO: `pio run -e apex_tdeck -t mergebin` (outputs in `.pio/build/apex_tdeck/`). Optional:
`APEX_MAP_SERVER=host:port` presets the map server address, `APEX_TZ=<zone id>` the time zone (see
`src/helpers/TimeZones.h`; without it the wizard asks). Host tests: `scripts/run-host-tests.sh`.
APEX code is behind `-D APEX_EXTRAS=1` (files `src/ApexBrand.h`, `src/ui-touch/Apex*`, `src/ui-touch/apex/`,
`scripts/apex/`), so the upstream wadamesh environments still build unchanged.
Upstream wadamesh documentation: [README.wadamesh.md](README.wadamesh.md).

## License and credits
APEX Mesh OS is free software under the **GNU GPL v3.0 or later** (see [LICENSE](LICENSE) and [NOTICE](NOTICE)).
It contains code from **MeshCore** (MIT, Scott Powell / rippleradios.com) and **wadamesh** (GPL-3.0-or-later,
ALLFATHER-BV); APEX's own files are MIT (SPDX headers), combined under the GPL. Anyone who distributes or sells
APEX Mesh OS binaries or devices with it must also provide the complete corresponding source under the GPL.
The device itself lists the licenses under Settings > Device > Open-source licenses.
