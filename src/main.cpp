// WiFi scene sonification on the Cardputer ADV (DESIGN.md milestones 3-4). Board setup, mode switching, commands and
// serial diagnostics. The scene (lib/scene) and the UI run here in the Arduino loop task (core 1, priority 1); the radio
// worker runs on core 0, the renderer and the M5 speaker task on core 1 at priorities 6 and 7.
//
// Keys (keyboard, or the same characters over serial; Enter = p):
//   m / Tab / the G0 button open the settings menu (Menu.h; the item table is kMenu below). Direct keys, which also
//   work while the menu is open and answer with a toast on the scene screen:
//   [ ] volume -/+2 %   - = brightness   k center Minor > Major > Auto   1 2 3 mute melody / drone / wet
//   Space freeze   ; . select row   Enter/p audition the selected slot
//   o output profile Headphones <-> Speaker (own volume each, 2 s ramp, drone an octave up on the speaker)
//   w dump the scene table   l log note-ons   z reset stats   K key repeat self test
//   T / F (debug) make the next scan time out / fail its record retrieval
//   t live <-> test mode. Test mode only: a 440 Hz sine, b one voice, c eight voices, d stress, s sweep slot 0,
//   r release / return / release / reuse slot 0, i next instrument on slot 0.
// Serial: a 1 Hz heartbeat "[N s] heap ... bat ..." with audio stats, followed by a scan / scene line.
#include <M5Cardputer.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdarg.h>
#include "Audio.h"
#include "Keys.h"
#include "Menu.h"
#include "Synth.h"
#include "ScanRadio.h"
#include "Scene.h"
#include "SceneTypes.h"
#include "Ui.h"

