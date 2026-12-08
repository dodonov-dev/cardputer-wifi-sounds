// Display layout (240x135, 6x8 font): a 16 px status bar, then either the scene (eight 12 px slot rows and a 23 px
// detail area, which also shows toasts) or the settings menu (pages, up to seven 14 px items, a key hint line).
// Each region keeps a cache of what it last drew and is redrawn only when that changes; values that change while a
// key repeats (bars, percentages) are drawn over themselves without clearing first, so they do not flicker.
// Everything goes through LovyanGFX, so tools/ui_preview.sh can render the same code into PNGs on a PC.
#include "Ui.h"
#include <stdio.h>
#include <string.h>

namespace ui {
namespace {

using menu::Kind;

constexpr int kW = 240, kH = 135, kStatusH = 16, kRowH = 12, kRowsY = 16, kDetailY = kRowsY + ws::kMaxVoices * kRowH;
constexpr int kBarX = 156, kBarW = 50, kGlyphX = 146, kDbmX = 210;
constexpr int64_t kPulseUs = 350000;
constexpr uint16_t kPulseBg = 0x0320;  // dark green
constexpr uint16_t kPaneBg = 0x18E5;   // menu page column
constexpr uint16_t kSelBg = 0x01EB;    // selected menu item
constexpr uint16_t kFaint = 0x4208;    // disabled items, switched-off toggles

// Menu: page column 0..kPaneW, items right of it, hint line below kHintY.
constexpr int kPaneW = 54, kPageY = kRowsY + 4, kPageH = 18;
constexpr int kItemX = kPaneW + 2, kItemY = kRowsY + 3, kItemH = 14;
constexpr int kValueX = 122, kValueR = 212, kSliderX = 126, kSliderW = 58, kHotkeyR = kW - 5;
constexpr int kHintY = 122;

struct RowCache {
    char text[28];
    char dbm[6];
    uint8_t glyph;  // 0 none, 1 bell, 2 pluck, 3 pad
    uint8_t bar;
    bool pulse, sel, dim, present;
};

struct StatusCache {
    char text[40];
    char out[4];
    uint8_t vol;
    int8_t battery;
    bool stale;
};

struct MenuCache {
    int page, sel, hintKind;
    menu::Row rows[menu::kMaxRows];
};

lgfx::LovyanGFX* gD;
RowCache gRow[ws::kMaxVoices];
StatusCache gStatus;
MenuCache gMenu;
char gDet1[48], gDet2[48];
bool gDirtyStatus = true, gDirtyScene = true;  // redraw regardless of the caches
bool gMenuShown;
int64_t gPulse[ws::kMaxVoices];

char gToastText[20];
int gToastLevel;
int64_t gToastUntil;
bool gToastShown, gToastChanged, gToastNewLayout;

const char* const kNote[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

void textRight(const char* s, int xRight, int y) { gD->drawString(s, xRight - gD->textWidth(s), y); }

// Outline with a level 0..100 inside. Paints the empty part too, so a new level needs no clearing.
void drawBar(int x, int y, int w, int h, int level, uint16_t color, uint16_t bg) {
    auto& d = *gD;
    int fw = ((w - 2) * level + 50) / 100;
    d.drawRect(x, y, w, h, TFT_DARKGREY);
    if (fw) d.fillRect(x + 1, y + 1, fw, h - 2, color);
    if (fw < w - 2) d.fillRect(x + 1 + fw, y + 1, w - 2 - fw, h - 2, bg);
}

void drawGlyph(int g, int x, int y, uint16_t c) {
    auto& d = *gD;
    switch (g) {
        case 1: d.fillCircle(x + 3, y + 5, 3, c); break;                       // bell
        case 2: d.fillTriangle(x, y + 9, x + 6, y + 9, x + 3, y + 1, c); break;  // pluck
        case 3: d.fillRoundRect(x, y + 3, 8, 5, 2, c); break;                    // pad
        default: break;
    }
}

void drawRow(int i, const RowCache& c) {
    auto& d = *gD;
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
    auto& d = *gD;
    d.fillRect(0, y, kW, h, TFT_BLACK);
    d.setTextColor(fg, TFT_BLACK);
    d.drawString(s, 4, y + (h - 8) / 2);
}

// Left: center, scan age, voiced/seen. Right: output, volume bar and percentage, battery. All fixed-width, drawn
// over the previous content.
void drawStatus(const StatusCache& c, bool full) {
    auto& d = *gD;
    if (full) {
        d.fillRect(0, 0, kW, kStatusH - 1, TFT_BLACK);
        d.drawFastHLine(0, kStatusH - 1, kW, TFT_DARKGREY);
    }
    char buf[24];
    snprintf(buf, sizeof buf, "%-20.20s", c.text);
    d.setTextColor(c.stale ? TFT_ORANGE : TFT_CYAN, TFT_BLACK);
    d.drawString(buf, 4, 4);
    snprintf(buf, sizeof buf, "%3s", c.out);
    d.setTextColor(TFT_WHITE, TFT_BLACK);
    textRight(buf, 154, 4);
    drawBar(158, 5, 30, 6, c.vol, TFT_CYAN, TFT_BLACK);
    snprintf(buf, sizeof buf, "%3d%%", c.vol);
    textRight(buf, 217, 4);
    if (c.battery < 0) return;
    int w = (8 * c.battery + 50) / 100;
    d.drawRect(223, 4, 12, 8, TFT_LIGHTGREY);
    d.fillRect(235, 6, 2, 4, TFT_LIGHTGREY);
    d.fillRect(225, 6, w, 4, c.battery > 20 ? TFT_GREEN : TFT_RED);
    d.fillRect(225 + w, 6, 8 - w, 4, TFT_BLACK);
}

void drawToast(bool full) {
    auto& d = *gD;
    int y = kDetailY + 1;
    if (full) d.fillRect(0, y, kW, kH - y, TFT_BLACK);
    if (gToastLevel < 0) {
        d.setTextSize(2);
        d.setTextColor(TFT_CYAN, TFT_BLACK);
        d.drawString(gToastText, 6, y + 3);
        d.setTextSize(1);
        return;
    }
    char pct[16];
    snprintf(pct, sizeof pct, "%3d%%", gToastLevel);
    d.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    d.drawString(gToastText, 4, y + 7);
    drawBar(48, y + 5, 134, 11, gToastLevel, TFT_CYAN, TFT_BLACK);
    d.setTextSize(2);
    d.setTextColor(TFT_WHITE, TFT_BLACK);
    textRight(pct, 236, y + 3);
    d.setTextSize(1);
}

void drawPages(const menu::View& v) {
    auto& d = *gD;
    d.fillRect(0, kRowsY, kPaneW, kHintY - kRowsY, kPaneBg);
    for (int i = 0; i < v.nPages; i++) {
        int y = kPageY + i * kPageH;
        bool cur = i == v.page;
        if (cur) {  // the current page's tab runs into the item area
            d.fillRect(0, y, kPaneW, kPageH - 2, TFT_BLACK);
            d.fillRect(0, y, 2, kPageH - 2, TFT_CYAN);
        }
        d.setTextColor(cur ? TFT_CYAN : TFT_LIGHTGREY, cur ? TFT_BLACK : kPaneBg);
        d.drawString(v.pages[i], 8, y + 4);
    }
}

// full = background, label and direct key too; otherwise only the value is redrawn.
void drawMenuRow(int i, const menu::Row& r, bool sel, bool full) {
    auto& d = *gD;
    int y = kItemY + i * kItemH, ty = y + 3, my = y + 6;  // text top, vertical middle
    uint16_t bg = sel ? kSelBg : TFT_BLACK;
    bool dim = !r.enabled;
    if (full) {
        d.fillRect(kItemX, y, kW - kItemX - 2, kItemH - 1, bg);
        d.setTextColor(dim ? kFaint : r.kind == Kind::Info ? TFT_LIGHTGREY : TFT_WHITE, bg);
        d.drawString(r.label, kItemX + 4, ty);
        d.setTextColor(dim ? kFaint : TFT_DARKGREY, bg);
        textRight(r.hotkey, kHotkeyR, ty);
    } else if (r.kind != Kind::Slider) {
        d.fillRect(kValueX, y, kValueR + 1 - kValueX, kItemH - 1, bg);
    }
    uint16_t mark = dim ? kFaint : sel ? TFT_CYAN : TFT_DARKGREY;
    d.setTextColor(dim ? kFaint : sel || r.kind == Kind::Info ? TFT_WHITE : TFT_LIGHTGREY, bg);
    switch (r.kind) {
        case Kind::Slider: {
            char buf[8];
            snprintf(buf, sizeof buf, "%4s", r.value.text);
            drawBar(kSliderX, y + 3, kSliderW, 7, r.value.level, dim ? kFaint : TFT_CYAN, bg);
            textRight(buf, kValueR, ty);
            break;
        }
        case Kind::Choice: {
            int xl = kValueR - 8 - d.textWidth(r.value.text);
            d.drawString(r.value.text, xl, ty);
            if (sel && !dim) {
                d.fillTriangle(xl - 8, my, xl - 5, my - 3, xl - 5, my + 3, mark);
                d.fillTriangle(kValueR, my, kValueR - 3, my - 3, kValueR - 3, my + 3, mark);
            }
            break;
        }
        case Kind::Toggle: {
            bool on = r.value.level != 0;
            int sx = kValueR - 20;
            d.fillRoundRect(sx, y + 2, 20, 9, 4, dim || !on ? kFaint : TFT_GREEN);
            d.fillCircle(on ? sx + 15 : sx + 4, my, 3, dim ? TFT_DARKGREY : TFT_WHITE);
            textRight(r.value.text, sx - 6, ty);
            break;
        }
        case Kind::Action:
            textRight(r.value.text, kValueR - 8, ty);
            d.fillTriangle(kValueR, my, kValueR - 4, my - 3, kValueR - 4, my + 3, mark);
            break;
        case Kind::Info: textRight(r.value.text, kValueR, ty); break;
    }
}

void drawHint(Kind kind) {
    auto& d = *gD;
    d.fillRect(0, kHintY + 1, kW, kH - kHintY - 1, TFT_BLACK);
    int x = 4;
    auto seg = [&](const char* key, const char* what) {
        d.setTextColor(TFT_CYAN, TFT_BLACK);
        d.drawString(key, x, kHintY + 4);
        x += d.textWidth(key) + 3;
        d.setTextColor(TFT_DARKGREY, TFT_BLACK);
        d.drawString(what, x, kHintY + 4);
        x += d.textWidth(what) + 7;
    };
    seg(";.", "move");
    switch (kind) {
        case Kind::Slider: seg(",/", "adjust"); break;
        case Kind::Choice: seg(",/", "change"); break;
        case Kind::Toggle: seg("OK", "on/off"); break;
        default: seg("OK", "run"); break;
    }
    seg("Tab", "page");
    seg("Esc", "exit");
}

void drawMenu(const menu::View& v) {
    auto& d = *gD;
    bool fresh = !gMenuShown;
    if (fresh) {
        d.fillRect(0, kRowsY, kW, kH - kRowsY, TFT_BLACK);
        d.drawFastHLine(0, kHintY, kW, TFT_DARKGREY);
        gMenuShown = true;
    }
    bool newPage = fresh || v.page != gMenu.page;
    if (newPage) {
        drawPages(v);
        d.fillRect(kPaneW, kRowsY, kW - kPaneW, kHintY - kRowsY, TFT_BLACK);
    }
    for (int i = 0; i < v.nRows; i++) {
        const menu::Row& r = v.rows[i];
        const menu::Row& c = gMenu.rows[i];
        bool full = newPage || (i == v.sel) != (i == gMenu.sel) || r.label != c.label || r.kind != c.kind ||
                    r.enabled != c.enabled;
        if (full || r.value.level != c.value.level || strcmp(r.value.text, c.value.text))
            drawMenuRow(i, r, i == v.sel, full);
        gMenu.rows[i] = r;
    }
    int kind = (int)v.rows[v.sel].kind;
    if (fresh || kind != gMenu.hintKind) drawHint((Kind)kind);
    gMenu.page = v.page;
    gMenu.sel = v.sel;
    gMenu.hintKind = kind;
}

void drawScene(const Frame& f) {
    auto& d = *gD;
    bool dirty = gDirtyScene;
    gDirtyScene = false;

    for (int i = 0; i < ws::kMaxVoices; i++) {
        RowCache c;
        memset(&c, 0, sizeof c);
        const ws::ApView& a = f.rows[i];
        c.present = f.present[i];
        c.sel = i == f.selected;
        c.pulse = c.present && f.nowUs >= gPulse[i] && f.nowUs < gPulse[i] + kPulseUs;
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
        if (dirty || memcmp(&c, &gRow[i], sizeof c)) {
            gRow[i] = c;
            drawRow(i, c);
        }
    }

    if (dirty) d.drawFastHLine(0, kDetailY, kW, TFT_DARKGREY);
    if (f.nowUs < gToastUntil) {  // a toast covers the detail lines
        bool full = dirty || !gToastShown || gToastNewLayout;
        if (full || gToastChanged) drawToast(full);
        gToastShown = true;
        gToastChanged = gToastNewLayout = false;
        return;
    }
    if (gToastShown) dirty = true;
    gToastShown = false;

    // detail: selected AP and the menu key, then channel/auth/RSSI and freeze/mute state
    const ws::ApView& s = f.rows[f.selected];
    char l1[48], l2[48], buf[48], flags[16];
    snprintf(flags, sizeof flags, "%s%s%s%s", f.frozen ? "FRZ " : "", f.muteMel ? "M" : "", f.muteDrone ? "D" : "",
             f.muteWet ? "W" : "");
    if (f.present[f.selected]) {
        snprintf(l1, sizeof l1, "%.31s", s.ssid[0] ? s.ssid : "<hidden>");  // 31 characters: up to the menu hint
        if (f.test) snprintf(l2, sizeof l2, "test x%.2f", s.x);
        else snprintf(l2, sizeof l2, "ch%u %s %ddBm r%.0f x%.2f", s.channel, authName(s.auth), s.rawRssi, s.rssi, s.x);
    } else {
        snprintf(l1, sizeof l1, "slot %d empty", f.selected);
        l2[0] = 0;
    }
    snprintf(buf, sizeof buf, "%-32.32s%7s", l2, flags);  // 39 chars = full width; flags are at most "FRZ MDW"
    if (dirty || strcmp(l1, gDet1)) {
        strcpy(gDet1, l1);
        drawText(kDetailY + 1, 11, gDet1, TFT_WHITE);
        d.setTextColor(TFT_CYAN, TFT_BLACK);
        d.drawString("m", 200, kDetailY + 2);
        d.setTextColor(TFT_DARKGREY, TFT_BLACK);
        d.drawString("menu", 210, kDetailY + 2);
    }
    if (dirty || strcmp(buf, gDet2)) {
        strcpy(gDet2, buf);
        drawText(kDetailY + 12, 11, gDet2, f.frozen ? TFT_ORANGE : TFT_LIGHTGREY);
    }
}

}  // namespace

const char* authName(uint8_t a) {
    static const char* const k[] = {"open", "WEP", "WPA", "WPA2", "WPA/2", "WPA2-E", "WPA3", "WPA2/3", "WAPI", "OWE",
                                    "WPA3-E", "WPA3-E", "WPA3-E", "DPP", "WPA3-E", "WPA3-E"};
    return a < sizeof k / sizeof k[0] ? k[a] : "?";
}

void noteName(char* buf, uint8_t m) { snprintf(buf, 5, "%s%d", kNote[m % 12], m / 12 - 1); }

void begin(lgfx::LovyanGFX& display) {
    gD = &display;
    auto& d = *gD;
    d.setFont(&fonts::Font0);
    d.setTextSize(1);
    d.setTextDatum(top_left);
    d.fillScreen(TFT_BLACK);
    gDirtyStatus = gDirtyScene = true;
    gMenuShown = gToastShown = false;
    gToastUntil = 0;
}

void noteOn(int slot, int64_t audibleUs) {
    if (slot >= 0 && slot < ws::kMaxVoices) gPulse[slot] = audibleUs;
}

void toast(const char* text, int level, int64_t untilUs) {
    gToastNewLayout |= level < 0 || gToastLevel < 0 || strncmp(text, gToastText, sizeof gToastText - 1) != 0;
    snprintf(gToastText, sizeof gToastText, "%s", text);
    gToastLevel = level > 100 ? 100 : level;
    gToastUntil = untilUs;
    gToastChanged = true;
}

void draw(const Frame& f) {
    auto& d = *gD;
    d.startWrite();

    StatusCache st;
    memset(&st, 0, sizeof st);
    char age[20];
    if (f.test) snprintf(age, sizeof age, "test");
    else if (!f.haveScan) snprintf(age, sizeof age, "scan --");
    else snprintf(age, sizeof age, "scan %us%s", (unsigned)(f.scanAgeMs / 1000), f.stale ? "!" : "");
    snprintf(st.text, sizeof st.text, "%-4s %-10s%d/%d", f.center, age, f.voiced, f.seen);
    snprintf(st.out, sizeof st.out, "%s", f.speaker ? "SPK" : "HP");
    st.vol = (uint8_t)(f.volumePct < 0 ? 0 : f.volumePct > 100 ? 100 : f.volumePct);
    st.battery = (int8_t)(f.battery > 100 ? 100 : f.battery < 0 ? -1 : f.battery);
    st.stale = f.stale;
    if (gDirtyStatus || memcmp(&st, &gStatus, sizeof st)) {
        gStatus = st;
        drawStatus(st, gDirtyStatus);
        gDirtyStatus = false;
    }

    if (f.menu.open) {
        drawMenu(f.menu);
        gToastUntil = 0;  // the menu shows the value itself; no stale toast when it closes
    } else {
        if (gMenuShown) {
            gMenuShown = false;
            d.fillRect(0, kRowsY, kW, kH - kRowsY, TFT_BLACK);
            gDirtyScene = true;
        }
        drawScene(f);
    }
    d.endWrite();
}

}  // namespace ui
