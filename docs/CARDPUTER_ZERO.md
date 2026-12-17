# Platy APRS on the M5Stack CardputerZero

The CardputerZero is a Raspberry Pi CM0 (aarch64, Debian trixie) with a 320×170 LCD and a keyboard, and the Cap
LoRa-1262 adds an SX1262 radio and GPS. Platy APRS runs on it as a Linux app rather than firmware, shipped as one
`.deb` holding two apps:

| App | Binary | For |
|---|---|---|
| LCD app | `platy-aprs` | The CardputerZero's own screen and keyboard, started from APPLaunch. The same LVGL UI as the ESP32 boards, without the screen timeout or the Wi-Fi screen: the system turns the screen off and sets up Wi-Fi. |
| Desktop app | `platy-aprs-gtk` | A GTK 3 window on a desktop session (HDMI, VNC, or any arm64 Debian desktop), from the **Platy APRS** menu entry. |

Both use the same services as the firmware (beaconing, messaging, routing, iGate and digipeater, APRS-IS, the web
config on port **8073**) and the same settings, in `~/.config/platy-aprs` (`$PLATY_HOME` overrides it). Only one
runs at a time: a second copy says the app is already running.

## Install

From the CardputerZero App Store, or with the `.deb` attached to each [release](../../../releases):

```sh
sudo apt-get install -y ./platy-aprs-cardputer-zero-<version>_arm64.deb
```

The LCD app appears in APPLaunch. The desktop app's menu entry is installed for the user the first time either
app starts, under **Internet** and under a **Radio** submenu.

## The desktop app

The window adapts to its size: from about 720 px wide it shows a sidebar and two-pane views (a conversation list
beside the open conversation, the station list beside the details). Narrower, the sidebar shrinks to a rail of
icons, Messages swaps its conversation list for a dropdown of all conversations, and other two-pane views open one
pane at a time with a Back button. Below about 400 px the sidebar slides in from the ☰ button instead. It works
down to 320×240.

- **Home:** station, RF link, APRS-IS, GPS, traffic and network at a glance; beacon now; connect the TNC.
- **Messages:** conversations, with retries for failed messages and quick messages.
- **Stations:** search and filters (favorites, heard on RF, with a position, weather), details and the last packet.
- **Monitor:** the packet log, filterable, with pause.
- **Map:** OpenStreetMap tiles (cached under `~/.config/platy-aprs/sd/platy/tiles`), stations and your position;
  drag, scroll or double-click to zoom.
- **Settings:** everything the web config has, including the LCD app's brightness and Monitor age refresh. Changes
  apply on **Save**.

Keys: **Ctrl+1…6** switch sections, **Esc** goes back, **Ctrl+Q** quits.

## Building

The build runs in a Debian trixie arm64 container (Docker), so it works from macOS or x86 Linux:

```sh
linux/build.sh            # linux/build/platy-aprs and platy-aprs-gtk
linux/build.sh --deb      # ...and dist/platy-aprs-cardputer-zero-<version>_arm64.deb
scripts/build-upload-monitor.sh -Z [--cz-host USER@HOST]   # build the .deb and install it over ssh
```

The container image is tagged with a hash of `linux/Dockerfile` and is rebuilt only when that changes; the build
tree in `linux/build/` persists, so rebuilds are incremental.

`linux/gtk/screenshots.sh [WxH ...]` runs the desktop app under Xvfb in the same container at several window
sizes (default 1280x800, 800x480, 480x320 and 320x240) with a receive-only APRS-IS login, and writes a screenshot of
each section plus a contact sheet per size to `linux/build/shots/`.

### Layout

| Path | |
|---|---|
| `linux/app` | The Arduino/ESP-IDF shims (files, NVS, Wi-Fi, HTTP, FreeRTOS, serial) and the LCD app's `main` |
| `linux/hal`, `linux/ui` | The LCD, keyboard and board support |
| `linux/platy` | Linux versions of the BLE KISS, OTA, audio, SD and Wi-Fi services (the KISS TCP/serial link is shared with the firmware, in `src/transport/kiss_host.cpp`) |
| `linux/gtk` | The desktop app: `gapp.*` is the frame (header, sidebar, styles, dialogs), `page_*.cpp` the sections |
| `linux/install` | The launcher, menu entries and icons |
| `linux/packaging` | The App Store listing: `app-builder.json`, the icon and screenshots |
