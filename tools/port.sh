# Sourced by flash.sh / serial.sh: sets PORT to the Cardputer's port and ESPT to an esptool command.
# Board on Windows (default, no usbipd): COMx found via VID 303A, Windows-side python.exe + esptool/pyserial.
# Board attached to WSL via usbipd: pass /dev/ttyACM0 (or set CP_PORT) and PlatformIO's python is used.
PORT="${1:-${CP_PORT:-}}"
if [ -z "$PORT" ]; then
    PORTS="$(powershell.exe -NoProfile -c "Get-PnpDevice -Class Ports -PresentOnly | Where-Object InstanceId -like 'USB\VID_303A*' | ForEach-Object { \$_.FriendlyName -replace '.*\((COM\d+)\).*','\$1' }" | tr -d '\r' | grep '^COM' || true)"
    if [ -z "$PORTS" ] && [ -e /dev/ttyACM0 ]; then PORTS=/dev/ttyACM0; fi
    [ "$(printf '%s\n' "$PORTS" | grep -c .)" -le 1 ] || { echo "several Espressif ports ($(echo $PORTS)): pass one or set CP_PORT" >&2; exit 1; }
    PORT="$PORTS"
fi
[ -n "$PORT" ] || { echo "no Cardputer found: is it on (side switch) and on a data cable? (Windows: VID 303A COM port)" >&2; exit 1; }
case "$PORT" in
    COM*) PY=python.exe; winpath() { wslpath -w "$1"; } ;;
    *)    PY="$HOME/.platformio/penv/bin/python"; winpath() { echo "$1"; } ;;
esac
ESPT=("$PY" -m esptool --chip esp32s3 --port "$PORT" --baud 921600)
