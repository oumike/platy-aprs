#!/bin/bash
# Build, upload and monitor a firmware target.
#
#   scripts/build-upload-monitor.sh                  device menu (needs a terminal), then build + upload + monitor
#   scripts/build-upload-monitor.sh --wio-tracker-l2 [--port /dev/cu.usbmodem101]
#   scripts/build-upload-monitor.sh -B               build every target, print a pass/fail summary
#   scripts/build-upload-monitor.sh -Z [--cz-host USER@HOST]   CardputerZero .deb, installed over ssh
#
# Options:
#   -9, --m9               Elecrow ThinkNode M9
#   -w, --wio-tracker-l2   Seeed Wio Tracker L2
#   -t, --tdeck-plus       LilyGo T-Deck Plus
#   -m, --mesh-deck, --attaky  Attaky Mesh Deck: LoRa Junior, Pager or Pager 1W (left halted
#                          after upload: power-cycle it)
#   -3, --crowpanel-35     Elecrow CrowPanel Advance 3.5
#   -5, --crowpanel-50     Elecrow CrowPanel Advance 5.0
#   -l, --tlora-pager      LilyGo T-LoRa Pager
#   -P, --tdeck-pro        LilyGo T-Deck Pro
#   -T, --tanmatsu         Nicolai Electronics Tanmatsu (tries its two Espressif USB ports: P4 and C6)
#   -X, --tab5             M5Stack Tab5
#   -Z, --cardputer-zero   M5Stack CardputerZero: a Linux app, not firmware. Builds the .deb in
#                          Docker (linux/build.sh --deb) and installs it over ssh with apt; no monitor.
#                          With -B, builds only (linux/build.sh).
#   --cz-host USER@HOST    CardputerZero to install on (default $PLATY_CZ_HOST, else mike@basil);
#                          needs key auth and passwordless sudo
#   -p, --port PORT        upload/monitor port (default: PlatformIO auto-detect)
#   -e, --erase            erase flash before uploading (wipes config; M9: one esptool session)
#   -c, --fullclean        full clean before building
#   -d, --debug            debug build (-DPLATY_SERIAL_KEYS: raw key codes from the serial console)
#   -B, --just-build       build only; with no device flag, sweep every target
#   -n, --no-monitor       upload without opening the monitor
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

ENV_NAME=""
PORT=""
ERASE=false
FULLCLEAN=false
DEBUG=false
JUST_BUILD=false
MONITOR=true
# The CardputerZero is a Linux app, not a PlatformIO env: built in Docker by
# linux/build.sh and installed over ssh as a .deb (as camillia-mt does).
CARDPUTER_ZERO=false
CZ_HOST="${PLATY_CZ_HOST:-mike@basil}"

# Every firmware [env:NAME] in platformio.ini (host-side 'native' excluded), so
# a new target is covered by --just-build without touching this script.
all_envs() { sed -n 's/^\[env:\(.*\)\]$/\1/p' platformio.ini | grep -v '^native$'; }

env_label() {
	case "$1" in
		m9)             echo "Elecrow ThinkNode M9" ;;
		wio-tracker-l2) echo "Seeed Wio Tracker L2" ;;
		tdeck-plus)     echo "LilyGo T-Deck Plus" ;;
		mesh-deck)      echo "Attaky Mesh Deck" ;;
		crowpanel-35)   echo "Elecrow CrowPanel Advance 3.5" ;;
		crowpanel-50)   echo "Elecrow CrowPanel Advance 5.0" ;;
		tlora-pager)    echo "LilyGo T-LoRa Pager" ;;
		tdeck-pro)      echo "LilyGo T-Deck Pro" ;;
		tanmatsu)       echo "Nicolai Electronics Tanmatsu" ;;
		tab5)           echo "M5Stack Tab5" ;;
		*)              echo "$1" ;;
	esac
}

format_duration() {
	local t="$1"
	if (( t >= 3600 )); then printf '%dh %02dm %02ds' $((t / 3600)) $((t % 3600 / 60)) $((t % 60))
	else printf '%dm %02ds' $((t / 60)) $((t % 60)); fi
}