namespace {

using ws::Instrument;
constexpr float kFs = ws::kSampleRate;
constexpr uint16_t kTestGen = 0x8000;  // test-mode generations never collide with the scene's (small) numbers
const char* const kInstName[] = {"Bell ", "Pluck", "Pad  "};
const char* const kInstLabel[] = {"Bell", "Pluck", "Pad"};
const char* const kModeName[] = {"Minor", "Major", "Auto"};
const char* const kCenterLabel[] = {"B minor", "D major"};  // indexed by ws::Center
const char* const kFxLabel[] = {"Sine 440 Hz", "One voice", "Eight voices", "Stress"};  // kFx, for the screen
constexpr int kVolStepPct = 2, kBrightStepPct = 10, kBrightMinPct = 10;
constexpr int64_t kToastUs = 1500000;

// ---- synthetic fixtures (test mode) -----------------------------------------------------------------------------------
struct FxVoice {
    uint8_t midi;
    Instrument inst;
    float color, periodSec, entrySec, x;
};
struct Fixture {
    char key;
    const char* name;
    bool tone;
    int n;
    float sumXUnvoiced;
    FxVoice v[ws::kMaxVoices];
};
const Fixture kFx[] = {
    {'a', "440 Hz sine", true, 0, 0, {}},
    {'b', "one voice + drone", false, 1, 0, {{71, Instrument::Bell, 0.4f, 6.0f, 1.0f, 0.6f}}},
    {'c', "eight voices + drone", false, 8, 14,
     {{71, Instrument::Bell, 0.30f, 7.3f, 0.6f, 0.85f},
      {74, Instrument::Pluck, 0.70f, 9.1f, 1.3f, 0.55f},
      {66, Instrument::Pad, 0.20f, 13.7f, 2.1f, 0.30f},
      {81, Instrument::Bell, 0.90f, 11.2f, 0.9f, 0.15f},
      {64, Instrument::Pluck, 0.50f, 5.6f, 1.7f, 0.70f},
      {83, Instrument::Pad, 0.60f, 17.9f, 2.6f, 0.05f},
      {62, Instrument::Bell, 0.10f, 15.3f, 0.4f, 0.40f},
      {78, Instrument::Pluck, 0.80f, 6.4f, 2.4f, 0.95f}}},
    {'d', "stress: 8 onsets", false, 8, 14,
     {{62, Instrument::Bell, 1.0f, 5.0f, 0.5f, 1.0f},
      {66, Instrument::Bell, 1.0f, 5.0f, 0.5f, 1.0f},
      {69, Instrument::Bell, 1.0f, 5.0f, 0.5f, 1.0f},
      {71, Instrument::Bell, 1.0f, 5.0f, 0.5f, 1.0f},
      {74, Instrument::Bell, 1.0f, 5.0f, 0.5f, 1.0f},
      {76, Instrument::Pluck, 1.0f, 5.0f, 0.5f, 1.0f},
      {78, Instrument::Pluck, 1.0f, 5.0f, 0.5f, 1.0f},
      {81, Instrument::Pad, 1.0f, 5.0f, 0.5f, 1.0f}}},
};

// ---- state ------------------------------------------------------------------------------------------------------------
ws::Scene gScene;
ws::ScanGeneration gGen;
bool gTest = false;
uint32_t gLastPubSeq = 0;
bool gForcePublish = false;

ws::SceneTargets gT{};  // test-mode targets
uint16_t gGen16 = 0;
int gFx = 1;
bool gSweep = false;
uint32_t gSweepStartMs = 0;

int gSel = 0;
bool gLog = false;
uint64_t gLastOnset[ws::kMaxVoices] = {};
uint32_t gMinLargest = UINT32_MAX;
uint32_t gDrawMaxUs = 0;  // longest UI frame (build + draw) in the last heartbeat second
uint32_t gVolTraceUntil = 0;  // print the applied volume every 100 ms while a profile ramp runs
int gBrightPct = 50;
int gBattery = -1;     // percent, refreshed by the heartbeat
bool gRedraw = false;  // a key was handled: draw now instead of at the next 100 ms tick

float droneFor(float sumXUnvoiced, float xMax) {
    return powf(10.0f, (-34.0f + 7.0f * fminf(1.0f, sumXUnvoiced / 12.0f)) / 20.0f) * (0.25f + 0.75f * xMax);
}

void publishTest() {
    gT.seq++;
    audio::publish(gT);
}

void loadFixture(int f) {
    gFx = f;
    const Fixture& fx = kFx[f];
    float xMax = 0;
    for (int i = 0; i < ws::kMaxVoices; i++) {
        ws::VoiceTarget& v = gT.voice[i];
        if (i < fx.n) {
            const FxVoice& s = fx.v[i];
            v.active = true;
            v.generation = kTestGen | ++gGen16;
            v.bssid[0] = 0x02;  // locally administered, fake
            v.bssid[5] = (uint8_t)(f * 16 + i);
            v.midi = s.midi;
            v.inst = s.inst;
            v.color = s.color;
            v.period = (uint32_t)(s.periodSec * kFs);
            v.entryDelay = (uint32_t)(s.entrySec * kFs);
            v.x = s.x;
            xMax = fmaxf(xMax, s.x);
        } else {
            memset(&v, 0, sizeof v);  // unused in this fixture: no row, and the renderer fades the old voice out
        }
    }
    gT.droneGain = fx.n ? droneFor(fx.sumXUnvoiced, xMax) : 0.0f;
    gSweep = false;
    audio::setTestTone(fx.tone);
    publishTest();
    audio::resetStats();
    Serial.printf("fixture %c: %s, drone %.4f\n", fx.key, fx.name, gT.droneGain);
}

void setTestMode(bool on) {
    gTest = on;
    if (on) {
        loadFixture(gFx);
    } else {
        audio::setTestTone(false);
        gForcePublish = true;  // the scene's targets replace the fixture (new generations -> 400 ms handover)
        audio::resetStats();
    }
    Serial.printf("mode %s\n", on ? "TEST (fixtures)" : "LIVE (WiFi scene)");
}

void printHelp() {
    Serial.println("keys: m/Tab menu (; . move | , / change | Enter/p ok | ` close) | o output HP<->SPK | [ ] vol | "
                   "- = brightness | k center Minor>Major>Auto | 1/2/3 mute mel/drone/wet | space freeze | ; . select | "
                   "Enter/p audition | w dump scene | l log notes | z reset stats | t live<->test | test only: a sine "
                   "b one c eight d stress s sweep r release/reuse i inst");
}

// Feedback on the screen for a direct key (the serial log gets its own line).
void toast(const char* fmt, ...) {
    char buf[20];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ui::toast(buf, -1, esp_timer_get_time() + kToastUs);
}

// Volume as the listener sees it: 0..100 %, linear in dB (2 % = 1.2 dB), 100 % = the loudest the hardware plays.
int volPct() { return audio::volume(); }

int clampInt(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// One step up or down, landing on a multiple of `step` (the profile defaults need not be one).
int stepPct(int pct, int dir, int step, int lo) {
    int p = dir > 0 ? (pct / step + 1) * step : ((pct + step - 1) / step - 1) * step;
    return clampInt(p, lo, 100);
}

void setBrightness(int pct) {
    gBrightPct = pct;
    M5Cardputer.Display.setBrightness((uint8_t)(pct * 255 / 100));
}

// Serial output never blocks the loop (setup sets a zero TX timeout, so a host that is connected but not reading
// costs dropped text, not stalled keys and scans). The table dump is longer than the TX ring, so it waits for room
// line by line while the host drains it, and gives up after 50 ms without progress.
bool serialLine(const char* fmt, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return true;
    if (n >= (int)sizeof buf) n = sizeof buf - 1;
    uint32_t t0 = millis();
    int last = -1;
    for (;;) {
        int room = Serial.availableForWrite();
        if (room >= n) break;
        if (room != last) {
            last = room;
            t0 = millis();
        } else if (millis() - t0 > 50) {
            return false;
        }
        delay(1);
    }
    Serial.write((const uint8_t*)buf, n);
    return true;
}

void dumpScene() {
    ws::SceneStatus st = gScene.status(millis());
    serialLine("scene: mode %s center %s | voiced %u seen %u table %u | scan age %ld ms%s%s | others %d\n",
                  kModeName[(int)st.mode], st.center == ws::Center::Minor ? "Bm" : "D", st.voiced, st.seen,
                  st.tableSize, st.haveScan ? (long)st.scanAgeMs : -1L, st.stale ? " STALE" : "",
                  st.frozen ? " FROZEN" : "", gScene.othersCount());
    if (!serialLine("slot bssid             ssid                              raw      r     x ch auth   note inst  "
                    "miss rel | map: note period_s entry_s inst\n"))
        return;
    auto row = [](const char* slot, const ws::ApView& a) {
        char nn[6], mn[6];
        ui::noteName(nn, a.midi);
        uint8_t mm = ws::mapping::midiNote(a.bssid);
        ui::noteName(mn, mm);
        return serialLine("%-4s %02x:%02x:%02x:%02x:%02x:%02x %-33.33s %4d %6.1f %5.2f %2u %-6s %-4s %s %4u %3d | %-4s %6.3f "
                      "%6.3f %s\n",
                      slot, a.bssid[0], a.bssid[1], a.bssid[2], a.bssid[3], a.bssid[4], a.bssid[5],
                      a.ssid[0] ? a.ssid : "<hidden>", a.rawRssi, a.rssi, a.x, a.channel, ui::authName(a.auth), nn,
                      kInstName[(int)a.inst], a.missed, a.releasing, mn, ws::mapping::period(a.bssid) / kFs,
                      ws::mapping::entryDelay(a.bssid) / kFs,
                      kInstName[(int)ws::mapping::instrument(a.ssid, a.bssid)]);
    };
    ws::ApView a;
    for (int i = 0; i < ws::kMaxVoices; i++) {
        char s[4];
        snprintf(s, sizeof s, "%d", i);
        bool ok = gScene.slotView(i, a) ? row(s, a) : serialLine("%-4s -\n", s);
        if (!ok) return;
    }
    static ws::ApView others[ws::kMaxAps];
    int n = gScene.othersView(others, ws::kMaxAps);
    for (int i = 0; i < n; i++)
        if (!row("-", others[i])) return;
}

bool testOnly(char c) {
    if (gTest) return true;
    Serial.printf("'%c' works in test mode only (t)\n", c);
    toast("Test mode only");
    return false;
}

void command(char c) {
    switch (c) {
        case 't':
            setTestMode(!gTest);
            toast(gTest ? "Test scenes" : "Live WiFi");
            break;
        case 'a': case 'b': case 'c': case 'd':
            if (!testOnly(c)) break;
            loadFixture(c - 'a');
            toast("%s", kFxLabel[gFx]);
            break;
        case 'k':
            if (gTest) {
                gT.center = gT.center == ws::Center::Minor ? ws::Center::Major : ws::Center::Minor;
                publishTest();
                Serial.printf("test center %s\n", gT.center == ws::Center::Minor ? "Minor" : "Major");
                toast("Key: %s", kCenterLabel[(int)gT.center]);
            } else {
                auto m = (ws::CenterMode)(((int)gScene.centerMode() + 1) % 3);
                gScene.setCenterMode(m);
                Serial.printf("center mode %s\n", kModeName[(int)m]);
                toast("Key: %s", m == ws::CenterMode::Auto ? "Auto" : kCenterLabel[(int)m]);
            }
            break;
        case ' ':
            if (gTest) {
                Serial.println("freeze applies to the live scene");
                toast("Freeze: live only");
            } else {
                gScene.setFrozen(!gScene.frozen());
                Serial.printf("scene %s\n", gScene.frozen() ? "frozen" : "unfrozen");
                toast(gScene.frozen() ? "Scene frozen" : "Scene unfrozen");
            }
            break;
        case 's':
            if (!testOnly(c)) break;
            gSweep = !gSweep;
            gSweepStartMs = millis();
            if (!gSweep && kFx[gFx].n) {
                gT.voice[0].x = kFx[gFx].v[0].x;
                publishTest();
            }
            Serial.printf("sweep %s\n", gSweep ? "on" : "off");
            toast("Sweep %s", gSweep ? "on" : "off");
            break;
        case 'r': {  // cycles: release -> same AP returns -> release -> a different AP reuses the slot
            if (!testOnly(c)) break;
            static int step = 0;
            ws::VoiceTarget& v = gT.voice[0];
            if (v.active) {
                v.active = false;
                Serial.println("slot 0 released (6 s fade)");
                toast("Slot 0 released");
            } else if (step++ % 2 == 0 && v.generation) {
                v.active = true;
                Serial.printf("slot 0 returns: same gen %u (fade reverses, strike after entryDelay)\n", v.generation);
                toast("Slot 0 returns");
            } else {
                static const uint8_t kNotes[] = {62, 64, 66, 69, 71, 74, 76, 78, 81, 83};
                int k = 0;
                while (k < 10 && kNotes[k] != v.midi) k++;
                v.active = true;
                v.generation = kTestGen | ++gGen16;
                v.midi = kNotes[(k + 3) % 10];
                if (v.period == 0) {  // empty slot (fixture a): give it an identity
                    v.bssid[0] = 0x02;
                    v.bssid[5] = 0xF0;
                    v.inst = Instrument::Bell;
                    v.period = (uint32_t)(6.0f * kFs);
                    v.entryDelay = (uint32_t)(0.5f * kFs);
                    v.x = 0.6f;
                    v.color = 0.5f;
                }
                Serial.printf("slot 0 reused: new gen %u midi %u (400 ms tail, then new admission)\n", v.generation,
                              v.midi);
                toast("Slot 0 reused");
            }
            publishTest();
            break;
        }
        case 'i':
            if (!testOnly(c)) break;
            gT.voice[0].inst = (Instrument)(((int)gT.voice[0].inst + 1) % 3);
            publishTest();
            Serial.printf("slot 0 instrument -> %s (from next strike)\n", kInstName[(int)gT.voice[0].inst]);
            toast("Slot 0: %s", kInstLabel[(int)gT.voice[0].inst]);
            break;
        case '1': case '2': case '3': {
            auto b = (audio::Bus)(c - '1');
            audio::setMute(b, !audio::muted(b));
            Serial.printf("mute mel %d drone %d wet %d\n", audio::muted(audio::Bus::Melody),
                          audio::muted(audio::Bus::Drone), audio::muted(audio::Bus::Wet));
            static const char* const kBus[] = {"Melody", "Drone", "Reverb"};
            toast("%s %s", kBus[c - '1'], audio::muted(b) ? "off" : "on");
            break;
        }
        case '[': case ']': {
            int pct = stepPct(volPct(), c == ']' ? 1 : -1, kVolStepPct, 0);
            audio::setVolume(pct);
            uint8_t m5;
            float drive;
            audio::volumeStages(pct, m5, drive);
            Serial.printf("volume %d%% (%+.1f dB: M5 %d, drive %+.1f dB)\n", pct,
                          20.0f * log10f(fmaxf(audio::volumeGain(pct), 1e-6f)), m5, drive);
            ui::toast("Volume", pct, esp_timer_get_time() + kToastUs);
            break;
        }
        case '-': case '=':
            setBrightness(stepPct(gBrightPct, c == '=' ? 1 : -1, kBrightStepPct, kBrightMinPct));
            Serial.printf("brightness %d%%\n", gBrightPct);
            ui::toast("Bright", gBrightPct, esp_timer_get_time() + kToastUs);
            break;
        case ';': gSel = (gSel + ws::kMaxVoices - 1) % ws::kMaxVoices; break;
        case '.': gSel = (gSel + 1) % ws::kMaxVoices; break;
        case 'p': audio::audition(gSel); Serial.printf("audition slot %d\n", gSel); break;
        case 'w': dumpScene(); break;
        case 'o': {
            bool spk = audio::outputProfile() == audio::Output::Headphones;
            audio::setOutputProfile(spk ? audio::Output::Speaker : audio::Output::Headphones);
            gVolTraceUntil = millis() + 2500;
            Serial.printf("output %s: volume %.0f%% -> %d%% over 2 s, drone %s octave\n", spk ? "SPEAKER" : "HEADPHONES",
                          audio::appliedVolume(), audio::volume(), spk ? "upper" : "lower");
            toast("Output: %s", spk ? "Speaker" : "Headphones");
            break;
        }
        case 'K': {  // debug: key-repeat self test (no hands needed)
            char log[320];
            bool ok = keys::selfTest(log, sizeof log);
            Serial.printf("key self test %s: %s\n", ok ? "PASS" : "FAIL", log);
            break;
        }
        case 'T': case 'F':  // debug: force the next scan to time out / fail record retrieval (ok = false paths)
            radio::debugInject(c);
            Serial.printf("radio: next scan will %s\n", c == 'T' ? "time out" : "fail to read its records");
            break;
        case 'l':
            gLog = !gLog;
            Serial.printf("note log %s\n", gLog ? "on" : "off");
            toast("Note log %s", gLog ? "on" : "off");
            break;
        case 'z':
            audio::resetStats();
            Serial.println("stats reset");
            toast("Stats reset");
            break;
        case '?': case 'h': printHelp(); break;
        default: break;
    }
}

// ---- settings menu -----------------------------------------------------------------------------------------------------
// Every item acts through command(), like its direct key, so both paths share behaviour and serial logging.
using menu::Kind;

void onOff(menu::Value& v, bool on) {
    v.level = on;
    snprintf(v.text, sizeof v.text, on ? "On" : "Off");
}
void percent(menu::Value& v, int pct) {
    v.level = pct;
    snprintf(v.text, sizeof v.text, "%d%%", pct);
}
void label(menu::Value& v, const char* s) { snprintf(v.text, sizeof v.text, "%s", s); }
bool inTest() { return gTest; }

const char* const kPages[] = {"Sound", "Scene", "Test", "Device"};
const menu::Item kMenu[] = {
    {0, "Volume", "[ ]", Kind::Slider, [](menu::Value& v) { percent(v, volPct()); },
     [](int d) { command(d < 0 ? '[' : ']'); }, nullptr},
    {0, "Output", "o", Kind::Choice,
     [](menu::Value& v) { label(v, audio::outputProfile() == audio::Output::Speaker ? "Speaker" : "Headphones"); },
     [](int) { command('o'); }, nullptr},
    {0, "Melody", "1", Kind::Toggle, [](menu::Value& v) { onOff(v, !audio::muted(audio::Bus::Melody)); },
     [](int) { command('1'); }, nullptr},
    {0, "Drone", "2", Kind::Toggle, [](menu::Value& v) { onOff(v, !audio::muted(audio::Bus::Drone)); },
     [](int) { command('2'); }, nullptr},
    {0, "Reverb", "3", Kind::Toggle, [](menu::Value& v) { onOff(v, !audio::muted(audio::Bus::Wet)); },
     [](int) { command('3'); }, nullptr},

    {1, "Key", "k", Kind::Choice,
     [](menu::Value& v) {
         if (gTest) return label(v, kCenterLabel[(int)gT.center]);
         ws::SceneStatus st = gScene.status(millis());
         if (st.mode != ws::CenterMode::Auto) return label(v, kCenterLabel[(int)st.mode]);
         snprintf(v.text, sizeof v.text, "Auto (%s)", st.center == ws::Center::Minor ? "Bm" : "D");
     },
     [](int d) {  // 'k' steps forward: back = forward twice through the three live modes (test has only two)
         command('k');
         if (d < 0 && !gTest) command('k');
     },
     nullptr},
    {1, "Freeze", "Spc", Kind::Toggle, [](menu::Value& v) { onOff(v, gScene.frozen()); }, [](int) { command(' '); },
     [] { return !gTest; }},

    {2, "Test mode", "t", Kind::Toggle, [](menu::Value& v) { onOff(v, gTest); }, [](int) { command('t'); }, nullptr},
    {2, "Test scene", "a-d", Kind::Choice, [](menu::Value& v) { label(v, kFxLabel[gFx]); },
     [](int d) { command((char)('a' + (gFx + (d < 0 ? 3 : 1)) % 4)); }, inTest},
    {2, "Sweep", "s", Kind::Toggle, [](menu::Value& v) { onOff(v, gSweep); }, [](int) { command('s'); }, inTest},
    {2, "Instrument", "i", Kind::Choice, [](menu::Value& v) { label(v, kInstLabel[(int)gT.voice[0].inst]); },
     [](int d) {
         command('i');
         if (d < 0) command('i');
     },
     inTest},
    {2, "Slot 0", "r", Kind::Action, [](menu::Value& v) { label(v, gT.voice[0].active ? "Release" : "Bring back"); },
     [](int) { command('r'); }, inTest},

    {3, "Brightness", "- =", Kind::Slider, [](menu::Value& v) { percent(v, gBrightPct); },
     [](int d) { command(d < 0 ? '-' : '='); }, nullptr},
    {3, "Battery", "", Kind::Info,
     [](menu::Value& v) {
         if (gBattery < 0) return label(v, "--");
         snprintf(v.text, sizeof v.text, "%d%%", gBattery);
     },
     nullptr, nullptr},
    {3, "Free RAM", "", Kind::Info,
     [](menu::Value& v) { snprintf(v.text, sizeof v.text, "%u KB", (unsigned)(ESP.getFreeHeap() / 1024)); }, nullptr,
     nullptr},
    {3, "Build", "", Kind::Info, [](menu::Value& v) { label(v, __DATE__); }, nullptr, nullptr},
};

// One key, from the keyboard, the G0 button or serial: the menu takes its own keys, the rest are direct commands.
void handleKey(char c, uint32_t ms) {
    bool wasOpen = menu::isOpen();
    bool used = menu::key(c, ms);
    if (!used) command(c);
    if (menu::isOpen() != wasOpen) {
        Serial.printf("menu %s\n", wasOpen ? "closed" : "open");
    } else if (used) {  // the selection or its value changed
        static menu::View v;
        menu::view(v);
        const menu::Row& r = v.rows[v.sel];
        Serial.printf("menu: %s > %s = %s\n", v.pages[v.page], r.label, r.value.text);
    }
    gRedraw = true;
}

void buildFrame(ui::Frame& f) {
    memset(&f, 0, sizeof f);
    f.nowUs = esp_timer_get_time();
    f.test = gTest;
    f.selected = gSel;
    f.volumePct = volPct();
    f.battery = gBattery;
    menu::view(f.menu);
    f.speaker = audio::outputProfile() == audio::Output::Speaker;
    f.muteMel = audio::muted(audio::Bus::Melody);
    f.muteDrone = audio::muted(audio::Bus::Drone);
    f.muteWet = audio::muted(audio::Bus::Wet);
    if (!gTest) {
        ws::SceneStatus st = gScene.status(millis());
        const char* c = st.center == ws::Center::Minor ? "Bm" : "D";
        snprintf(f.center, sizeof f.center, st.mode == ws::CenterMode::Auto ? "A:%s" : "%s", c);
        f.haveScan = st.haveScan;
        f.stale = st.stale;
        f.frozen = st.frozen;
        f.scanAgeMs = st.scanAgeMs;
        f.voiced = st.voiced;
        f.seen = st.seen;
        if (!st.frozen) {
            for (int i = 0; i < ws::kMaxVoices; i++) f.present[i] = gScene.slotView(i, f.rows[i]);
            return;
        }
        // Frozen: the renderer still plays the snapshot published at freeze time; show its occupants (looked up in
        // the live table for name/RSSI), not the live allocation.
        static ws::ApView all[ws::kMaxAps + ws::kMaxVoices];
        int n = 0;
        for (int i = 0; i < ws::kMaxVoices; i++)
            if (gScene.slotView(i, all[n])) n++;
        n += gScene.othersView(all + n, ws::kMaxAps);
        const ws::SceneTargets& pub = gScene.targets();
        for (int i = 0; i < ws::kMaxVoices; i++) {
            const ws::VoiceTarget& v = pub.voice[i];
            ws::ApView& r = f.rows[i];
            int k = 0;
            while (k < n && memcmp(all[k].bssid, v.bssid, 6) != 0) k++;
            if (k < n) {
                r = all[k];
            } else if (v.active) {  // gone from the table: what the renderer knows
                memset(&r, 0, sizeof r);
                memcpy(r.bssid, v.bssid, 6);
                r.midi = v.midi;
                r.inst = v.inst;
                r.x = v.x;
                r.rawRssi = -128;
            } else {
                continue;
            }
            r.releasing = !v.active;
            f.present[i] = true;
        }
        return;
    }
    snprintf(f.center, sizeof f.center, "%s", gT.center == ws::Center::Minor ? "Bm" : "D");
    for (int i = 0; i < ws::kMaxVoices; i++) {
        const ws::VoiceTarget& v = gT.voice[i];
        ws::ApView& a = f.rows[i];
        f.present[i] = v.generation != 0;
        if (!f.present[i]) continue;
        snprintf(a.ssid, sizeof a.ssid, "test %c%d", kFx[gFx].key, i);
        memcpy(a.bssid, v.bssid, 6);
        a.midi = v.midi;
        a.inst = v.inst;
        a.x = v.x;
        a.rssi = v.x * 48.0f - 88.0f;
        a.rawRssi = (int8_t)lrintf(a.rssi);
        a.releasing = !v.active;
        f.voiced += v.active;
    }
    f.seen = f.voiced;
}

}  // namespace

void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);  // true = keyboard (TCA8418 on ADV)
    Serial.setTxBufferSize(4096);  // before begin(): otherwise begin() creates a 256-byte ring
    Serial.begin(115200);
    Serial.setTxTimeoutMs(0);  // never wait for the host: a stalled reader drops text instead of stalling the loop
    auto& d = M5Cardputer.Display;
    // Landscape, 240x135. Older M5GFX needs rotation 1 for that; 0.3.x gives the Cardputer panel a rotation offset of
    // 1, so there rotation 1 is portrait (135 px wide, everything right of x = 135 is lost) and landscape is 0.
    d.setRotation(1);
    if (d.width() < d.height()) d.setRotation(0);
    // The menu's brightness steps start from the library's default, rounded to a step.
    setBrightness(clampInt((d.getBrightness() * 100 / 255 + kBrightStepPct / 2) / kBrightStepPct * kBrightStepPct,
                           kBrightMinPct, 100));
    gBattery = M5.Power.getBatteryLevel();
    ui::begin(d);
    menu::begin(kPages, sizeof kPages / sizeof kPages[0], kMenu, sizeof kMenu / sizeof kMenu[0]);
    Serial.printf("wifi-sounds, board=%d, mapping v%u\n", (int)M5.getBoard(), (unsigned)ws::mapping::kVersion);
    if (!audio::begin()) Serial.println("audio::begin FAILED");
    if (!radio::begin()) Serial.println("radio::begin FAILED");
    radio::Stats rs;
    radio::getStats(rs);
    Serial.printf("wifi country %s, channels %u-%u\n", rs.country, rs.schan, rs.schan + rs.nchan - 1);
    gT.center = ws::Center::Major;  // test scenes start in the live default
    gForcePublish = true;
    printHelp();
}

