"""Print the Cardputer's serial output for N seconds (non-interactive, agent-friendly).
Usage: python serial_log.py PORT [SECONDS=10] [--reset]   (--reset: pulse RTS to reboot first, see the boot log)"""
import sys, time, serial
port = sys.argv[1]
secs = float(sys.argv[2]) if len(sys.argv) > 2 and not sys.argv[2].startswith("--") else 10.0
s = serial.Serial()
s.port, s.baudrate, s.timeout = port, 115200, 0.2
s.dtr = s.rts = False
s.open()
if "--reset" in sys.argv:
    s.rts = True; time.sleep(0.1); s.rts = False
end = time.time() + secs
while time.time() < end:
    data = s.read(4096)
    if data:
        sys.stdout.write(data.decode("utf-8", "replace")); sys.stdout.flush()
