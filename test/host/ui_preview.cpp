// Renders the UI on a PC: the real src/Ui.cpp and src/Menu.cpp draw into an M5GFX sprite, which is written out as
// PNGs (one per screen, plus sheet.png with all of them). Run with tools/ui_preview.sh.
// All screens are drawn in sequence on one sprite, like on the device, so a region that is not redrawn when it
// should be shows up as stale pixels in the next picture. The menu items here are stand-ins for the table in
// src/main.cpp: same pages, kinds and labels, backed by local variables.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "Menu.h"
#include "Ui.h"

namespace {

int gVol = 15, gBright = 50, gCenter = 0, gFx = 2, gInst = 0;
bool gSpk, gMute[3], gFrozen, gTest, gSweep;

void onOff(menu::Value& v, bool on) {
    v.level = on;
    snprintf(v.text, sizeof v.text, on ? "On" : "Off");
}
void pct(menu::Value& v, int p) {
    v.level = p;
    snprintf(v.text, sizeof v.text, "%d%%", p);
}
void text(menu::Value& v, const char* s) { snprintf(v.text, sizeof v.text, "%s", s); }
int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
bool inTest() { return gTest; }

using menu::Kind;
const char* const kPages[] = {"Sound", "Scene", "Test", "Device"};
const char* const kCenter[] = {"B minor", "D major", "Auto (Bm)"};
const char* const kFx[] = {"Sine 440 Hz", "One voice", "Eight voices", "Stress"};
const char* const kInst[] = {"Bell", "Pluck", "Pad"};
const menu::Item kItems[] = {
    {0, "Volume", "[ ]", Kind::Slider, [](menu::Value& v) { pct(v, gVol); },
     [](int d) { gVol = clampi(gVol + 2 * d, 0, 100); }, nullptr},
    {0, "Output", "o", Kind::Choice, [](menu::Value& v) { text(v, gSpk ? "Speaker" : "Headphones"); },
     [](int) { gSpk = !gSpk; }, nullptr},
    {0, "Melody", "1", Kind::Toggle, [](menu::Value& v) { onOff(v, !gMute[0]); }, [](int) { gMute[0] ^= 1; }, nullptr},
    {0, "Drone", "2", Kind::Toggle, [](menu::Value& v) { onOff(v, !gMute[1]); }, [](int) { gMute[1] ^= 1; }, nullptr},
    {0, "Reverb", "3", Kind::Toggle, [](menu::Value& v) { onOff(v, !gMute[2]); }, [](int) { gMute[2] ^= 1; }, nullptr},
    {1, "Key", "k", Kind::Choice, [](menu::Value& v) { text(v, kCenter[gCenter]); },
     [](int d) { gCenter = (gCenter + 3 + d) % 3; }, nullptr},
    {1, "Freeze", "Spc", Kind::Toggle, [](menu::Value& v) { onOff(v, gFrozen); }, [](int) { gFrozen ^= 1; },
     [] { return !gTest; }},
    {2, "Test mode", "t", Kind::Toggle, [](menu::Value& v) { onOff(v, gTest); }, [](int) { gTest ^= 1; }, nullptr},
    {2, "Test scene", "a-d", Kind::Choice, [](menu::Value& v) { text(v, kFx[gFx]); },
     [](int d) { gFx = (gFx + 4 + d) % 4; }, inTest},
    {2, "Sweep", "s", Kind::Toggle, [](menu::Value& v) { onOff(v, gSweep); }, [](int) { gSweep ^= 1; }, inTest},
    {2, "Instrument", "i", Kind::Choice, [](menu::Value& v) { text(v, kInst[gInst]); },
     [](int d) { gInst = (gInst + 3 + d) % 3; }, inTest},
    {2, "Slot 0", "r", Kind::Action, [](menu::Value& v) { text(v, "Release"); }, [](int) {}, inTest},
    {3, "Brightness", "- =", Kind::Slider, [](menu::Value& v) { pct(v, gBright); },
     [](int d) { gBright = clampi(gBright + 10 * d, 10, 100); }, nullptr},
    {3, "Battery", "", Kind::Info, [](menu::Value& v) { text(v, "78%"); }, nullptr, nullptr},
    {3, "Free RAM", "", Kind::Info, [](menu::Value& v) { text(v, "142 KB"); }, nullptr, nullptr},
    {3, "Build", "", Kind::Info, [](menu::Value& v) { text(v, __DATE__); }, nullptr, nullptr},
};

struct Ap {
    const char* ssid;
    uint8_t b4, b5, midi;
    ws::Instrument inst;
    int rssi;
    bool releasing;
};
const Ap kAps[ws::kMaxVoices] = {
    {"HomeNet-5G", 0x3A, 0xF1, 71, ws::Instrument::Bell, -48, false},
    {"FRITZ!Box 7590 Guest Network", 0x90, 0x0C, 74, ws::Instrument::Pluck, -61, false},
    {"", 0x11, 0x7E, 66, ws::Instrument::Pad, -67, false},
    {"CoffeeCorner", 0xB2, 0x45, 81, ws::Instrument::Bell, -72, false},
    {"eduroam", 0x6D, 0x02, 64, ws::Instrument::Pluck, -79, false},
    {"DIRECT-printer", 0xC8, 0x9A, 83, ws::Instrument::Pad, -84, true},
    {"Vodafone-A1B2", 0x55, 0xE0, 62, ws::Instrument::Bell, -88, false},
    {nullptr, 0, 0, 0, ws::Instrument::Bell, 0, false},
};

M5Canvas gScreen;
std::string gOut;
std::vector<std::string> gNames;
std::vector<std::vector<uint16_t>> gShots;
int64_t gNow = 10000000;
uint32_t gMs = 1000;

void savePng(M5Canvas& c, const std::string& path) {
    size_t len = 0;
    void* png = c.createPng(&len, 0, 0, c.width(), c.height());
    FILE* f = png ? fopen(path.c_str(), "wb") : nullptr;
    if (!f) {
        fprintf(stderr, "cannot write %s\n", path.c_str());
        exit(1);
    }
    fwrite(png, 1, len, f);
    fclose(f);
    free(png);
}

void blit(M5Canvas& dst, const std::vector<uint16_t>& px, int x0, int y0, int scale) {
    for (int y = 0; y < 135; y++)
        for (int x = 0; x < 240; x++) dst.fillRect(x0 + x * scale, y0 + y * scale, scale, scale, px[y * 240 + x]);
}

// Draws one frame of the current state and keeps it as `name`.
void shot(const char* name) {
    ui::Frame f;
    memset(&f, 0, sizeof f);
    f.nowUs = gNow;
    f.test = gTest;
    snprintf(f.center, sizeof f.center, "%s", gCenter == 0 ? "Bm" : gCenter == 1 ? "D" : "A:Bm");
    f.haveScan = true;
    f.scanAgeMs = 3200;
    f.frozen = gFrozen;
    f.seen = 23;
    f.volumePct = gVol;
    f.battery = 78;
    f.speaker = gSpk;
    f.muteMel = gMute[0];
    f.muteDrone = gMute[1];
    f.muteWet = gMute[2];
    f.selected = 1;
    for (int i = 0; i < ws::kMaxVoices; i++) {
        const Ap& a = kAps[i];
        if (!a.ssid) continue;
        ws::ApView& r = f.rows[i];
        f.present[i] = true;
        f.voiced++;
        snprintf(r.ssid, sizeof r.ssid, "%s", a.ssid);
        r.bssid[4] = a.b4;
        r.bssid[5] = a.b5;
        r.midi = a.midi;
        r.inst = a.inst;
        r.rawRssi = (int8_t)a.rssi;
        r.rssi = (float)a.rssi;
        r.x = (a.rssi + 95) / 55.0f;
        r.x = r.x < 0 ? 0 : r.x > 1 ? 1 : r.x;
        r.channel = (uint8_t)(1 + i * 5 % 13);
        r.auth = 3;
        r.releasing = a.releasing;
    }
    menu::view(f.menu);
    ui::draw(f);

    std::vector<uint16_t> px(240 * 135);
    for (int y = 0; y < 135; y++)
        for (int x = 0; x < 240; x++) px[y * 240 + x] = (uint16_t)gScreen.readPixel(x, y);
    M5Canvas big;
    big.setColorDepth(16);
    big.createSprite(720, 405);
    blit(big, px, 0, 0, 3);
    char file[64];
    snprintf(file, sizeof file, "/%02d_%s.png", (int)gShots.size() + 1, name);
    savePng(big, gOut + file);
    gNames.push_back(name);
    gShots.push_back(px);
    gNow += 100000;
    gMs += 100;
}

void press(const char* s) {
    for (; *s; s++) menu::key(*s, gMs);
}

}  // namespace

