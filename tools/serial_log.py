"""Print the Cardputer's serial output for N seconds (non-interactive, agent-friendly).
Usage: python serial_log.py PORT [SECONDS=10]   (tools/serial.sh --reset reboots the board first, via esptool)
The port is reopened whenever it drops (reboot, crash, USB re-enumeration), so a boot right after start is captured."""
import sys, time, serial

port = sys.argv[1]
secs = float(sys.argv[2]) if len(sys.argv) > 2 and not sys.argv[2].startswith("--") else 10.0


def open_port():
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = port, 115200, 0.1
    s.dtr = s.rts = False  # asserting either would hold the chip in reset / download mode
    s.open()
    return s


s = None
end = time.time() + secs
while time.time() < end:
    if s is None:
        try:
            s = open_port()
        except (serial.SerialException, OSError):
            time.sleep(0.05); continue
    try:
        data = s.read(4096)
    except (serial.SerialException, OSError):
        try: s.close()
        except Exception: pass
        s = None; sys.stdout.write("\n[serial_log: port dropped, reopening]\n"); continue
    if data:
        sys.stdout.write(data.decode("utf-8", "replace")); sys.stdout.flush()