usage() { sed -n '2,31p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [[ $# -gt 0 ]]; do
	case "$1" in
		-9|--m9)             ENV_NAME="m9" ;;
		-w|--wio-tracker-l2) ENV_NAME="wio-tracker-l2" ;;
		-t|--tdeck-plus)     ENV_NAME="tdeck-plus" ;;
		-m|--mesh-deck|--attaky) ENV_NAME="mesh-deck" ;;
		-3|--crowpanel-35)   ENV_NAME="crowpanel-35" ;;
		-5|--crowpanel-50)   ENV_NAME="crowpanel-50" ;;
		-l|--tlora-pager)    ENV_NAME="tlora-pager" ;;
		-P|--tdeck-pro)      ENV_NAME="tdeck-pro" ;;
		-T|--tanmatsu)       ENV_NAME="tanmatsu" ;;
		-X|--tab5)           ENV_NAME="tab5" ;;
		-Z|--cardputer-zero) CARDPUTER_ZERO=true ;;
		--cz-host)           CZ_HOST="${2:?--cz-host needs a value}"; shift ;;
		--cz-host=*)         CZ_HOST="${1#--cz-host=}" ;;
		-p|--port)           PORT="${2:?--port needs a value}"; shift ;;
		-e|--erase)          ERASE=true ;;
		-c|--fullclean)      FULLCLEAN=true ;;
		-d|--debug)          DEBUG=true ;;
		-B|--just-build)     JUST_BUILD=true ;;
		-n|--no-monitor)     MONITOR=false ;;
		-h|--help)           usage 0 ;;
		*) echo "Unknown option: $1" >&2; usage 1 ;;
	esac
	shift
done

# CardputerZero: build the .deb in Docker, then install it on the device. With
# --just-build, build only. Docker is started if needed and closed again
# afterwards if this script started it and nothing else is running in it. The
# subshell keeps the cleanup traps local.
run_cardputer_zero() (
	started_docker=false
	stop_cz_docker() {
		[[ "$started_docker" == true ]] || return 0
		started_docker=false
		local containers
		if ! containers="$(docker ps -q)"; then
			echo "[CZ] Could not check running containers; leaving Docker open." >&2
			return 1
		fi
		if [[ -n "$containers" ]]; then
			echo "[CZ] Other containers are running; leaving Docker open."
			return 0
		fi
		echo "[CZ] Closing Docker..."
		if ! osascript -e 'tell application "Docker" to quit'; then
			echo "[CZ] Could not close Docker." >&2
			return 1
		fi
	}
	trap 'status=$?; trap - EXIT; stop_cz_docker || status=1; exit "$status"' EXIT
	trap 'exit 130' INT
	trap 'exit 143' TERM
	if ! docker info >/dev/null 2>&1; then
		if [[ "$(uname)" == Darwin ]]; then
			if ! docker_running="$(osascript -e 'application "Docker" is running')"; then
				echo "[CZ] Could not determine whether Docker is already open." >&2
				exit 1
			fi
			if [[ "$docker_running" == false ]]; then
				echo "[CZ] Starting Docker..."
				open -a Docker
				started_docker=true
			else
				echo "[CZ] Waiting for Docker..."
			fi
			for _ in $(seq 1 60); do
				docker info >/dev/null 2>&1 && break
				sleep 2
			done
		fi
		if ! docker info >/dev/null 2>&1; then
			echo "[CZ] Docker is not running; linux/build.sh needs it." >&2
			exit 1
		fi
	fi

	start=$(date +%s)
	if $FULLCLEAN; then
		echo "[CZ] Full clean (linux/build)..."
		rm -rf linux/build
	fi
	if $JUST_BUILD; then
		echo "[CZ] Build (CardputerZero apps)..."
		linux/build.sh
		stop_cz_docker
		echo "[CZ] Built in $(format_duration $(( $(date +%s) - start )))"
		exit 0
	fi

	echo "[CZ] Build and package (CardputerZero .deb)..."
	linux/build.sh --deb
	stop_cz_docker
	deb="$(ls -t linux/build/platy-aprs-cardputer-zero-*_arm64.deb 2>/dev/null | head -1)"
	if [[ -z "$deb" ]]; then
		echo "[CZ] No .deb produced in linux/build/." >&2
		exit 1
	fi
	remote="/tmp/$(basename "$deb")"
	echo "[CZ] Installing $(basename "$deb") on $CZ_HOST..."
	# On a terminal, show scp's transfer bar and apt's install bar (which needs
	# a tty on the far end, hence ssh -t). Piped or in CI, stay quiet.
	if [[ -t 1 ]]; then
		scp "$deb" "$CZ_HOST:$remote"
		ssh -t "$CZ_HOST" "sudo apt-get install -y --reinstall -o Dpkg::Progress-Fancy=1 '$remote' && rm -f '$remote'"
	else
		scp -q "$deb" "$CZ_HOST:$remote"
		ssh "$CZ_HOST" "sudo apt-get install -y --reinstall '$remote' >/dev/null && rm -f '$remote'"
	fi
	echo "[CZ] Installed on $CZ_HOST in $(format_duration $(( $(date +%s) - start )))"
)

