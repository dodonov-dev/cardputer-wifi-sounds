"""Robust full-flash dump over USB-Serial-JTAG: one connection, 4 KB reads, per-block retries.
(esptool's one-shot read-flash dies with 'Packet content transfer stopped' on long reads from Windows.)
Usage: python read_flash.py PORT OUT.bin [SIZE=0x800000] [EXPECT_MAC]"""
import sys, esptool
port, out = sys.argv[1], sys.argv[2]
size = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x800000
BLK = 0x1000  # 64 KB reads die mid-transfer on some regions (Windows usbser + USB-Serial-JTAG); 4 KB is reliable
esp = esptool.detect_chip(port, 460800)
esp = esp.run_stub()
mac = ":".join(f"{b:02x}" for b in esp.read_mac())
print("MAC", mac, flush=True)
if len(sys.argv) > 4 and mac != sys.argv[4].lower(): sys.exit(f"wrong board: {mac}")
esp.change_baud(921600)
with open(out, "wb") as f:
    for off in range(0, size, BLK):
        for attempt in range(6):
            try:
                data = esp.read_flash(off, BLK); break
            except Exception as e:
                print(f"\n{off:#x} retry {attempt + 1}: {e}", flush=True)
                esp._port.reset_input_buffer()
                if attempt >= 2: esp = esptool.detect_chip(port, 460800).run_stub()
        else:
            sys.exit(f"failed at {off:#x}")
        f.write(data)
        (off + BLK) % 0x100000 or print(f"{(off + BLK) >> 20} MB", flush=True)
print()
esp.hard_reset()
