# Sourced by flash.sh / serial.sh: sets PORT to the Cardputer's port and ESPT to an esptool command.
# Board on Windows (default, no usbipd): COMx found by the Cardputer's MAC, Windows-side python.exe + esptool/pyserial.
# Board attached to WSL via usbipd: pass /dev/ttyACM0 (or set CP_PORT) and PlatformIO's python is used.
PORT="${1:-${CP_PORT:-}}"
# Several ESP32-S3 boards share VID/PID 303A:1001 (the watches board is often attached too); each reports its MAC as
# the USB serial number, so the Cardputer is picked by MAC. Override with CP_MAC for another unit.
CP_MAC="${CP_MAC:-80:45:6B:77:13:B0}"
if [ -z "$PORT" ]; then
    PORT="$(powershell.exe -NoProfile -c "Get-PnpDevice -Class Ports -PresentOnly | Where-Object InstanceId -like 'USB\VID_303A*' | ForEach-Object { \$p = (Get-PnpDeviceProperty -InstanceId \$_.InstanceId -KeyName DEVPKEY_Device_Parent).Data; (\$_.FriendlyName -replace '.*\((COM\d+)\).*','\$1') + ' ' + (\$p -split '\\\\')[-1] }" | tr -d '\r' | awk -v m="${CP_MAC^^}" '$2 == m { print $1 }')"
    if [ -z "$PORT" ] && [ -e /dev/ttyACM0 ]; then PORT=/dev/ttyACM0; fi
fi
[ -n "$PORT" ] || { echo "no Cardputer found: is it on (side switch) and on a data cable? (Windows: VID 303A COM port)" >&2; exit 1; }
case "$PORT" in
    COM*) PY=python.exe; winpath() { wslpath -w "$1"; } ;;
    *)    PY="$HOME/.platformio/penv/bin/python"; winpath() { echo "$1"; } ;;
esac
# --after watchdog-reset: the RTS "hard reset" leaves the S3 in ROM download mode when the port is on Windows
# (usbser.sys DTR/RTS handling), so the app never starts. A watchdog reset from inside the chip always boots the app.
ESPT=("$PY" -m esptool --chip esp32s3 --port "$PORT" --baud 921600 --after watchdog-reset)
