# platy-aprs

**APRS in your pocket.** Firmware that turns an ESP32 handheld into a complete APRS station: it beacons your
position, sends and receives messages, lists and maps the stations around you, and can act as an iGate and
digipeater. It works over a Bluetooth KISS TNC (your handheld radio), the board's own LoRa radio, a KISS TNC on
the network (Direwolf) or APRS-IS alone, and every setting can be changed on the device itself or on a built-in
web page.

<p align="center"><img src="docs/splash@3x.png" width="480" alt="platy-aprs splash screen: a platypus saying CQ CQ"></p>

## Features

- **Radio links:** a Bluetooth LE KISS TNC (BTECH/Vero VR-N76 and VR-N7600, Mobilinkd TNC3/TNC4, or any BLE
  KISS device), the built-in LoRa radio running LoRa APRS, or a KISS TNC over TCP (Direwolf, a network TNC; Tab5
  and CardputerZero) or a serial port (CardputerZero).
- **Beaconing** from GPS with SmartBeaconing, at a fixed interval, or from a fixed position.
- **Messaging** with acks and retries, quick messages, spell suggestions, favorites and new-message alerts (sound, a blinking light on the Mesh Deck and vibration with its LoRa Pager, the keyboard backlight on the T-Deck Plus, T-LoRa Pager and T-Deck Pro).
- **Stations, a live packet monitor and a map** with offline OpenStreetMap tiles and a heat map of activity.
- **APRS-IS client, iGate (RF → IS and IS → RF messages) and WIDE1-1 digipeater.**
- **Every setting on the device and on the web:** the device's Settings menu (and the CardputerZero's desktop
  app) can change everything the web interface can; the web adds messaging, monitoring and a JSON API.
- **Over-the-air updates**, signed and verified on the device before it switches to them.
- **Screen timeout** with pocket-safe wake buttons (or a double tap on touch screens), backups to file or SD card, and a packet log on SD.

## Supported boards

| Board | Radio | Input | Build env |
|---|---|---|---|
| Elecrow ThinkNode M9 | LR1110 | Keypad, d-pad | `m9` |
| Seeed Wio Tracker L2 | SX1262 | Touch, buttons | `wio-tracker-l2` |
| LilyGo T-Deck Plus | SX1262 | Keyboard, trackball, touch | `tdeck-plus` |
| Attaky Mesh Deck (LoRa Junior, Pager or Pager 1W) | SX1262 | Keyboard module, d-pad, touch | `mesh-deck` |
| Elecrow CrowPanel Advance 3.5 | SX1262 (expansion module) | Touch | `crowpanel-35` |
| Elecrow CrowPanel Advance 5.0 | SX1262 (wireless module) | Touch | `crowpanel-50` |
| LilyGo T-LoRa Pager | SX1262 | Keyboard, scroll wheel | `tlora-pager` |
| LilyGo T-Deck Pro (e-paper) | SX1262 | Keyboard, touch | `tdeck-pro` |
| Nicolai Electronics Tanmatsu | SX1262 (via the ESP32-C6) | Keyboard | `tanmatsu` |
| M5Stack Tab5 | None: APRS-IS, BLE or TCP KISS TNC | Touch, tilt (auto-rotation) | `tab5` |
| M5Stack CardputerZero (Linux) | SX1262 (Cap LoRa-1262) | Keyboard; GTK desktop app | `linux/build.sh` |

