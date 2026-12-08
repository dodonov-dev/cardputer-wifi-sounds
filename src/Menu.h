// Settings menu in the style of a monitor's on-screen display: pages on the left, the selected page's items on the
// right. This is the model only (Arduino-free, host tests in test/host/menu_test.cpp): the app supplies the item
// table and feeds it keys, ui::draw() renders the View.
//
// Keys while open (keys:: names): up / down move through the items of all pages as one list, Tab jumps to the next
// page, left / right change the selected value, Enter toggles, cycles or runs it, Esc, Backspace or `m` close.
// Every other key is left to the caller, so the direct keys keep working while the menu is open.
#pragma once
#include <stdint.h>

namespace menu {

constexpr int kMaxRows = 7;   // items per page: what fits on the screen (no scrolling)
constexpr int kMaxPages = 4;
constexpr uint32_t kIdleCloseMs = 30000;  // closes by itself after this long without a key

enum class Kind : uint8_t {
    Slider,  // left / right change it; Value.level 0..100 is drawn as a bar next to Value.text
    Choice,  // left / right step through the options, Enter takes the next one
    Toggle,  // left = off, right = on, Enter flips; Value.level 0 / 1
    Action,  // Enter runs it
    Info,    // read-only, never selected
};

struct Value {
    char text[20];
    int level;
};

struct Item {
    uint8_t page;         // items of one page are adjacent in the table
    const char* label;
    const char* hotkey;   // the direct key for the same thing, shown next to the value ("" = none)
    Kind kind;
    void (*get)(Value& v);
    void (*act)(int dir);  // -1 / +1 = left / right, 0 = Enter. Toggles only ever get 0 (flip). Unused for Info.
    bool (*enabled)();     // nullptr = always. A disabled item is shown dimmed and skipped.
};

struct Row {
    const char* label;
    const char* hotkey;
    Kind kind;
    bool enabled;
    Value value;
};

struct View {
    bool open;
    int nPages, page;
    const char* pages[kMaxPages];
    int nRows, sel;  // rows of the current page; sel indexes rows
    Row rows[kMaxRows];
};

// The tables must outlive the menu. At least one item must be selectable at any time.
void begin(const char* const* pages, int nPages, const Item* items, int nItems);
bool isOpen();
// True if the menu used the key. Closed, it uses only `m` and Tab (both open it).
bool key(char c, uint32_t ms);
void tick(uint32_t ms);  // idle auto-close
void view(View& v);

}  // namespace menu
