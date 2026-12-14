// Audio engine: owns the 24 kHz renderer task (core 1, priority 6), the M5 speaker stream and every time-related
// decision about the eight melodic slots, the drone and the room (fades, loop deadlines, note onsets). The scene side
// only publishes ws::SceneTargets (include/SceneTypes.h); semantics of each transition are documented there.
// All functions below are safe to call from any task except the M5 speaker task; none of them blocks on the renderer.
#pragma once
#include <stdint.h>
#include "SceneTypes.h"

namespace audio {

// Volume is one percent scale over every gain stage after the mix, linear in dB: 2 % = 1.2 dB, 100 % = the loudest
// the hardware can play. Below kUnityVolume it is the M5 speaker volume (the library's gain is ~2*(v/255)^2 * 0.98 of
// the PCM value: mono path doubles, magnification 16, so at kUnityVolume the -3 dBFS limiter ceiling lands at digital
// full scale and any higher library volume would clip inside the speaker task). Above that, the M5 volume stays at
// kUnityVolume and the rest is drive into the limiter, up to kDriveDb at 100 %. The ES8311's own DAC volume stays at
// 0 dB: it sits after the limiter, so any gain there would clip. Live mix peaks measured -19 dBFS median, -15 p90,
// -10.5 max: +12 dB puts the p90 peaks at the ceiling and limits the loudest by ~4.5 dB.
constexpr uint8_t kUnityVolume = 216;
constexpr float kDriveDb = 12.0f;     // gain into the limiter at 100 %
constexpr float kVolRangeDb = 60.0f;  // 0 % .. 100 % spans this many dB (then the bottom tapers to silence)
constexpr float kVolTaperPct = 4.0f;  // below this the amplitude falls linearly to 0 at 0 %
constexpr int kStartVolumePct = 25;         // headphones profile at boot (M5 volume 32)
constexpr int kSpeakerStartVolumePct = 65;  // speaker profile until the user changes it (M5 volume 129)

// Amplitude relative to unity (M5 volume kUnityVolume, no drive) at `pct`, and its split over the two stages.
float volumeGain(float pct);
void volumeStages(float pct, uint8_t& m5Volume, float& driveDb);

enum class Bus : uint8_t { Melody = 0, Drone = 1, Wet = 2 };

// Output voicing/level profile. The ES8311 output feeds both the speaker amp and the jack, and the jack's switch alone
// turns the amp off, so this cannot route or detect anything: it is a manual level + voicing choice. Not persisted.
enum class Output : uint8_t { Headphones = 0, Speaker = 1 };

struct NoteOn {
    uint8_t slot;       // 0..7
    bool audition;      // true = one-shot from audition(), not a loop strike
    uint8_t midi;
    ws::Instrument inst;
    uint64_t sample;    // renderer sample clock of the onset (exact)
    int64_t audibleUs;  // estimated esp_timer_get_time() at which the onset leaves the jack
};

struct Stats {
    // last ~1 s window (94 blocks), refreshed by the renderer
    float winMeanMs, winMaxMs, winLimDb;  // render time per block; deepest limiter gain reduction (<= 0 dB)
    float winRelGapMaxMs;                 // longest gap between two speaker buffer releases
    float winPkDb, winRmsDb;              // mix level going into the limiter (dBFS): peak and RMS
    // since boot or the last resetStats()
    uint32_t blocks;
    float meanMs, p99Ms, maxMs, limDb;
    float pkDb;  // highest mix peak going into the limiter (dBFS)
    uint32_t late;       // blocks whose render took longer than one block period (10.67 ms)
    uint32_t underruns;  // speaker channel ran dry (a release with nothing queued behind it), after priming
    uint32_t enqueueFails;
    uint32_t eventsDropped;
    // since boot
    uint32_t underrunsTotal, lateTotal;
    float maxMsTotal;
    uint64_t sampleClock;  // renderer clock when this snapshot was taken
    int64_t snapUs;        // esp_timer_get_time() of the snapshot: clock / time = stream rate
    float blockMs;  // deadline: one block period
    uint32_t renderStackFree;  // renderer stack high-water margin, bytes
    uint32_t spkStackFree;     // M5 speaker task (runs the release callback) stack margin, bytes
    float volumeNow;           // volume (%) applied right now, along the ramp to volume()
    uint8_t m5Volume;          // its M5 speaker volume
    float driveDb;             // and its drive into the limiter
    float droneMajor, droneHigh;  // drone crossfade positions: 0 = Minor / low octave, 1 = Major / high octave
};

bool begin();  // configures the speaker (core 1, priority 7) and starts the renderer; call once after M5.begin()

// Latest wins: overwrites a pending, not yet consumed publish. Never blocks and never waits for the renderer.
void publish(const ws::SceneTargets& t);

void setMute(Bus b, bool muted);  // ramped over 100 ms; the stream keeps running
bool muted(Bus b);
void setVolume(int pct);          // active profile's volume in %, clamped to 0..100, ramped at 0.5 % per block
int volume();                     // active profile's (target) volume in %

// Each profile keeps its own volume; a switch ramps to the other one over 2 s (never a jump) and moves the drone up an
// octave for the speaker (crossfade over 2 s).
void setOutputProfile(Output o);
Output outputProfile();
float appliedVolume();  // volume (%) applied right now (moves along the ramp)

void audition(int slot);          // play the slot's current note once at its mapped gain (ignores melody mute/fade)
bool pollNoteOn(NoteOn& e);       // single consumer; false when empty

void setTestTone(bool on, float hz = 440.0f);  // diagnostic sine at -12 dBFS in the mix (before drive), 50 ms ramps

void getStats(Stats& s);
void resetStats();  // restarts the "since reset" counters (takes effect at the next block)

}  // namespace audio
