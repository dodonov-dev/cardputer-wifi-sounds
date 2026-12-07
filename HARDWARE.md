# Cardputer ADV (M5Stack K132-Adv): hardware cheat sheet

Taken from the library sources in `ref/` (M5Unified, M5GFX board_detect, M5Cardputer), not from memory.
`M5.getBoard()` returns `board_M5CardputerADV` (24). The original Cardputer is 14; the libraries handle both.

| Block | Part | Pins / addr | Notes |
|---|---|---|---|
| MCU | StampS3A (ESP32-S3FN8) | — | 8 MB flash, **no PSRAM** (~320 KB RAM). WiFi 2.4 GHz + BLE 5 |
| Display | ST7789V2 1.14" 240x135 | SPI3: SCLK 36, MOSI 35, DC 34, CS 37, RST 33, BL 38 | 40 MHz write, offset 52/40, `setRotation(1)` = landscape |
| Internal I2C | — | SDA 8, SCL 9 (port 1) | keyboard, codec, IMU |
| Keyboard | TCA8418 | I2C 0x34, INT GPIO 11 | 56 keys. **ADV only**: the original Cardputer uses a GPIO matrix |
| Audio codec | ES8311 | I2C 0x18; I2S1: BCK 41, WS 43, DOUT 42 (spk), DIN 46 (mic) | Speaker (amp) and mic go through one codec on one I2S port |
| Audio out | NS4150B amp + 3.5 mm jack (PJ-342) | no GPIO | Mono: the codec's one output feeds the amp and the jack (tip and ring tied). Plugging in switches the amp off in hardware |
| IMU | BMI270 | internal I2C | `M5.Imu` |
| Button G0 | — | GPIO 0 | `M5Cardputer.BtnA`; held at power-on = download mode |
| microSD | — | SPI: SCK 40, MOSI 14, MISO 39, CS 12 | |
| Grove (Port A) | — | SDA 2, SCL 1 | `M5.Ex_I2C` |
| IR LED | — | GPIO 44 | `M5Cardputer/examples/Basic/ir_nec` |
| RGB LED | WS2812 | GPIO 21 | |
| Battery | 1750 mAh | ADC GPIO 10 (x2 divider) | `M5.Power.getBatteryLevel()` |
| EXT header | 14-pin | — | for the LoRa/GPS cap (see `ref/M5Cardputer-UserDemo-ADV/main/hal/cap_lora868`) |

## Gotchas
- **Speaker vs headphones is not software-selectable** (schematic v1.0, sheet 3): the jack's mechanical switch drives the amp
  enable through a transistor. Neither `AMP_EN` nor `HP_DET` reaches a GPIO, so firmware cannot route audio or detect a plug.
- **Speaker and mic are exclusive**: shared ES8311 + I2S port. Call `Speaker.end()` before `Mic.begin()` and the other way round
  (see `ref/M5Cardputer/examples/Basic/mic/mic.ino`).
- No PSRAM: large audio buffers and WiFi plus BLE together are tight. Use the 8 MB flash (LittleFS) or SD for samples.
- M5Unified runs the speaker path (I2S + ES8311) at 48 kHz on the ADV and resamples `playRaw()` data to it. `playRaw()` / `tone()` mix up to 8 virtual channels.
- GPIO 0 is the G0 button, so avoid using it for anything else.
