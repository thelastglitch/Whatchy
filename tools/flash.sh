#!/usr/bin/env bash
# Build and flash The Last Glitch, stamping the current local time into the
# firmware so the watch sets its clock on the first boot after flashing.
# The watch must be in bootloader mode (hold top-left + top-right, release
# top-left first) or otherwise show up as /dev/ttyACM0.
#
# One build only: the stamp is "now + how long the last build took + the
# upload", so it lands within seconds (Settings > SYNC NOW fixes the rest).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$HERE/../LastGlitch"
E="$HOME/.cache/watchy-build"
C=(--config-file "$E/arduino-cli.yaml")
FQ=esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,USBMode=default
PORT="${PORT:-/dev/ttyACM0}"
LAST="$E/last_build_s"
UPLOAD_S="${UPLOAD_S:-25}"   # upload + reset + boot

build_s=$(cat "$LAST" 2>/dev/null || echo 120)
trap 'rm -f "$SKETCH/buildstamp.h"' EXIT   # never leave a stale stamp behind
python3 -I "$HERE/stamp_time.py" "$SKETCH" "$((build_s + UPLOAD_S))"
t0=$(date +%s)
arduino-cli "${C[@]}" compile -b "$FQ" --output-dir "$E/lg" "$SKETCH" >/dev/null
echo $(( $(date +%s) - t0 )) > "$LAST"
echo "build took $(cat "$LAST") s (stamp assumed ${build_s} s)"
for _ in $(seq 60); do [ -e "$PORT" ] && break; sleep 2; done   # wait for the watch
arduino-cli "${C[@]}" upload -p "$PORT" -b "$FQ" --input-dir "$E/lg" | grep -E "verified|resetting" || true
