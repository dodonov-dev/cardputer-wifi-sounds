#include "Keys.h"
#include <M5Cardputer.h>
#include <stdio.h>
#include <string.h>

namespace keys {
namespace {

bool repeats(char c) { return strchr(";.,/[]-=", c) != nullptr; }

// The library reports a change only when the number of held keys changes, and then the whole held set: dispatch only
// keys that were not held at the previous change (holding ']' and tapping '.' must not repeat the volume step).
// The newest key repeats while it stays held, if it is a repeating one.
struct KeyTracker {
    char held[8];
    int nHeld = 0;
    char rep = 0;
    uint32_t repAt = 0;
    int poll(bool changed, const char* now, int nNow, uint32_t ms, char* out, int max) {
        if (!changed) {
            if (!rep || (int32_t)(ms - repAt) < 0 || max < 1) return 0;
            repAt = ms + kRepeatMs;
            out[0] = rep;
            return 1;
        }
        int n = 0;
        bool repHeld = false;
        for (int i = 0; i < nNow; i++) {
            bool was = false;
            for (int j = 0; j < nHeld && !was; j++) was = held[j] == now[i];
            if (!was && n < max) {
                out[n++] = now[i];
                rep = repeats(now[i]) ? now[i] : 0;
                repAt = ms + kRepeatDelayMs;
            }
            repHeld |= now[i] == rep;
        }
        if (!repHeld) rep = 0;
        nHeld = nNow < (int)sizeof held ? nNow : (int)sizeof held;
        memcpy(held, now, nHeld);
        return n;
    }
};

}  // namespace

int read(uint32_t ms, char* out, int max) {
    static KeyTracker tracker;
    auto& kb = M5Cardputer.Keyboard;
    char now[8];
    int nNow = 0;
    bool changed = kb.isChange();
    if (changed && kb.isPressed()) {
        auto ks = kb.keysState();
        if (ks.enter) now[nNow++] = kEnter;
        if (ks.tab) now[nNow++] = kTab;
        if (ks.del) now[nNow++] = kBack;  // M5Cardputer 1.1.1 reports the backspace key as `del`
        for (char c : ks.word)
            if (nNow < (int)sizeof now) now[nNow++] = c;
    }
    return tracker.poll(changed, now, nNow, ms, out, max);
}

bool selfTest(char* log, int len) {
    // Change reports: hold ']', tap '.', release '.', add Enter, add ';', release all, press ']' again. Then ']' stays
    // held and repeats after the delay; pressing 'k' (not a repeating key) ends the repeat.
    struct Step { bool changed; const char* held; uint32_t ms; const char* expect; } steps[] = {
        {true, "]", 0, "]"},       {true, "].", 100, "."},    {true, "]", 200, ""},      {true, "]p", 300, "p"},
        {true, "]p;", 400, ";"},   {true, "", 500, ""},       {true, "]", 600, "]"},     {false, "", 900, ""},
        {false, "", 1000, "]"},    {false, "", 1040, ""},     {false, "", 1080, "]"},    {true, "]k", 1100, "k"},
        {false, "", 1600, ""},
    };
    KeyTracker t;
    bool ok = true;
    int w = 0;
    for (auto& st : steps) {
        char out[8];
        int n = t.poll(st.changed, st.held, (int)strlen(st.held), st.ms, out, sizeof out - 1);
        out[n] = 0;
        bool good = strcmp(out, st.expect) == 0;
        ok &= good;
        if (w < len) w += snprintf(log + w, len - w, "%s@%u->'%s'%s ", st.changed ? st.held : "~", (unsigned)st.ms, out,
                                   good ? "" : "(BAD)");
    }
    return ok;
}

}  // namespace keys
