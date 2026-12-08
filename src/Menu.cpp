#include "Menu.h"
#include <string.h>
#include "Keys.h"

namespace menu {
namespace {

const char* const* gPages;
const Item* gItems;
int gNPages, gNItems;
bool gOpen;
int gSel;  // index into gItems; kept across close / open
uint32_t gLastKeyMs;

bool enabled(const Item& it) { return !it.enabled || it.enabled(); }
bool selectable(int i) { return gItems[i].kind != Kind::Info && enabled(gItems[i]); }

// Next selectable item in direction dir. Wraps over the whole table, so leaving a page continues on its neighbour.
int step(int from, int dir) {
    for (int k = 1; k <= gNItems; k++) {
        int i = ((from + dir * k) % gNItems + gNItems) % gNItems;
        if (selectable(i)) return i;
    }
    return from;
}

// A direct key can disable the selected item (leaving test mode): move to the nearest selectable one above it on
// the same page, else to the next one anywhere.
void fixSel() {
    if (selectable(gSel)) return;
    for (int i = gSel - 1; i >= 0 && gItems[i].page == gItems[gSel].page; i--)
        if (selectable(i)) {
            gSel = i;
            return;
        }
    gSel = step(gSel, +1);
}

void nextPage() {
    int page = gItems[gSel].page;
    for (int i = step(gSel, +1); i != gSel; i = step(i, +1))
        if (gItems[i].page != page) {
            gSel = i;
            return;
        }
}

}  // namespace

void begin(const char* const* pages, int nPages, const Item* items, int nItems) {
    gPages = pages;
    gNPages = nPages < kMaxPages ? nPages : kMaxPages;
    gItems = items;
    gNItems = nItems;
    gOpen = false;
    gSel = 0;
}

bool isOpen() { return gOpen; }

bool key(char c, uint32_t ms) {
    if (!gOpen) {
        if (c != keys::kMenu && c != keys::kTab) return false;
        gOpen = true;
        gLastKeyMs = ms;
        fixSel();
        return true;
    }
    gLastKeyMs = ms;  // direct keys count as activity too
    fixSel();
    const Item& it = gItems[gSel];
    switch (c) {
        case keys::kMenu: case keys::kEsc: case keys::kBack: gOpen = false; return true;
        case keys::kUp: gSel = step(gSel, -1); return true;
        case keys::kDown: gSel = step(gSel, +1); return true;
        case keys::kTab: nextPage(); return true;
        case keys::kLeft: case keys::kRight: {
            int dir = c == keys::kRight ? 1 : -1;
            if (it.kind == Kind::Toggle) {
                Value v{};
                it.get(v);
                if ((v.level != 0) != (dir > 0)) it.act(0);
            } else if (it.kind == Kind::Slider || it.kind == Kind::Choice) {
                it.act(dir);
            }
            return true;
        }
        case keys::kEnter:
            if (it.kind == Kind::Choice) it.act(+1);
            else if (it.kind != Kind::Slider) it.act(0);
            return true;
        default: return false;
    }
}

void tick(uint32_t ms) {
    if (gOpen && ms - gLastKeyMs > kIdleCloseMs) gOpen = false;
}

void view(View& v) {
    memset(&v, 0, sizeof v);
    v.open = gOpen;
    if (!gOpen) return;
    fixSel();
    v.nPages = gNPages;
    v.page = gItems[gSel].page;
    for (int i = 0; i < gNPages; i++) v.pages[i] = gPages[i];
    for (int i = 0; i < gNItems && v.nRows < kMaxRows; i++) {
        const Item& it = gItems[i];
        if (it.page != v.page) continue;
        if (i == gSel) v.sel = v.nRows;
        Row& r = v.rows[v.nRows++];
        r.label = it.label;
        r.hotkey = it.hotkey;
        r.kind = it.kind;
        r.enabled = enabled(it);
        it.get(r.value);
    }
}

}  // namespace menu
