// Listener UI (DESIGN.md section 4) on the 240x135 display. Runs only in the Arduino loop task; it never touches audio
// or radio state itself. The app fills a Frame (live scene or test fixture, plus the menu) and calls draw() at 10 Hz
// and after every key; only regions whose content changed are redrawn. Keyboard input is in Keys.h.
#pragma once
#include <M5GFX.h>
#include <stdint.h>
#include "Menu.h"
#include "Scene.h"

namespace ui {

struct Frame {
    int64_t nowUs;          // esp_timer time of this frame: row pulses and toasts are timed against it
    bool test;              // synthetic fixture mode
    char center[8];         // "Bm", "D", "A:Bm", "A:D"
    bool haveScan, stale, frozen;
    uint32_t scanAgeMs;
    int voiced, seen;
    int volumePct;          // 0..100
    int battery;            // 0..100, negative = unknown (no icon)
    bool speaker;           // output profile: false = HP, true = SPK
    bool muteMel, muteDrone, muteWet;
    bool present[ws::kMaxVoices];
    ws::ApView rows[ws::kMaxVoices];  // row i = melodic slot i (stable positions)
    int selected;
    menu::View menu;        // open = the menu replaces the rows and the detail area
};

void begin(lgfx::LovyanGFX& display);      // a 240x135 (landscape) target: the panel, or a sprite on the host
void noteOn(int slot, int64_t audibleUs);  // pulse row `slot` for 350 ms from audibleUs (esp_timer time)
// Feedback for a direct key, shown in the detail area until untilUs. level < 0: `text` alone in large type (at most
// 19 characters). level 0..100: `text` as a label of at most 6 characters, a bar and the percentage.
void toast(const char* text, int level, int64_t untilUs);
void draw(const Frame& f);

const char* authName(uint8_t auth);
void noteName(char* buf, uint8_t midi);  // "F#5", buf >= 5 bytes

}  // namespace ui
