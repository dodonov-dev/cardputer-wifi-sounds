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
float presenceSend(float x);    // post-filter reverb send g*(0.15+0.75(1-x)^2)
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

// One instrument instance (felt bell / soft pluck / breath pad), unit peak. Recipes: DESIGN.md section 2.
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
    uint32_t ph[3] = {}, inc[3] = {};     // oscillators (bell: carrier, modulator)
    uint32_t envPh = 0, envInc = 0, relInc = 0;  // half-cosine attack/release phase (quarter turn per stage)
    float amp[3] = {}, k[3] = {};          // per-partial amplitude and per-sample decay factor
    float fmIdx = 0, fmK = 0;              // bell FM index (radians) and its decay factor
};

// Drone: root + fifth (0.7/0.3), +-6 % amplitude at 1/11 Hz, B2/F#3 (Minor) <-> D3/A3 (Major) crossfade over 8 s.
// The output profile picks the octave: low (headphones) or one octave up (B3/F#4, D4/A4) for the small speaker, which
// cannot reproduce 123-185 Hz; the octaves crossfade (equal power, oscillators free-running, so no phase jump).
struct Drone {
    void setCenter(ws::Center c);
    void setHighOctave(bool high);   // crossfades over 2 s
    void setGain(float g);           // ramps over 4 s (6 s when fading to silence)
    void render(float* out, int n);  // adds the drone (with its gain) to out
    bool audible() const { return gain.cur > 0 || gain.tgt > 0; }
    float majorMix() const { return mix.cur; }  // 0 = Minor pair, 1 = Major pair
    float highMix() const { return oct.cur; }   // 0 = low octave, 1 = high octave
    static float pairHz(int pair, int voice);   // pair: 0 low Minor, 1 low Major, 2 high Minor, 3 high Major; voice 0 root

   private:
    Ramp gain, mix, oct;
    uint32_t ph[8] = {}, inc[8] = {};  // pair p: root ph[2p], fifth ph[2p+1]
    uint32_t lfoPh = 0;
    float lastW[4] = {};  // block-end pair weights (incl. gain), interpolated per sample
    bool incSet = false;
};

// Room: 2 serial allpasses (113, 173, g 0.55) -> 4-line FDN (719/887/1061/1279), Hadamard feedback, 2.8 kHz loop LPF,
// RT60 3.2 s, output +-+- x0.25, 120 Hz high-pass on the return. Static storage ~16.6 KiB.
struct Room {
    void init();
    void process(const float* in, float* out, int n);  // out = wet return (overwritten)

   private:
    static constexpr int kAp1 = 113, kAp2 = 173, kL0 = 719, kL1 = 887, kL2 = 1061, kL3 = 1279;
    float ap1[kAp1], ap2[kAp2], d0[kL0], d1[kL1], d2[kL2], d3[kL3];
    float g[4] = {}, lp[4] = {};
    float aLp = 1, hpR = 0, hpX = 0, hpY = 0;
    int i1 = 0, i2 = 0, p[4] = {};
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
