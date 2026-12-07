#!/usr/bin/env bash
# Read serial output. Usage: tools/serial.sh [SECONDS=10] [--reset] [COMx | /dev/ttyACMx]
set -euo pipefail
cd "$(dirname "$0")/.."
SECS=10; RESET=""; ARG=""
for a in "$@"; do case "$a" in --reset) RESET=--reset ;; COM*|/dev/*) ARG="$a" ;; *) SECS="$a" ;; esac; done
source tools/port.sh "$ARG"
if [ -n "$RESET" ]; then  # reboot into the app (see port.sh: RTS alone lands in download mode); the port drops meanwhile
    "${ESPT[@]}" read-mac >/dev/null 2>&1 || true
fi
"$PY" "$(winpath tools/serial_log.py)" "$PORT" "$SECS" | tr -d '\r'