void loop() {
    M5Cardputer.update();
    uint32_t ms = millis();

    char pressed[8];
    int nk = keys::read(ms, pressed, sizeof pressed);
    for (int i = 0; i < nk; i++) {
        char c = pressed[i];  // logged to tell keyboard input apart from serial commands
        Serial.printf(c >= ' ' ? "key '%c'\n" : "key 0x%02x\n", c);
        handleKey(c, ms);
    }
    if (M5Cardputer.BtnA.wasPressed()) {  // G0: the menu button
        Serial.println("key G0");
        handleKey(keys::kMenu, ms);
    }
    while (Serial.available()) {
        char c = (char)Serial.read();
        if (c != '\n' && c != '\r') handleKey(c, ms);
    }
    bool menuWasOpen = menu::isOpen();
    menu::tick(ms);
    if (menuWasOpen && !menu::isOpen()) Serial.println("menu closed (idle)");

    // scene: ingest every completed (or failed) scan, also in test mode so the table stays current
    if (radio::poll(gGen)) {
        gScene.ingest(gGen);
        if (gLog) Serial.printf("scan %s: %u APs\n", gGen.ok ? "ok" : "FAILED", gGen.count);
    }
    if (!gTest) {
        const ws::SceneTargets& t = gScene.targets();
        if (gForcePublish || t.seq != gLastPubSeq) {
            audio::publish(t);
            gLastPubSeq = t.seq;
            gForcePublish = false;
        }
    }

    static uint32_t lastSweep = 0;
    if (gTest && gSweep && ms - lastSweep >= 100 && kFx[gFx].n) {  // triangle 0 -> 1 -> 0 over 16 s
        lastSweep = ms;
        float ph = fmodf((ms - gSweepStartMs) / 16000.0f, 1.0f);
        gT.voice[0].x = ph < 0.5f ? ph * 2 : 2 - ph * 2;
        publishTest();
    }

    audio::NoteOn e;
    while (audio::pollNoteOn(e)) {
        ui::noteOn(e.slot, e.audibleUs);
        if (gLog) {
            char nn[6];
            ui::noteName(nn, e.midi);
            uint64_t dt = gLastOnset[e.slot] && !e.audition ? e.sample - gLastOnset[e.slot] : 0;
            Serial.printf("ON s%d %-3s %s%s @%llu (%.3f s) dt %.3f s audible in %+.0f ms\n", e.slot, nn,
                          kInstName[(int)e.inst], e.audition ? " AUD" : "", e.sample, e.sample / kFs, dt / kFs,
                          (e.audibleUs - esp_timer_get_time()) / 1000.0f);
        }
        if (!e.audition) gLastOnset[e.slot] = e.sample;
    }

    static uint32_t lastTrace = 0;
    if (gVolTraceUntil && ms - lastTrace >= 100) {
        lastTrace = ms;
        Serial.printf("vol ramp: applied %.1f%% target %d%%\n", audio::appliedVolume(), audio::volume());
        if ((int32_t)(ms - gVolTraceUntil) > 0) gVolTraceUntil = 0;
    }

    static uint32_t lastDraw = 0, beat = 0;
    if (gRedraw || ms - lastDraw >= 100) {
        gRedraw = false;
        lastDraw = ms;
        static ui::Frame f;
        int64_t d0 = esp_timer_get_time();
        buildFrame(f);
        ui::draw(f);
        uint32_t dUs = (uint32_t)(esp_timer_get_time() - d0);
        if (dUs > gDrawMaxUs) gDrawMaxUs = dUs;
    }
    uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    if (largest < gMinLargest) gMinLargest = largest;
    if (ms - beat >= 1000) {  // heartbeat: proves the app runs and serial works
        beat = ms;
        gBattery = M5.Power.getBatteryLevel();
        audio::Stats st;
        audio::getStats(st);
        static uint64_t clk0 = 0;
        static int64_t us0 = 0;
        if (!us0 && st.sampleClock) {
            clk0 = st.sampleClock;
            us0 = st.snapUs;
        }
        int dPair = (st.droneHigh > 0.5f ? 2 : 0) + (st.droneMajor > 0.5f ? 1 : 0);  // dominant drone pair
        float rate = st.snapUs > us0 + 1000000 ? (st.sampleClock - clk0) * 1e6f / (st.snapUs - us0) : 0;
        Serial.printf("[%lu s] heap %u min %u big %u minbig %u bat %d%% | %s | win rt %.2f/%.2f ms gap %.1f lim %.1f "
                      "dB mix pk %.1f rms %.1f | cum n %u rt %.2f/p99 %.2f/max %.2f ms lim %.1f dB pk %.1f | late %u "
                      "under %u fail %u drop %u | tot under %u late %u max %.2f | %s vol %d%% (now %.1f%%: M5 %d drive "
                      "%+.1f dB) | drone %.1f/%.1f Hz maj %.2f hi %.2f | clk %.1f Hz\n",
                      (unsigned long)(ms / 1000), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                      (unsigned)largest, (unsigned)gMinLargest, gBattery,
                      gTest ? "test" : "live", st.winMeanMs, st.winMaxMs, st.winRelGapMaxMs, st.winLimDb, st.winPkDb,
                      st.winRmsDb, st.blocks, st.meanMs, st.p99Ms, st.maxMs, st.limDb, st.pkDb, st.late, st.underruns,
                      st.enqueueFails, st.eventsDropped, st.underrunsTotal, st.lateTotal, st.maxMsTotal,
                      audio::outputProfile() == audio::Output::Speaker ? "SPK" : "HP", volPct(), st.volumeNow,
                      st.m5Volume, st.driveDb,
                      synth::Drone::pairHz(dPair, 0), synth::Drone::pairHz(dPair, 1), st.droneMajor, st.droneHigh, rate);
        radio::Stats rs;
        radio::getStats(rs);
        ws::SceneStatus ss = gScene.status(ms);
        Serial.printf("  scan %u ok %u fail %u (to %u reset %u) last %u ms max %u ms found %u kept %u heap@done %u "
                      "minbig@done %u ch 0x%04x | scene %u/%u table %u %s %s%s%s | ui max %.1f ms\n",
                      rs.started, rs.completed, rs.failed, rs.timeouts, rs.resets, rs.lastDurationMs, rs.maxDurationMs,
                      rs.lastFound, rs.lastKept, rs.heapAtDone, rs.minLargestAtDone, rs.chanMask, ss.voiced, ss.seen,
                      ss.tableSize, kModeName[(int)ss.mode], ss.center == ws::Center::Minor ? "Bm" : "D",
                      ss.stale ? " STALE" : "", ss.frozen ? " FROZEN" : "", gDrawMaxUs / 1000.0f);
        gDrawMaxUs = 0;
        static uint32_t stk = 0;
        if (++stk % 10 == 0)
            Serial.printf("  stack free: loop %u render %u spk %u radio %u\n", uxTaskGetStackHighWaterMark(nullptr),
                          st.renderStackFree, st.spkStackFree, rs.stackFree);
    }
    delay(5);
}
