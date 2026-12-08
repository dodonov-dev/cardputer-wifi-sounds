# cardputer-wifi-sounds

Firmware for an M5Stack **Cardputer ADV** (ESP32-S3FN8, no PSRAM). Hardware facts: `HARDWARE.md`.
Arduino on ESP-IDF 5.5 via PlatformIO (`pioarduino` platform, pinned in `platformio.ini`) plus the M5Cardputer, M5Unified
and M5GFX libraries.

## Build / flash / log (from WSL)
- Build: `pio run` (pio = `~/.local/bin/pio`)
- Flash: `tools/flash.sh` writes the app only and keeps NVS. `tools/flash.sh --full` writes the whole factory image; it is
  needed once over the stock firmware, or after a partition table change.
- Serial: `tools/serial.sh 10 --reset` reboots the board and prints 10 s of output (non-interactive). Use `pio device monitor -p COMx` only for an interactive session.
- The board normally stays on **Windows**: the scripts find its COM port **by MAC** (`CP_MAC`, default this unit's
  `80:45:6B:77:13:B0`, which is also its USB serial number). The `watches` board, an ESP32-S3 with the same VID/PID, is
  often attached too. Commands go through Windows `python.exe` (esptool 5.x, pyserial), so usbipd is not needed. If the
  board is attached to WSL via usbipd, pass `/dev/ttyACM0`.
- **Resets: always `--after watchdog-reset`** (set in `tools/port.sh`). esptool's default RTS hard reset leaves the S3 in
  ROM download mode when going through Windows' usbser driver: the app never starts and serial stays silent. A watchdog
  reset drops the port, so esptool prints a pySerial error and exits 1. `flash.sh` treats "Hash of data verified" as
  success instead.
- Check whether the chip is stuck in the bootloader: `python.exe -m esptool --chip esp32s3 -p COM15 --before no-reset --after no-reset read-mac`
  (this succeeds only in download mode).
- Flash dump: `python.exe tools/read_flash.py COMx out.bin [size] [mac]` reads in 4 KB blocks. A plain `esptool
  read-flash` died mid-transfer on the stock Glide firmware.
- The app prints a `[N s] heap … | live | …` heartbeat with audio and scan stats every second over serial, so a silent port means the app is not running.
- No connection at all: switch the Cardputer on (side switch). If it still doesn't appear, hold G0 while switching it on to enter download mode.

## What it does / code layout
WiFi scene sonification: every access point gets a fixed note, instrument and loop period, and its signal strength sets
how present it sounds. Spec, mapping formulas and key map: `DESIGN.md` (its "Decisions" block wins over the rest).
- `include/SceneTypes.h`: data contract radio → scene → audio.
- `lib/scene/`: scene logic (hash mapping, AP table, voice allocation, tonal center). Arduino-free; host tests in
  `test/host/`, run with `tools/host_test.sh` (also runs the menu model's tests).
- `src/ScanRadio.*`: passive scan worker (ESP-IDF scan API, core 0). `src/Audio.*` + `src/Synth.*`: 24 kHz render task,
  instruments, reverb, limiter. `src/main.cpp`: wiring, live/test mode, commands, the menu's item table (`kMenu`).
- `src/Ui.*`: all drawing (status bar, scene rows, toasts, menu), through LovyanGFX only. `src/Menu.*`: settings menu
  model, Arduino-free. `src/Keys.*`: keyboard to command characters, with key repeat.
- **Look at the screen without the board**: `tools/ui_preview.sh [OUT_DIR]` builds `src/Ui.cpp` + `src/Menu.cpp` against
  the real M5GFX on the host and writes one PNG per screen plus `sheet.png` (scenario: `test/host/ui_preview.cpp`, with a
  stand-in item table). Run it after any drawing change and read the PNGs.
- Single-character commands work on the keyboard and over serial (`?` lists them; `t` = synthetic test scenes, `w` = dump
  the scene table). The menu can be driven over serial too: `m` opens it, `;` `.` `,` `/` navigate, `p` = Enter, a Tab
  character = next page, `` ` `` closes; every step logs `menu: <page> > <item> = <value>`.
- M5Unified is pinned to 0.3.1: `SpeakerPeek` in `src/Audio.cpp` reads the speaker's internal slot layout. Recheck it
  before bumping the library. The library's speaker task has only ~480 bytes of free stack: keep its release callback tiny.

## References (`ref/`, gitignored, shallow clones)
- `M5Cardputer/`: board lib (keyboard readers: `src/utility/Keyboard/KeyboardReader/TCA8418.cpp`) and examples (mic, buzzer, keyboard, sdcard, ir)
- `M5Unified/`: speaker, mic, power, IMU, and the board pin tables (`src/M5Unified.inl`, grep `CardputerADV`)
- `M5GFX/`: display (`src/board_detect/m5/generated/esp32s3_board_data.hpp`, `cardputer_adv`)
- `M5Cardputer-UserDemo-ADV/`: official ESP-IDF demo (`CardputerADV` branch). See `main/apps/app_wifi_scan`, `app_record`, and `main/hal`
- `Radar-fork-staffordlumsden/`: small MIT PlatformIO app for the ADV: passive WiFi and BLE scan alternating on the shared radio,
  RSSI to distance, SD CSV log (`src/main.cpp`). Built on Arduino 2.x (espressif32 6.7.0): its `pio_guard.py` blocks direct upload.
  This is an independent rewrite. Zeloksa's own Cardputer-ADV-WiFi-BLE-Radar and CSI-Radar are closed source (README + binaries only).
- `Zeloksa-WiFi-BLE-Radar/`: the v4.0 README (feature/UX ideas: promiscuous pps counter, Geiger-style proximity audio)
  and `RadarV4.0.ino.merged.bin`, an untrusted third-party binary. Flash it at 0x0 only if the user agrees, e.g. as a known-good hardware test.
- `esp-csi/`: Espressif's official WiFi CSI examples (ESP-IDF). The Arduino libs here are built with `CONFIG_ESP_WIFI_CSI_ENABLED=1`
- `Bruce/`: large firmware with WiFi scan, sniff, and promiscuous mode written for Cardputer/ADV. Grep, don't read whole
- `awesome-m5stack-cardputer/`: index of community projects
Refresh: `git -C ref/<name> pull --depth 1`.
