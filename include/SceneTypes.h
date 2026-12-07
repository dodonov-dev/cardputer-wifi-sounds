// Plain-data contract between the radio (scan results), the scene logic (lib/scene) and the audio renderer (src/Audio).
// No Arduino includes: this header is also compiled by the host tests. Formulas and ranges: DESIGN.md section 1.
#pragma once
#include <stdint.h>

namespace ws {

constexpr int kSampleRate = 24000;  // renderer clock; all sample counts below are at this rate
constexpr int kMaxVoices = 8;       // melodic slots
constexpr int kMaxAps = 64;         // AP table capacity, and the most APs one scan generation carries

// ---- radio -> scene -------------------------------------------------------------------------------------------------
struct ApObs {
    uint8_t bssid[6];  // network order
    char ssid[33];     // NUL-terminated, empty = hidden
    int8_t rssi;       // dBm
    uint8_t channel;   // primary channel, 1-13
    uint8_t auth;      // wifi_auth_mode_t value, display only
};

// One completed scan. ok = false means the scan failed: the scene holds its state and marks it stale; a failed scan
// never counts as "AP missed".
struct ScanGeneration {
    uint32_t t_ms;   // monotonic time the scan completed
    bool ok;
    uint16_t count;  // valid entries in aps[]
    ApObs aps[kMaxAps];
};

// ---- scene -> audio -------------------------------------------------------------------------------------------------
enum class Instrument : uint8_t { Bell = 0, Pluck = 1, Pad = 2 };
enum class Center : uint8_t { Minor = 0, Major = 1 };  // B minor / D major pentatonic: same five notes, different drone

// Target for one melodic slot. The renderer owns everything time-related (fades, loop deadlines, envelopes):
//   active false -> true            : fade in over 2 s, first strike after entryDelay, then every period samples
//   active true  -> false           : stop scheduling strikes, fade out over 6 s (a return to true reverses the fade)
//   generation changes while active : another AP took the slot: fade the old voice over 400 ms, then start the new one
//   generation changes while inactive, or together with active false -> true : a released slot is reused: drop the
//                                     old tail over 400 ms, then treat as a new admission (2 s fade in, entryDelay)
//   only x changes                  : ramp gain / cutoff / reverb send to the new values over 0.8 s; never restart the loop
//   inst changes, same generation   : the SSID resolved: use the new instrument from the next strike, keep the loop
struct VoiceTarget {
    bool active;
    uint16_t generation;  // bumped by the scene every time the slot is assigned to a different AP
    uint8_t bssid[6];
    uint8_t midi;         // 62..83 (D4..B5)
    Instrument inst;
    float color;          // v, 0..1: per-AP timbre variation inside the instrument family
    uint32_t period;      // loop length in samples, 120000..480000 (5-20 s)
    uint32_t entryDelay;  // samples from admission to the first strike, 9600..67200 (0.4-2.8 s)
    float x;              // presence 0..1 from smoothed RSSI
};

struct SceneTargets {
    uint32_t seq;      // bumped on every publish
    VoiceTarget voice[kMaxVoices];
    Center center;     // drone pair; the renderer crossfades over 8 s when it changes
    float droneGain;   // linear peak gain of the drone bed, 0 = silent (renderer ramps over 4 s)
};

}  // namespace ws
