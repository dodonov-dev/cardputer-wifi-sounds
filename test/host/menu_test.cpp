// Host tests for the settings menu model (src/Menu.cpp). Build and run: tools/host_test.sh
#include <stdio.h>
#include <string.h>

#include "Keys.h"
#include "Menu.h"

static int g_pass = 0, g_fail = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (c) {                                                       \
            ++g_pass;                                                  \
        } else {                                                       \
            ++g_fail;                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
        }                                                              \
    } while (0)

using menu::Kind;

// Two pages. Page 0: slider, toggle, info. Page 1: choice, an action that only works while the toggle is on.
static int gLevel = 50, gChoice = 0, gRuns = 0, gFlips = 0;
static bool gOn = false;

static const char* const kPages[] = {"One", "Two"};
static const menu::Item kItems[] = {
    {0, "Level", "[ ]", Kind::Slider, [](menu::Value& v) { v.level = gLevel; }, [](int d) { gLevel += 10 * d; }, nullptr},
    {0, "Switch", "s", Kind::Toggle, [](menu::Value& v) { v.level = gOn; },
     [](int) {
         gOn = !gOn;
         gFlips++;
     },
     nullptr},
    {0, "Info", "", Kind::Info, [](menu::Value& v) { snprintf(v.text, sizeof v.text, "x"); }, nullptr, nullptr},
    {1, "Choice", "c", Kind::Choice, [](menu::Value& v) { v.level = gChoice; },
     [](int d) { gChoice = (gChoice + 3 + d) % 3; }, nullptr},
    {1, "Run", "r", Kind::Action, [](menu::Value&) {}, [](int) { gRuns++; }, [] { return gOn; }},
};

static uint32_t gMs = 0;
static bool key(char c) { return menu::key(c, gMs += 10); }
static const char* selected() {
    static menu::View v;
    menu::view(v);
    return v.open ? v.rows[v.sel].label : "";
}
static bool on(const char* label) { return strcmp(selected(), label) == 0; }

int main() {
    menu::begin(kPages, 2, kItems, sizeof kItems / sizeof kItems[0]);

    // closed: only the menu keys are taken
    CHECK(!menu::isOpen());
    CHECK(!key(keys::kDown) && !key(keys::kEnter) && !key('x'));
    CHECK(key(keys::kMenu) && menu::isOpen() && on("Level"));

    // slider: left / right step it, Enter does nothing; other keys are left to the caller
    CHECK(key(keys::kRight) && gLevel == 60);
    CHECK(key(keys::kLeft) && key(keys::kLeft) && gLevel == 40);
    CHECK(key(keys::kEnter) && gLevel == 40);
    CHECK(!key('x') && menu::isOpen());

    // toggle: left = off and right = on (no flip when already there), Enter flips
    CHECK(key(keys::kDown) && on("Switch"));
    CHECK(key(keys::kLeft) && !gOn && gFlips == 0);
    CHECK(key(keys::kRight) && gOn && gFlips == 1);
    CHECK(key(keys::kRight) && gOn && gFlips == 1);
    CHECK(key(keys::kEnter) && !gOn && gFlips == 2);

    // down skips the info row and the disabled action: on to the next page, then around to the first item
    CHECK(key(keys::kDown) && on("Choice"));
    {
        menu::View v;
        menu::view(v);
        CHECK(v.page == 1 && v.nRows == 2 && v.sel == 0 && v.nPages == 2);
        CHECK(!v.rows[1].enabled && v.rows[1].kind == Kind::Action);
    }
    CHECK(key(keys::kDown) && on("Level"));
    CHECK(key(keys::kUp) && on("Choice"));

    // choice: left / right step, Enter takes the next option
    CHECK(key(keys::kLeft) && gChoice == 2);
    CHECK(key(keys::kRight) && key(keys::kRight) && gChoice == 1);
    CHECK(key(keys::kEnter) && gChoice == 2);

    // Tab goes to the first selectable item of the next page
    CHECK(key(keys::kTab) && on("Level"));
    CHECK(key(keys::kDown) && key(keys::kTab) && on("Choice"));

    // an enabled action is reachable and runs on Enter only
    gOn = true;
    CHECK(key(keys::kDown) && on("Run"));
    CHECK(key(keys::kRight) && gRuns == 0);
    CHECK(key(keys::kEnter) && gRuns == 1);

    // the selected item gets disabled (by a direct key): the selection moves to the item above it
    gOn = false;
    CHECK(on("Choice"));
    CHECK(key(keys::kEnter) && gRuns == 1 && gChoice == 0);

    // closing keeps the position; Tab opens too
    CHECK(key(keys::kEsc) && !menu::isOpen());
    CHECK(key(keys::kTab) && menu::isOpen() && on("Choice"));
    CHECK(key(keys::kBack) && !menu::isOpen());
    CHECK(key(keys::kMenu) && key(keys::kMenu) && !menu::isOpen());

    // idle auto-close: counted from the last key, including keys the menu does not use
    key(keys::kMenu);
    menu::tick(gMs + menu::kIdleCloseMs);
    CHECK(menu::isOpen());
    gMs += menu::kIdleCloseMs - 100;
    CHECK(!key('x'));
    menu::tick(gMs + 200);
    CHECK(menu::isOpen());
    menu::tick(gMs + menu::kIdleCloseMs + 1);
    CHECK(!menu::isOpen());

    printf("menu: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
