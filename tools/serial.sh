#!/usr/bin/env bash
# Read serial output. Usage: tools/serial.sh [SECONDS=10] [--reset] [COMx | /dev/ttyACMx]
set -euo pipefail
cd "$(dirname "$0")/.."
SECS=10; RESET=""; ARG=""
for a in "$@"; do case "$a" in --reset) RESET=--reset ;; COM*|/dev/*) ARG="$a" ;; *) SECS="$a" ;; esac; done
source tools/port.sh "$ARG"
"$PY" "$(winpath tools/serial_log.py)" "$PORT" "$SECS" $RESET | tr -d '\r'
