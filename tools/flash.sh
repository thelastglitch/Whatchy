#!/usr/bin/env bash
# Build and flash The Last Glitch, stamping the current local time into the
# firmware so the watch sets its clock on the first boot after flashing.
# The watch must be in bootloader mode (hold top-left + top-right, release
# top-left first) or otherwise show up as /dev/ttyACM0.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$HERE/../LastGlitch"
E="$HOME/.cache/watchy-build"
C=(--config-file "$E/arduino-cli.yaml")
FQ=esp32:esp32:esp32s3:FlashSize=8M,PartitionScheme=default_8MB,USBMode=default
PORT="${PORT:-/dev/ttyACM0}"
LEAD="${LEAD:-16.5}"   # seconds from stamping to the watch starting (rebuild + upload + boot)

arduino-cli "${C[@]}" compile -b "$FQ" --output-dir "$E/lg" "$SKETCH" >/dev/null   # warm build
trap 'rm -f "$SKETCH/buildstamp.h"' EXIT   # never leave a stale stamp behind
python3 -I "$HERE/stamp_time.py" "$SKETCH" "$LEAD"
arduino-cli "${C[@]}" compile -b "$FQ" --output-dir "$E/lg" "$SKETCH" >/dev/null
arduino-cli "${C[@]}" upload -p "$PORT" -b "$FQ" --input-dir "$E/lg" | grep -E "verified|resetting" || true
