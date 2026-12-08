// Keyboard input as command characters, the same ones the serial port accepts. A press is reported once; the
// navigation and level keys repeat while held.
#pragma once
#include <stdint.h>

namespace keys {

constexpr char kUp = ';', kDown = '.', kLeft = ',', kRight = '/';  // the Cardputer's arrow keys
constexpr char kEnter = 'p', kTab = '\t', kBack = '\b', kEsc = '`', kMenu = 'm';

constexpr uint32_t kRepeatDelayMs = 400, kRepeatMs = 80;

// Keys newly pressed since the last call, plus the repeat of a held key. Call every loop after M5Cardputer.update().
int read(uint32_t ms, char* out, int max);

// Replays a scripted held-key sequence through the same dispatch logic; true if only new presses and the expected
// repeats come out.
bool selfTest(char* log, int len);

}  // namespace keys
