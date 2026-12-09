// Mono DSP building blocks at 24 kHz float32 (DESIGN.md section 2). No allocation, no Arduino, no RTOS: everything here
// is plain state + per-block render calls, owned and driven by the renderer task in Audio.cpp.
#pragma once
#include <stdint.h>
#include "SceneTypes.h"

namespace synth {

constexpr int kBlock = 256;                     // samples per render block (10.67 ms at 24 kHz)
constexpr float kFs = (float)ws::kSampleRate;
constexpr float kBlockSec = kBlock / kFs;

void init();  // builds the sine table; call once before any render

// ---- presence x (0..1) -> sound, DESIGN.md "Presence -> sound" ---------------------------------------------------
float presenceGain(float x);    // peak dry gain 10^((-36+23x)/20): -36..-13 dBFS
float presenceCutoff(float x);  // one-pole low-pass cutoff 650*6^x Hz: 650..3900 Hz
float presenceSend(float x);    // post-filter reverb send g*(0.30+0.70(1-x)^2)
float midiHz(float midi);

// Interpolated 1024-entry sine; phase is a full turn per 2^32.
float sinLU(uint32_t phase);
inline uint32_t phaseInc(float hz) { return (uint32_t)(hz * (4294967296.0f / kFs)); }

// Control-rate ramp, advanced once per block. over(): reach target in a fixed time. rate(): move at a fixed speed
// (full scale 0..1 in `sec`), so a reversed fade continues from its current value.
struct Ramp {
    float cur = 0, tgt = 0, step = 0;
    void jump(float v) { cur = tgt = v; step = 0; }
    void over(float t, float sec);
    void rate(float t, float secFullScale);
    float next();  // advance one block, returns the new value
    bool moving() const { return cur != tgt; }
};

// One-pole low-pass, coefficient set at control rate.
struct OnePole {
    float z = 0, a = 1;
    void setCutoff(float hz);
    void reset() { z = 0; }
};

// One instrument instance (felt bell / soft pluck / breath pad), unit peak. Recipes: DESIGN.md section 2, with the
// "deep" voicing from its Decisions block: every instrument carries a partial one octave below its note.
struct Note {
    void start(ws::Instrument inst, float hz, float color);
    void stop() { on = false; }
    bool active() const { return on; }
    void render(float* out, int n);  // adds n samples to out; no-op once finished

   private:
    bool on = false;
    ws::Instrument inst = ws::Instrument::Bell;
    uint32_t t = 0, len = 0, fadeAt = 0;  // samples since onset, total length, start of the final 30 ms fade
    uint32_t att = 0, holdEnd = 0;        // attack length, end of pad hold
    uint32_t ph[4] = {}, inc[4] = {};     // oscillators (bell: carrier, modulator, hum; pluck: f, 2f, 3f, f/2)
    uint32_t envPh = 0, envInc = 0, relInc = 0;  // half-cosine attack/release phase (quarter turn per stage)
    float amp[4] = {}, k[4] = {};          // per-partial amplitude and per-sample decay factor
    float fmIdx = 0, fmK = 0;              // bell FM index (radians) and its decay factor
};

// Drone: an open triad over a sub-octave. Root, fifth, the third an octave up and the root an octave down, weights
// 0.42 / 0.18 / 0.10 / 0.30; +-6 % amplitude at 1/11 Hz. Minor B2 F#3 D4 over B1 <-> Major D3 A3 F#4 over D2, crossfade
// over 8 s. The output profile picks the octave: low (headphones) or one octave up for the small speaker, which
// cannot reproduce 60-185 Hz; the octaves crossfade (equal power, oscillators free-running, so no phase jump).
struct Drone {
    void setCenter(ws::Center c);
    void setHighOctave(bool high);   // crossfades over 2 s
    void setGain(float g);           // ramps over 4 s (6 s when fading to silence)
    void render(float* out, int n);  // adds the drone (with its gain) to out
    bool audible() const { return gain.cur > 0 || gain.tgt > 0; }
    float majorMix() const { return mix.cur; }  // 0 = Minor pair, 1 = Major pair
    float highMix() const { return oct.cur; }   // 0 = low octave, 1 = high octave
    // chord: 0 low Minor, 1 low Major, 2 high Minor, 3 high Major; voice: 0 root, 1 fifth, 2 third (+8va), 3 sub root
    static float pairHz(int chord, int voice);

   private:
    Ramp gain, mix, oct;
    uint32_t ph[16] = {}, inc[16] = {};  // chord p: ph[4p + voice]
    uint32_t lfoPh = 0;
    float lastW[4] = {};  // block-end pair weights (incl. gain), interpolated per sample
    bool incSet = false;
};

// Room: 2 serial allpasses (113, 173, g 0.55) -> 4-line FDN (1009/1249/1489/1801), Hadamard feedback, 2.4 kHz loop
// LPF, low-frequency RT60 6 s, output +-+- x0.25, 70 Hz high-pass on the return. Static storage ~22.8 KiB.
struct Room {
    void init();
    void process(const float* in, float* out, int n);  // out = wet return (overwritten)

   private:
    static constexpr int kAp1 = 113, kAp2 = 173, kL0 = 1009, kL1 = 1249, kL2 = 1489, kL3 = 1801;
    float ap1[kAp1], ap2[kAp2], d0[kL0], d1[kL1], d2[kL2], d3[kL3];
    float g[4] = {}, lp[4] = {};
    float aLp = 1, hpR = 0, hpX = 0, hpY = 0;
    int i1 = 0, i2 = 0, p[4] = {};
};

// Sympathetic resonance: ten two-pole resonators (unit gain at their note, ringing for kT60 seconds) on the scale's
// notes D3 E3 F#3 A3 B3 and D4 E4 F#4 A4 B4. Fed with the melody, they hold what was just played as a quiet chord of
// sines: the octave-4 fundamentals, and through the instruments' sub-octave partials the octave below every note.
// The three notes of the current tonic triad resonate at full weight, the other two at kOffChord.
struct Resonance {
    static constexpr int kN = 10;
    static constexpr float kT60 = 8.0f, kOffChord = 0.4f;
    void init();
    void process(const float* in, float* out, int n, float major);  // out = resonator sum (overwritten); major 0..1

   private:
    float a1[kN] = {}, y1[kN] = {}, y2[kN] = {};
    float a2 = 0, b0 = 0, x1 = 0, x2 = 0;
    float d[kBlock] = {};  // the block's shared input term b0 (x[n] - x[n-2])
};

// 48-sample lookahead peak limiter, -3 dBFS ceiling, immediate reduction, 180 ms recovery. Delays the signal 2 ms.
struct Limiter {
    void init();
    void process(float* buf, int n);  // in place
    float minGain = 1;                // lowest gain applied since the caller last reset it (stats)

   private:
    static constexpr int kLook = 48, kRing = 64;
    float ring[kRing] = {}, mag[kRing] = {};
    int w = 0;
    float gain = 1, rel = 0;
};

}  // namespace synth