check_cz_options() {
	if $ERASE || [[ -n "$PORT" ]] || $DEBUG || [[ -n "$ENV_NAME" ]]; then
		echo "--erase, --port, --debug and device flags are for the ESP32 targets; they do not apply to --cardputer-zero." >&2
		exit 1
	fi
}

if $CARDPUTER_ZERO; then
	check_cz_options
	run_cardputer_zero
	exit
fi

if $DEBUG; then
	export PLATFORMIO_BUILD_FLAGS="${PLATFORMIO_BUILD_FLAGS:-} -DPLATY_SERIAL_KEYS"
fi

# Build sweep: every target, keep going on failure, summarise at the end.
if $JUST_BUILD && [[ -z "$ENV_NAME" ]]; then
	declare -a results=()
	failed=0
	sweep_start=$(date +%s)
	for env in $(all_envs); do
		echo "==> Building $(env_label "$env") [$env]"
		$FULLCLEAN && pio run -e "$env" -t fullclean >/dev/null
		start=$(date +%s)
		size=""
		if pio run -e "$env"; then
			status="PASS"
			bin=".pio/build/$env/firmware.bin"
			[[ -f "$bin" ]] && size="  $(( $(wc -c <"$bin") / 1024 )) KB"
		else
			status="FAIL"; failed=$((failed + 1))
		fi
		results+=("$(printf '%-4s  %-24s %s' "$status" "$(env_label "$env")" "$(format_duration $(( $(date +%s) - start )))")$size")
	done
	echo
	echo "Build summary"
	printf '  %s\n' "${results[@]}"
	echo "  $failed failed, total $(format_duration $(( $(date +%s) - sweep_start )))"
	exit $(( failed > 0 ))
fi

