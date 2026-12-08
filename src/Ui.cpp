// Display layout (240x135, 6x8 font): status 16 px, eight 12 px slot rows, 23 px detail area. Each region keeps a
// cache of what it last drew and is redrawn only when that changes.
#include "Ui.h"
#include <M5Cardputer.h>
#include <esp_timer.h>
#include <stdio.h>
#include <string.h>

namespace ui {
namespace {

constexpr int kW = 240, kStatusH = 16, kRowH = 12, kRowsY = 16, kDetailY = kRowsY + ws::kMaxVoices * kRowH;
constexpr int kBarX = 156, kBarW = 50, kGlyphX = 146, kDbmX = 210;
constexpr int64_t kPulseUs = 350000;
constexpr uint16_t kPulseBg = 0x0320;  // dark green

struct RowCache {
    char text[28];
    char dbm[6];
    uint8_t glyph;  // 0 none, 1 bell, 2 pluck, 3 pad
    uint8_t bar;
    bool pulse, sel, dim, present;
};

RowCache gRow[ws::kMaxVoices];
char gStatus[48], gDet1[48], gDet2[48];
bool gFirst = true;
int64_t gPulse[ws::kMaxVoices];

const char* const kNote[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

void drawGlyph(int g, int x, int y, uint16_t c) {
    auto& d = M5Cardputer.Display;
    switch (g) {
        case 1: d.fillCircle(x + 3, y + 5, 3, c); break;                       // bell
        case 2: d.fillTriangle(x, y + 9, x + 6, y + 9, x + 3, y + 1, c); break;  // pluck
        case 3: d.fillRoundRect(x, y + 3, 8, 5, 2, c); break;                    // pad
        default: break;
    }
}

void drawRow(int i, const RowCache& c) {
    auto& d = M5Cardputer.Display;
    int y = kRowsY + i * kRowH;
    uint16_t bg = c.pulse ? kPulseBg : TFT_BLACK;
    uint16_t fg = !c.present || c.dim ? TFT_DARKGREY : TFT_WHITE;
    d.fillRect(0, y, kW, kRowH, bg);
    if (c.sel) d.fillRect(0, y, 2, kRowH, TFT_CYAN);
    d.setTextColor(fg, bg);
    d.drawString(c.text, 4, y + 2);
    if (!c.present) return;
    drawGlyph(c.glyph, kGlyphX, y, c.dim ? TFT_DARKGREY : TFT_YELLOW);
    d.drawRect(kBarX, y + 3, kBarW + 2, 6, TFT_DARKGREY);
    if (c.bar) d.fillRect(kBarX + 1, y + 4, c.bar, 4, c.dim ? TFT_DARKGREY : TFT_GREEN);
    d.drawString(c.dbm, kDbmX, y + 2);
}

void drawText(int y, int h, const char* s, uint16_t fg) {
    auto& d = M5Cardputer.Display;
    d.fillRect(0, y, kW, h, TFT_BLACK);
    d.setTextColor(fg, TFT_BLACK);
    d.drawString(s, 4, y + (h - 8) / 2);
}

}  // namespace

const char* authName(uint8_t a) {
    static const char* const k[] = {"open", "WEP", "WPA", "WPA2", "WPA/2", "WPA2-E", "WPA3", "WPA2/3", "WAPI", "OWE",
                                    "WPA3-E", "WPA3-E", "WPA3-E", "DPP", "WPA3-E", "WPA3-E"};
    return a < sizeof k / sizeof k[0] ? k[a] : "?";
}

void noteName(char* buf, uint8_t m) { snprintf(buf, 5, "%s%d", kNote[m % 12], m / 12 - 1); }

void begin() {
    auto& d = M5Cardputer.Display;
    // Landscape, 240x135. Older M5GFX needs rotation 1 for that; 0.3.x gives the Cardputer panel a rotation offset of
    // 1, so there rotation 1 is portrait (135 px wide, everything right of x = 135 is lost) and landscape is 0.
    d.setRotation(1);
    if (d.width() < d.height()) d.setRotation(0);
    d.setFont(&fonts::Font0);
    d.setTextSize(1);
    d.setTextDatum(top_left);
    d.fillScreen(TFT_BLACK);
    gFirst = true;
}

void noteOn(int slot, int64_t audibleUs) {
    if (slot >= 0 && slot < ws::kMaxVoices) gPulse[slot] = audibleUs;
}

void draw(const Frame& f) {
    auto& d = M5Cardputer.Display;
    int64_t now = esp_timer_get_time();
    char buf[48];

    // status: center, scan age, voiced/seen, volume
    char age[12];
    if (f.test) snprintf(age, sizeof age, "test");
    else if (!f.haveScan) snprintf(age, sizeof age, "scan --");
    else snprintf(age, sizeof age, "scan %us", (unsigned)(f.scanAgeMs / 1000));
    snprintf(buf, sizeof buf, "%-5s %-9s%s %d/%d  %s %d", f.center, age, f.stale ? "!" : " ", f.voiced, f.seen,
             f.speaker ? "SPK" : "HP", f.volume);
    if (gFirst || strcmp(buf, gStatus)) {
        strcpy(gStatus, buf);
        drawText(0, kStatusH - 1, gStatus, f.stale ? TFT_ORANGE : TFT_CYAN);
        d.drawFastHLine(0, kStatusH - 1, kW, TFT_DARKGREY);
    }

    for (int i = 0; i < ws::kMaxVoices; i++) {
        RowCache c;
        memset(&c, 0, sizeof c);
        const ws::ApView& a = f.rows[i];
        c.present = f.present[i];
        c.sel = i == f.selected;
        c.pulse = c.present && now >= gPulse[i] && now < gPulse[i] + kPulseUs;
        if (c.present) {
            char nn[6], name[12];
            noteName(nn, a.midi);
            if (a.ssid[0]) snprintf(name, sizeof name, "%.10s", a.ssid);
            else snprintf(name, sizeof name, "<hidden>");
            snprintf(c.text, sizeof c.text, "%d %-10s %02X:%02X %-3s", i, name, a.bssid[4], a.bssid[5], nn);
            snprintf(c.dbm, sizeof c.dbm, "%d", (int)a.rawRssi);
            c.glyph = (uint8_t)a.inst + 1;
            c.bar = (uint8_t)(a.x * kBarW + 0.5f);
            c.dim = a.releasing;
        } else {
            snprintf(c.text, sizeof c.text, "%d -", i);
        }
        if (gFirst || memcmp(&c, &gRow[i], sizeof c)) {
            gRow[i] = c;
            drawRow(i, c);
        }
    }

    // detail: selected AP, then channel/auth/RSSI and freeze/mute state
    const ws::ApView& s = f.rows[f.selected];
    char l1[48], l2[48], flags[16];
    snprintf(flags, sizeof flags, "%s%s%s%s", f.frozen ? "FRZ " : "", f.muteMel ? "M" : "", f.muteDrone ? "D" : "",
             f.muteWet ? "W" : "");
    if (f.present[f.selected]) {
        snprintf(l1, sizeof l1, "%s", s.ssid[0] ? s.ssid : "<hidden>");
        if (f.test) snprintf(l2, sizeof l2, "test x%.2f", s.x);
        else snprintf(l2, sizeof l2, "ch%u %s %ddBm r%.0f x%.2f", s.channel, authName(s.auth), s.rawRssi, s.rssi, s.x);
    } else {
        snprintf(l1, sizeof l1, "slot %d empty", f.selected);
        l2[0] = 0;
    }
    snprintf(buf, sizeof buf, "%-32.32s%7s", l2, flags);  // 39 chars = full width; flags are at most "FRZ MDW"
    if (gFirst || strcmp(l1, gDet1)) {
        strcpy(gDet1, l1);
        if (gFirst) d.drawFastHLine(0, kDetailY, kW, TFT_DARKGREY);
        drawText(kDetailY + 1, 11, gDet1, TFT_WHITE);
    }
    if (gFirst || strcmp(buf, gDet2)) {
        strcpy(gDet2, buf);
        drawText(kDetailY + 12, 11, gDet2, f.frozen ? TFT_ORANGE : TFT_LIGHTGREY);
    }
    gFirst = false;
}

// The library reports a change only when the number of held keys changes, and then the whole held set: dispatch only
// keys that were not held at the previous change (holding ']' and tapping '.' must not repeat the volume step).
struct KeyTracker {
    char held[8];
    int nHeld = 0;
    bool enterHeld = false;
    int update(const char* now, int nNow, bool enter, char* out, int max) {
        int n = 0;
        if (enter && !enterHeld && n < max) out[n++] = 'p';
        for (int i = 0; i < nNow && n < max; i++) {
            bool was = false;
            for (int j = 0; j < nHeld && !was; j++) was = held[j] == now[i];
            if (!was) out[n++] = now[i];
        }
        nHeld = nNow < (int)sizeof held ? nNow : (int)sizeof held;
        memcpy(held, now, nHeld);
        enterHeld = enter;
        return n;
    }
};

int readKeys(char* out, int max) {
    static KeyTracker tracker;
    auto& kb = M5Cardputer.Keyboard;
    if (!kb.isChange()) return 0;
    char now[8];
    int nNow = 0;
    bool enter = false;
    if (kb.isPressed()) {
        auto ks = kb.keysState();
        enter = ks.enter;
        for (char c : ks.word)
            if (nNow < (int)sizeof now) now[nNow++] = c;
    }
    return tracker.update(now, nNow, enter, out, max);
}

bool keySelfTest(char* log, int len) {
    // Library change reports for: hold ']', tap '.', release '.', hold Enter, add ';', release all, press ']' again.
    struct Step { const char* held; bool enter; const char* expect; } steps[] = {
        {"]", false, "]"}, {"].", false, "."}, {"]", false, ""}, {"]", true, "p"}, {"];", true, ";"},
        {"", false, ""}, {"]", false, "]"},
    };
    KeyTracker t;
    bool ok = true;
    int w = 0;
    for (auto& st : steps) {
        char out[8];
        int n = t.update(st.held, (int)strlen(st.held), st.enter, out, sizeof out);
        out[n] = 0;
        bool good = strcmp(out, st.expect) == 0;
        ok &= good;
        if (w < len) w += snprintf(log + w, len - w, "[%s%s]->'%s'%s ", st.held, st.enter ? "+Ent" : "", out,
                                   good ? "" : "(BAD)");
    }
    return ok;
}

}  // namespace ui
