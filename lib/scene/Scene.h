// Scene logic: AP identity -> musical mapping, AP table, voice allocation, tonal center and drone level.
// Pure C++17, no Arduino / ESP-IDF includes: built for the ESP32-S3 (PlatformIO private lib) and by the host tests
// (tools/host_test.sh). No clocks (time comes from ScanGeneration::t_ms or an explicit now_ms), no heap, no exceptions.
// Single-threaded: one task calls every method. Spec: DESIGN.md section 1.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "SceneTypes.h"

namespace ws {

// ---- hash mapping, version 1 ----------------------------------------------------------------------------------------
namespace mapping {

constexpr uint32_t kVersion = 1;
constexpr uint32_t kFnvOffset = 2166136261u;
constexpr uint32_t kFnvPrime = 16777619u;

uint32_t fnv1a32(const void* data, size_t n, uint32_t h = kFnvOffset);
// H(tag, bytes): FNV-1a over the ASCII tag, one zero byte, then the bytes.
uint32_t H(const char* tag, const void* bytes, size_t n);

uint8_t degree(const uint8_t bssid[6]);      // 0..4
uint8_t midiNote(const uint8_t bssid[6]);    // 62..83, D major / B minor pentatonic
uint32_t period(const uint8_t bssid[6]);     // samples, 120000..480000
uint32_t entryDelay(const uint8_t bssid[6]); // samples, 9600..67200 (multiple of 24 = 1 ms)
float color(const uint8_t bssid[6]);         // v, 0..1 in steps of 0.001
// SSID family; ssid empty (or null) = hidden -> hashed over the BSSID instead.
Instrument instrument(const char* ssid, const uint8_t bssid[6]);
Center home(const uint8_t bssid[6]);         // the AP's tonal-center vote
// Presence range. x = clamp((r - kFloorDbm) / kSpanDb, 0, 1): -95 dBm (the weakest the radio reports here) is x = 0,
// -40 dBm is x = 1. The floor is also the admission threshold, so everything audible to the radio can get a voice.
constexpr float kFloorDbm = -95.0f;
constexpr float kSpanDb = 55.0f;
float presence(float r);                      // x = clamp((r - kFloorDbm) / kSpanDb, 0, 1)

}  // namespace mapping

enum class CenterMode : uint8_t { Minor = 0, Major = 1, Auto = 2 };

// Read-only row for the UI.
struct ApView {
    uint8_t bssid[6];
    char ssid[33];     // last known non-empty name, "" if never seen
    float rssi;        // smoothed r, dBm
    int8_t rawRssi;    // last observed value
    float x;           // presence 0..1
    uint8_t channel;
    uint8_t auth;
    uint8_t midi;
    Instrument inst;
    int8_t slot;       // melodic slot 0..7, -1 = none
    uint8_t missed;    // consecutive completed scans that missed it (0 = seen in the latest)
    bool releasing;    // missed >= 2: confirmed lost (stops sounding, expires 30 s later)
};

struct SceneStatus {
    uint8_t voiced;      // slots with an active voice
    uint8_t seen;        // table entries not yet confirmed lost (missed < 2)
    uint8_t tableSize;   // all table entries, including releasing ones
    bool haveScan;       // at least one completed scan
    uint32_t scanAgeMs;  // now_ms - time of the last completed scan (UINT32_MAX if none)
    bool stale;          // the most recent scan failed
    bool frozen;
    CenterMode mode;
    Center center;       // currently published center
};

class Scene {
public:
    Scene();

    // Consume one scan. Returns true if new targets were published (completed scan, not frozen).
    bool ingest(const ScanGeneration& g);

    void setCenterMode(CenterMode m);  // publishes the new center unless frozen
    CenterMode centerMode() const { return mode_; }

    // While frozen, scans keep updating the table but the published targets stay unchanged.
    // Unfreezing publishes the latest state.
    void setFrozen(bool f);
    bool frozen() const { return frozen_; }

    const SceneTargets& targets() const { return pub_; }  // last published

    // ---- UI view (live table state, also while frozen) ----
    // Row `slot` (0..7): false if no AP holds that slot. Row order is the slot index and is stable across scans.
    bool slotView(int slot, ApView& out) const;
    // The rest of the table (APs without a slot), strongest first, ties by ascending BSSID.
    // Fills up to maxRows entries starting at rank `skip`; returns the number written.
    int othersView(ApView* out, int maxRows, int skip = 0) const;
    int othersCount() const;
    SceneStatus status(uint32_t now_ms) const;

private:
    struct Ap {
        uint8_t bssid[6];
        char ssid[33];
        bool used;
        int8_t raw;
        uint8_t channel;
        uint8_t auth;
        uint8_t missed;
        uint8_t streak;  // consecutive completed scans beating the weakest incumbent by >= 5 dB
        int8_t slot;
        bool seenNow;    // scratch: observed in the scan being ingested
        uint8_t midi;
        Instrument inst;
        Center home;
        float r;
        float color;
        uint32_t period;
        uint32_t entryDelay;
        uint32_t lastObsMs;
        uint32_t lostMs;  // time of the scan that confirmed the loss (missed reached 2); release ends 6 s later
    };

    static bool stronger(const Ap& a, const Ap& b);
    static bool fresh(const Ap& a) { return a.missed < 2; }
    int find(const uint8_t bssid[6]) const;
    int insert(const ApObs& o, uint32_t now);
    void observe(Ap& a, const ApObs& o, uint32_t now);
    void setName(Ap& a, const char* ssid);
    void assign(int slot, int ap);
    void dropSlot(Ap& a);
    void allocate();
    void updateAuto(uint32_t now);
    void refreshTargets();
    Center currentCenter() const;
    void publish();
    void fillView(const Ap& a, ApView& out) const;
    int sortedOthers(uint8_t* idx) const;

    Ap ap_[kMaxAps];
    int8_t slotAp_[kMaxVoices];   // table index holding each slot, -1 = empty
    bool slotEver_[kMaxVoices];   // slot has been assigned at least once (generation is meaningful)
    SceneTargets work_;           // live targets
    SceneTargets pub_;            // last published
    uint32_t seq_;
    uint32_t lastScanMs_;
    bool haveScan_;
    bool stale_;
    bool frozen_;
    CenterMode mode_;
    // Auto center state
    bool autoInit_;
    Center autoCenter_;
    bool autoHolding_;
    bool autoGap_;         // a failed scan happened since the last completed one
    uint32_t autoLastMs_;  // time of the last completed scan seen by the vote
    uint32_t autoHeldMs_;  // challenger hold time covered by successful observations
};

}  // namespace ws
