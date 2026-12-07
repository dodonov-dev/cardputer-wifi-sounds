#!/usr/bin/env bash
# Build and flash. Usage: tools/flash.sh [--full] [--no-build] [COMx | /dev/ttyACMx]
# Default writes the app only at 0x10000 (keeps NVS). --full writes the merged factory image at 0x0
# (bootloader + partitions + app): needed once, since the stock firmware uses a different partition table.
# If esptool can't connect: hold G0 (side button) while switching the Cardputer on = download mode.
set -euo pipefail
cd "$(dirname "$0")/.."
FULL=0; BUILD=1; ARG=""
for a in "$@"; do case "$a" in --full) FULL=1 ;; --no-build) BUILD=0 ;; *) ARG="$a" ;; esac; done
source tools/port.sh "$ARG"
B=.pio/build/cardputer_adv
[ "$BUILD" -eq 0 ] || ~/.local/bin/pio run -e cardputer_adv
if [ "$FULL" -eq 1 ]; then ADDR=0x0; BIN=$B/firmware.factory.bin; else ADDR=0x10000; BIN=$B/firmware.bin; fi
# The watchdog reset drops the USB port under esptool, which then reports a pySerial error and exits 1 even though the
# write succeeded: success = the hash check passed (and no other failure).
LOG="$(mktemp)"; trap 'rm -f "$LOG"' EXIT
"${ESPT[@]}" write-flash "$ADDR" "$(winpath "$BIN")" 2>&1 | tr -d '\r' | tee "$LOG" | grep -v '^Writing at' || true
grep -q "Hash of data verified" "$LOG" || { echo "flash.sh: FLASH FAILED" >&2; exit 1; }
echo "flash.sh: flashed $BIN at $ADDR to $PORT, app booting"
