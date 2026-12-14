#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Screenshots of the desktop app at several window sizes, under Xvfb in the
# build container (run linux/build.sh first). The app gets a throwaway data
# directory with a receive-only APRS-IS login, so there is live traffic to show
# and nothing is ever sent, and a few stored conversations.
#   linux/gtk/screenshots.sh [WxH ...]    -> linux/build/shots/<WxH>-<n>-<section>.png
#                                            and a contact sheet, sheet-<WxH>.png
#   WAIT=<s> sets how long the app runs before the first shot (traffic to show).
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
TAG="$(shasum -a 256 "$HERE/Dockerfile" 2>/dev/null || sha256sum "$HERE/Dockerfile")"
IMAGE="platy-czero-build:${TAG:0:12}"
SIZES="${*:-1280x800 800x480 480x320 320x240}"
WAIT="${WAIT:-12}"
docker run --rm --platform linux/arm64 -v "$ROOT":/src -w /src/linux -e SIZES="$SIZES" -e WAIT="$WAIT" "$IMAGE" bash -c '
set -e
out=build/shots; rm -rf "$out"; mkdir -p "$out"
export PLATY_HOME=/tmp/platy-home
mkdir -p "$PLATY_HOME/fs"
cat >"$PLATY_HOME/fs/config.json" <<EOF
{"station":{"callsign":"PL4TY","ssid":9},
 "gps":{"enabled":false},
 "beacon":{"mode":"off","lat":39.9612,"lon":-82.9988},
 "aprsis":{"enabled":true,"passcode":1,"filter":"r/39.96/-83.0/250"},
 "rfLink":"off"}
EOF
# A few conversations, one unread, for the Messages page.
mkdir -p "$PLATY_HOME/sd/platy"
now=$(date +%s)
cat >"$PLATY_HOME/sd/platy/messages.json" <<EOF
{"nextId":4,"messages":[
 {"peer":"KD8ABC-7","out":false,"state":0,"text":"Heard you on the digi this morning, 73","epoch":$((now-7200)),"via":3},
 {"peer":"KD8ABC-7","out":true,"state":2,"id":"1","text":"Thanks! Testing the new LoRa iGate","epoch":$((now-7000))},
 {"peer":"W8XYZ-9","out":true,"state":4,"id":"2","text":"Are you at the hamfest?","epoch":$((now-3600))},
 {"peer":"N8QRS","out":false,"state":0,"unread":true,"text":"Net starts at 8 on 146.94","epoch":$((now-600)),"via":2}]}
EOF
d=90
for size in $SIZES; do
  w=${size%x*}; h=${size#*x}; d=$((d+1))
  Xvfb :$d -screen 0 ${w}x${h}x24 -nolisten tcp >/dev/null 2>&1 &
  xv=$!
  sleep 1
  DISPLAY=:$d ./build/platy-aprs-gtk >"$out/$size.log" 2>&1 &
  app=$!
  wid=$(DISPLAY=:$d xdotool search --sync --name "Platy APRS" | head -1)
  DISPLAY=:$d xdotool windowmove "$wid" 0 0 windowsize "$wid" "$w" "$h"
  sleep "$WAIT"
  i=1
  for s in home messages stations monitor map settings; do
    DISPLAY=:$d xdotool windowfocus --sync "$wid" key --clearmodifiers ctrl+$i || true
    sleep 2
    [ $s = map ] && sleep 4
    DISPLAY=:$d import -window root "$out/$size-$i-$s.png"
    i=$((i+1))
  done
  kill $app 2>/dev/null || true; wait $app 2>/dev/null || true
  kill $xv 2>/dev/null || true; wait $xv 2>/dev/null || true
  montage "$out/$size"-[1-6]-*.png -tile 3x2 -geometry +4+4 -background "#888" -font DejaVu-Sans "$out/sheet-$size.png"
done
ls "$out"
'