int main(int argc, char** argv) {
    gOut = argc > 1 ? argv[1] : ".";
    gScreen.setColorDepth(16);
    gScreen.createSprite(240, 135);
    ui::begin(gScreen);
    menu::begin(kPages, 4, kItems, sizeof kItems / sizeof kItems[0]);

    ui::noteOn(2, gNow);
    shot("scene");
    ui::toast("Volume", gVol = 16, gNow + 1500000);
    shot("toast_volume");
    gVol = 100;
    gSpk = true;
    ui::toast("Volume", gVol, gNow + 1500000);  // same toast, new level: partial redraw
    shot("toast_volume_max");
    gCenter = 1;
    gFrozen = gMute[1] = gMute[2] = true;
    ui::toast("Key: D major", -1, gNow + 1500000);
    shot("toast_text");
    gNow += 2000000;  // the toast expires
    shot("scene_flags");

    gFrozen = gMute[1] = gMute[2] = false;
    gSpk = false;
    gVol = 16;
    press("m");
    shot("menu_sound");
    press("//////.");
    shot("menu_choice");
    press("/..p");
    shot("menu_toggle_off");
    press("\t.");
    shot("menu_scene");
    press("\t");
    shot("menu_test_disabled");
    press("p....");
    shot("menu_test_action");
    press("\t");
    shot("menu_device");
    press(",,,,");
    shot("menu_brightness_min");
    press("`");
    shot("scene_after_menu");

    const int cols = 3, rows = ((int)gShots.size() + cols - 1) / cols, cw = 240 * 2 + 8, ch = 135 * 2 + 22;
    M5Canvas sheet;
    sheet.setColorDepth(16);
    sheet.createSprite(cols * cw + 8, rows * ch + 8);
    sheet.fillScreen(0x2104);
    sheet.setFont(&fonts::Font0);
    sheet.setTextSize(2);
    sheet.setTextColor(TFT_WHITE);
    for (size_t i = 0; i < gShots.size(); i++) {
        int x = 8 + (int)(i % cols) * cw, y = 8 + (int)(i / cols) * ch;
        sheet.drawString(gNames[i].c_str(), x, y);
        blit(sheet, gShots[i], x, y + 18, 2);
    }
    savePng(sheet, gOut + "/sheet.png");
    printf("%d screens -> %s (sheet.png = all)\n", (int)gShots.size(), gOut.c_str());
    return 0;
}
