# cardputer-wifi-sounds

Firmware for an M5Stack **Cardputer ADV** (ESP32-S3FN8, no PSRAM). Hardware facts: `HARDWARE.md`.
Arduino on ESP-IDF 5.5 via PlatformIO (`pioarduino` platform, pinned in `platformio.ini`) plus the M5Cardputer, M5Unified
and M5GFX libraries.

## Build / flash / log (from WSL)
- Build: `pio run` (pio = `~/.local/bin/pio`)
- Flash: `tools/flash.sh` writes the app only and keeps NVS. `tools/flash.sh --full` writes the whole factory image; it is
  needed once over the stock firmware, or after a partition table change.
- Serial: `tools/serial.sh 10 --reset` reboots the board and prints 10 s of output (non-interactive). Use `pio device monitor -p COMx` only for an interactive session.
- The board normally stays on **Windows**: the scripts find the VID 303A COM port and run Windows `python.exe`
  (esptool 5.x and pyserial are installed there), so usbipd is not needed. If the board is attached to WSL via usbipd, pass `/dev/ttyACM0`.
- No connection: switch the Cardputer on (side switch). If esptool still fails, hold G0 while switching it on to enter download mode.

## References (`ref/`, gitignored, shallow clones)
- `M5Cardputer/`: board lib (keyboard readers: `src/utility/Keyboard/KeyboardReader/TCA8418.cpp`) and examples (mic, buzzer, keyboard, sdcard, ir)
- `M5Unified/`: speaker, mic, power, IMU, and the board pin tables (`src/M5Unified.inl`, grep `CardputerADV`)
- `M5GFX/`: display (`src/board_detect/m5/generated/esp32s3_board_data.hpp`, `cardputer_adv`)
- `M5Cardputer-UserDemo-ADV/`: official ESP-IDF demo (`CardputerADV` branch). See `main/apps/app_wifi_scan`, `app_record`, and `main/hal`
- `Cardputer-ADV-CSI-Radar/`: WiFi CSI (channel state information) sensing on the ADV
- `Bruce/`: large firmware with WiFi scan, sniff, and promiscuous mode written for Cardputer/ADV. Grep, don't read whole
- `awesome-m5stack-cardputer/`: index of community projects
Refresh: `git -C ref/<name> pull --depth 1`.