if [[ -z "$ENV_NAME" ]]; then
	mapfile_envs=()
	while IFS= read -r e; do mapfile_envs+=("$e"); done < <(all_envs)
	if [[ ! -t 0 ]]; then
		# Never guess: the board on the port may not be the one assumed.
		echo "No device flag and no terminal to ask: pass one (e.g. --m9)." >&2
		usage 1
	else
	echo "Select a device:"
	for i in "${!mapfile_envs[@]}"; do
		printf '  %d) %s\n' $((i + 1)) "$(env_label "${mapfile_envs[$i]}")"
	done
	cz_choice=$(( ${#mapfile_envs[@]} + 1 ))
	printf '  %d) %s\n' "$cz_choice" "M5Stack CardputerZero (Linux app, installs over ssh to $CZ_HOST)"
	read -rp "> " choice
	if ! [[ "$choice" =~ ^[0-9]+$ ]] || (( choice < 1 || choice > cz_choice )); then
		echo "Invalid choice" >&2
		exit 1
	fi
	if (( choice == cz_choice )); then
		check_cz_options
		run_cardputer_zero
		exit
	fi
	ENV_NAME="${mapfile_envs[$((choice - 1))]}"
	fi
fi

echo "==> $(env_label "$ENV_NAME") [$ENV_NAME]"
PORT_ARGS=()
[[ -n "$PORT" ]] && PORT_ARGS=(--upload-port "$PORT")

print_hashes() {
	local f
	for f in firmware.elf firmware.bin; do
		[[ -f ".pio/build/$ENV_NAME/$f" ]] &&
			echo "$f SHA256: $(shasum -a 256 ".pio/build/$ENV_NAME/$f" | awk '{print $1}')"
	done
	return 0
}

# The Tanmatsu enumerates two USB serial ports: the ESP32-P4 and its ESP32-C6
# radio coprocessor, and PlatformIO's auto-detect can pick the C6. That's
# harmless, since esptool stops on the chip mismatch before writing anything,
# so try each port in turn and keep the first that works (camillia-mt). Only
# Espressif USB serial/JTAG ports (VID 303A) are tried, and only two: a failed
# attempt leaves a board in its ROM bootloader, so any other board plugged in
# is left alone and --port is required instead.
needs_port_fallback() { [[ "$ENV_NAME" == tanmatsu && -z "$PORT" ]]; }

serial_port_candidates() {
	pio device list --serial --json-output 2>/dev/null | python3 -c '
import json, sys
try:
    ports = json.load(sys.stdin)
except ValueError:
    ports = []
for p in ports:
    if "VID:PID=303A:" in p.get("hwid", "").upper():
        print(p["port"])
'
	return 0
}

# pio run -t TARGET against the device; sets PORT to the one that worked.
pio_device_target() {
	local target="$1"
	if ! needs_port_fallback; then
		pio run -e "$ENV_NAME" -t "$target" ${PORT_ARGS[@]+"${PORT_ARGS[@]}"}
		return
	fi
	local ports=() p
	while IFS= read -r p; do ports+=("$p"); done < <(serial_port_candidates)
	if (( ${#ports[@]} == 0 )); then
		echo "No Espressif USB serial ports found for $ENV_NAME. Is the device connected? (or pass --port)" >&2
		return 1
	fi
	if (( ${#ports[@]} > 2 )); then
		echo "Espressif USB serial ports: ${ports[*]}" >&2
		echo "More than the Tanmatsu's two (P4 and C6); pass --port so the other boards are left alone." >&2
		return 1
	fi
	for p in "${ports[@]}"; do
		echo "==> $target on $p"
		if pio run -e "$ENV_NAME" -t "$target" --upload-port "$p"; then
			PORT="$p"
			PORT_ARGS=(--upload-port "$p")
			return 0
		fi
		echo "$target failed on $p"
	done
	echo "$target failed on every port: ${ports[*]}" >&2
	return 1
}

start=$(date +%s)
$FULLCLEAN && pio run -e "$ENV_NAME" -t fullclean
if $JUST_BUILD; then
	pio run -e "$ENV_NAME"
	echo "Built in $(format_duration $(( $(date +%s) - start )))"
	print_hashes
	exit
fi
UPLOAD_TARGET=upload
if $ERASE; then
	# The M9's UART bridge resets between esptool runs; erase and write in one session.
	if [[ "$ENV_NAME" == m9 ]]; then UPLOAD_TARGET=upload_erase
	else pio_device_target erase; fi
fi
# Build once up front so a compile error fails once, not once per port.
needs_port_fallback && pio run -e "$ENV_NAME"
pio_device_target "$UPLOAD_TARGET"
echo "Built and uploaded in $(format_duration $(( $(date +%s) - start )))"
print_hashes

if $MONITOR; then
	# Native-USB boards re-enumerate after the reset; give the port a moment.
	sleep 2
	MON_ARGS=()
	[[ -n "$PORT" ]] && MON_ARGS=(--port "$PORT")
	pio device monitor -e "$ENV_NAME" ${MON_ARGS[@]+"${MON_ARGS[@]}"}
fi
