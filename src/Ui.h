// Listener UI (DESIGN.md section 4): 240x135 display and keyboard. Runs only in the Arduino loop task; it never
// touches audio or radio state itself. The app fills a Frame (live scene or test fixture) and calls draw() at 10 Hz;
// only regions whose content changed are redrawn.
#pragma once
#include <stdint.h>
#include "Scene.h"

namespace ui {

struct Frame {
    bool test;              // synthetic fixture mode
    char center[8];         // "Bm", "D", "A:Bm", "A:D"
    bool haveScan, stale, frozen;
    uint32_t scanAgeMs;
    int voiced, seen, volume;
    bool speaker;           // output profile: false = HP, true = SPK
    bool muteMel, muteDrone, muteWet;
    bool present[ws::kMaxVoices];
    ws::ApView rows[ws::kMaxVoices];  // row i = melodic slot i (stable positions)
    int selected;
};

void begin();
void noteOn(int slot, int64_t audibleUs);  // pulse row `slot` for 350 ms from audibleUs (esp_timer time)
void draw(const Frame& f);
// Keys newly pressed since the last call (a held key is not repeated), as command characters (Enter -> 'p',
// Space -> ' '). Call after M5Cardputer.update().
int readKeys(char* out, int max);

// Replays a scripted held-key sequence through the same dispatch logic; true if only new presses come out.
bool keySelfTest(char* log, int len);

const char* authName(uint8_t auth);
void noteName(char* buf, uint8_t midi);  // "F#5", buf >= 5 bytes

}  // namespace ui