The CrowPanels aside, all have GPS; on the 3.5 it is an optional module on its UART connector, and the 5.0 has
none. Neither CrowPanel has a battery. The Mesh Deck has an SD card and sound only with a LoRa Pager fitted, and the
CrowPanel 5.0 has no usable SD card, so without one they keep no map tile cache, packet log or SD backups. The T-Deck Plus and Mesh Deck builds are newer and less tested than the
others, and the CrowPanel, T-LoRa Pager, T-Deck Pro and Tanmatsu builds have not been tested on hardware yet.
The Tanmatsu (ESP32-P4) has no Bluetooth, so it uses its LoRa radio rather than a TNC, and no GPS.
The Tab5 (ESP32-P4, 5" 1280×720) has no LoRa radio or GPS: it is an APRS-IS monitor and messaging station, and
reaches RF through a Bluetooth KISS TNC or a KISS TNC over TCP. Its screen follows how it is held (or a fixed
orientation).
The CardputerZero runs Platy APRS as a Linux app (a `.deb`) with an LCD app and a GTK desktop app: see
[docs/CARDPUTER_ZERO.md](docs/CARDPUTER_ZERO.md).

## Install

Download `platy-aprs-<board>-<version>.bin` for your board from [Releases](../../releases) and flash it at
`0x0`, any of these ways:

- In the browser with [esptool-js](https://espressif.github.io/esptool-js/) (Chrome or Edge): connect, add the file at address `0x0`, program.
- With the `flash.sh` attached to each release: `./flash.sh platy-aprs-<board>-<version>.bin /dev/ttyUSB0`
  (macOS: `/dev/cu.usbmodem*` or `/dev/cu.wchusbserial*`).
- With esptool: `esptool.py write_flash 0x0 platy-aprs-<board>-<version>.bin`

After that, updates come over the air (**Settings → Firmware update**), and your settings are kept. The
`-ota.bin` images are the same firmware without the bootloader, for flashing at `0x10000` by hand.

## Quick start

1. Power on. The device opens a Wi-Fi network named `PLATY-APRS-XXXX` and shows a QR code to join it.
2. Join it and open `http://192.168.4.1`.
3. Enter your callsign on the **Station** tab, your Wi-Fi on the **Wi-Fi** tab, and save.
4. Pair your radio on the **Radio** tab (or switch to the built-in LoRa radio there).
5. Your position beacons once there is a GPS fix. Messages, stations and the map are on the device's home menu.

**[The user guide](docs/USAGE.md)** covers everything else: controls on each board, beaconing, messaging,
APRS-IS and iGating, the map, updates, backups, troubleshooting and the web API.

Transmitting on APRS frequencies requires an amateur radio licence.

## Building

You need [PlatformIO](https://platformio.org/install/cli).

```sh
scripts/build-upload-monitor.sh            # pick a board, build, flash, open the serial monitor
scripts/build-upload-monitor.sh -m -p /dev/cu.wchusbserial10   # a given board and port (-9 M9, -w Wio, -t T-Deck Plus, -m Mesh Deck, -3 CrowPanel 3.5, -5 CrowPanel 5.0, -l Pager, -P T-Deck Pro, -T Tanmatsu, -X Tab5)
scripts/build-upload-monitor.sh -B         # build every board and print a summary
scripts/build-upload-monitor.sh -Z         # CardputerZero .deb (Docker), installed over ssh
pio test -e native                         # unit tests on the host
```

Other flags: `-e` erase the flash first, `-c` clean build, `-d` debug build, `-n` don't open the monitor.
Debug builds (`-DPLATY_SERIAL_KEYS`) accept key codes on the serial console and serve a raw RGB565 screen dump
at `/api/debug/screen` (`?splash=1` renders the splash screen).

Notes:

- **M9:** preproduction units' LR1110 radios run old firmware that rejects one RadioLib setup command;
  `tools/patch_radiolib_lr11x0.py` patches RadioLib at build time so `begin()` succeeds.
- **Mesh Deck:** it stays halted after a USB upload; power-cycle it to boot.
- **Splash art:** `python3 tools/gen_splash.py` regenerates `src/ui/splash_img.c` (`--png` writes a preview).

### Layout

| Path | |
|---|---|
| `src/aprs`, `src/ax25`, `src/kiss`, `src/util` | Packet encoding, parsing, iGate/digipeater rules (host-testable, no Arduino) |
| `src/hal` | Board support: pins, display, input, screen power, GPS, SD |
| `src/transport` | BLE KISS TNC, KISS TNC over TCP/serial and LoRa APRS links |
| `src/net` | Wi-Fi, APRS-IS client, web server and web UI |
| `src/services` | Beaconing, messaging, station store, routing, alerts, backups, packet log, OTA |
| `src/ui` | LVGL screens and the map |
| `test/` | Unity tests for the host-testable code |

## Releases

```sh
scripts/release.sh                             # help: every mode and option
scripts/release.sh --dist-only                 # build release images for every board into dist/, release nothing
scripts/release.sh --dist-only --only m9,mesh-deck --no-clean
scripts/release.sh --notes-only                # draft RELEASE_NOTES.md from the commits since the last tag
scripts/release.sh -y --use-committed-notes    # release: bump the patch version, dispatch the Release workflow
scripts/release.sh --release --version 0.2.0   # release an exact version
```

`dist/` holds, per board, `platy-aprs-<board>-vX.Y.Z.bin` (factory image), `-ota.bin` (app image) with its
`-ota.bin.sig` signature, and `.elf` (symbols), plus `flash.sh`, `BUILD-INFO.txt` and `SHA256SUMS`. A dist-only
build is versioned from `VERSION`, with `+<commit>` (and `.custom` for uncommitted changes) unless it is the
tagged release commit, and is signed only when `ota_signing_key.pem` is present.

A release ships only committed work on a branch in sync with origin. The script picks the version and dispatches
`.github/workflows/release.yml`, which runs in the `release` environment: it builds every board, signs the OTA
images with the `OTA_SIGNING_KEY` secret (after checking it matches `src/ota_signing_pubkey.h`), commits
`VERSION`, tags `v<version>`, publishes the images, and keeps the `.elf` files as a workflow artifact.
`--build-local` does the same on your machine. A second job then builds the CardputerZero `.deb` from the tag on an
arm64 runner and attaches it, and a third publishes that `.deb` to the CardputerZero App Store with
`czdev publish` from `linux/packaging` (its `app-builder.json`, icon and screenshots). That job runs in the `store`
environment, whose `CZDEV_CREDENTIALS` secret is the maintainer's `~/.czdev/credentials`; it syncs the
`<user>/packages` fork first, since a stale fork makes the publish fail. `.github/workflows/build.yml` builds every board from a clean
checkout on each push and pull request, runs the unit tests and checks flash headroom; it publishes nothing.

### Over-the-air updates

Devices fetch updates over plain HTTP from `http://ota.platy.sumat.org/firmware`, a proxy for this repo's GitHub
releases (`/latest`, then `/<tag>/platy-aprs-<board>-<tag>-ota.bin` and its `.sig`). The image is hashed as it
downloads, and its ECDSA P-256 signature is checked against the public key compiled into the firmware before the
new image is made bootable, so a tampered or corrupt download is never run. The private key
(`ota_signing_key.pem`) is git-ignored and must never be lost: devices accept updates signed with it alone.

## License

GPL-3.0-or-later; see [LICENSE](LICENSE). Board pin maps, bring-up sequences and the OTA design follow
camillia-mt, and the Mesh Deck keyboard layout comes from the [wadamesh](https://github.com/ALLFATHER-BV/wadamesh)
MeshCore port; both are GPL-3.0-or-later. The spell-check engine comes from camillia-mt, and its English word list
(`dict/en.txt`) is derived from [FrequencyWords](https://github.com/hermitdave/FrequencyWords) by Hermit Dave,
CC-BY-SA-4.0. Map data © OpenStreetMap contributors.
