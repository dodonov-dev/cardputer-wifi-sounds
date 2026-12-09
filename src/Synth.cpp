// DSP for the WiFi scene renderer. Recipes and constants: DESIGN.md section 2. Everything here runs inside the
// renderer task: no allocation, no locks, no logging. Exponentials are evaluated at control rate (note start, block).
#pragma GCC optimize("O2")  // the project builds with -Os; the per-sample loops are measurably faster at O2
#include "Synth.h"
#include <math.h>
#include <string.h>

namespace synth {

namespace {
constexpr int kTab = 1024;
float sinTab[kTab + 1];
constexpr float kTwoPi = 6.28318530718f;
constexpr float kRadToPhase = 4294967296.0f / kTwoPi;
constexpr uint32_t kQuarter = 0x40000000u;  // a quarter turn: half-cosine stages run 0 -> 1 over this phase span

inline float sq(float v) { return v * v; }
}  // namespace

void init() {
    for (int i = 0; i <= kTab; i++) sinTab[i] = sinf(kTwoPi * i / kTab);
}

float sinLU(uint32_t ph) {
    uint32_t i = ph >> 22;
    float f = (float)(ph & 0x3FFFFFu) * (1.0f / 4194304.0f);
    float a = sinTab[i];
    return a + (sinTab[i + 1] - a) * f;
}

float presenceGain(float x) { return powf(10.0f, (-36.0f + 23.0f * x) / 20.0f); }
float presenceCutoff(float x) { return 650.0f * powf(6.0f, x); }
float presenceSend(float x) { return presenceGain(x) * (0.30f + 0.70f * sq(1.0f - x)); }
float midiHz(float m) { return 440.0f * powf(2.0f, (m - 69.0f) / 12.0f); }

// ---- Ramp -------------------------------------------------------------------------------------------------------------
void Ramp::over(float t, float sec) {
    tgt = t;
    float blocks = sec / kBlockSec;
    step = blocks > 1.0f ? (t - cur) / blocks : (t - cur);
}
void Ramp::rate(float t, float secFullScale) {
    tgt = t;
    float s = kBlockSec / secFullScale;
    step = t >= cur ? s : -s;
}
float Ramp::next() {
    if (cur != tgt) {
        cur += step;
        if (step >= 0 ? cur >= tgt : cur <= tgt) cur = tgt;
    }
    return cur;
}

void OnePole::setCutoff(float hz) { a = 1.0f - expf(-kTwoPi * hz / kFs); }

// ---- Note -------------------------------------------------------------------------------------------------------------
void Note::start(ws::Instrument in, float hz, float v) {
    inst = in;
    t = 0;
    envPh = 0;
    ph[0] = ph[1] = ph[2] = ph[3] = 0;
    switch (inst) {
        case ws::Instrument::Bell:  // 2-op FM, mod 2f, index 0.55+0.45v decaying tau 300 ms; 18 ms attack. Carrier 0.7,
            inc[0] = phaseInc(hz);  // tau 1.1 s, over a hum tone at f/2, 0.3, tau 1.6 s. Ends before the 5 s minimum period.
            inc[1] = phaseInc(2.0f * hz);
            inc[2] = phaseInc(0.5f * hz);
            fmIdx = 0.55f + 0.45f * v;
            fmK = expf(-1.0f / (0.300f * kFs));
            amp[0] = 0.7f;
            amp[1] = 0.3f;
            k[0] = expf(-1.0f / (1.100f * kFs));
            k[1] = expf(-1.0f / (1.600f * kFs));
            att = (uint32_t)(0.018f * kFs);
            len = (uint32_t)(4.9f * kFs);
            break;
        case ws::Instrument::Pluck: {  // f, 2f, 3f, f/2 weights 1, 0.28, 0.10+0.10v, 0.35 (normalized);
            float w3 = 0.10f + 0.10f * v, sum = 1.0f + 0.28f + w3 + 0.35f;  // taus 1000/210/110/1400 ms
            for (int i = 0; i < 3; i++) inc[i] = phaseInc(hz * (i + 1));
            inc[3] = phaseInc(0.5f * hz);
            amp[0] = 1.0f / sum;
            amp[1] = 0.28f / sum;
            amp[2] = w3 / sum;
            amp[3] = 0.35f / sum;
            k[0] = expf(-1.0f / (1.000f * kFs));
            k[1] = expf(-1.0f / (0.210f * kFs));
            k[2] = expf(-1.0f / (0.110f * kFs));
            k[3] = expf(-1.0f / (1.400f * kFs));
            att = (uint32_t)(0.012f * kFs);
            len = (uint32_t)(4.5f * kFs);
            break;
        }
        case ws::Instrument::Pad:  // f, f + (2+3v) cents and f/2, 0.52/0.20/0.28; attack 800 ms, hold 1.2 s, release 2 s
            inc[0] = phaseInc(hz);
            inc[1] = phaseInc(hz * powf(2.0f, (2.0f + 3.0f * v) / 1200.0f));
            inc[2] = phaseInc(0.5f * hz);
            amp[0] = 0.52f;
            amp[1] = 0.20f;
            amp[2] = 0.28f;
            att = (uint32_t)(0.8f * kFs);
            holdEnd = att + (uint32_t)(1.2f * kFs);
            len = holdEnd + (uint32_t)(2.0f * kFs);
            relInc = kQuarter / (len - holdEnd);
            break;
    }
    envInc = kQuarter / att;
    fadeAt = len - (uint32_t)(0.030f * kFs);  // bell and pluck: final 30 ms linear fade to zero
    on = true;
}

void Note::render(float* out, int n) {
    if (!on || n <= 0) return;
    constexpr float kFadeNorm = 1.0f / (0.030f * kFs);
    int i = 0;
    switch (inst) {
        case ws::Instrument::Bell:
            for (; i < n && t < len; i++, t++) {
                float m = sinLU(ph[1]) * fmIdx;
                float s = amp[0] * sinLU(ph[0] + (uint32_t)(int32_t)(m * kRadToPhase)) + amp[1] * sinLU(ph[2]);
                if (t < att) {
                    s *= sq(sinLU(envPh));
                    envPh += envInc;
                } else if (t >= fadeAt) {
                    s *= (float)(len - t) * kFadeNorm;
                }
                out[i] += s;
                amp[0] *= k[0];
                amp[1] *= k[1];
                fmIdx *= fmK;
                ph[0] += inc[0];
                ph[1] += inc[1];
                ph[2] += inc[2];
            }
            break;
        case ws::Instrument::Pluck:
            for (; i < n && t < len; i++, t++) {
                float s = amp[0] * sinLU(ph[0]) + amp[1] * sinLU(ph[1]) + amp[2] * sinLU(ph[2]) +
                          amp[3] * sinLU(ph[3]);
                if (t < att) {
                    s *= sq(sinLU(envPh));
                    envPh += envInc;
                } else if (t >= fadeAt) {
                    s *= (float)(len - t) * kFadeNorm;
                }
                out[i] += s;
                for (int j = 0; j < 4; j++) {
                    amp[j] *= k[j];
                    ph[j] += inc[j];
                }
            }
            break;
        case ws::Instrument::Pad:
            for (; i < n && t < len; i++, t++) {
                float s = amp[0] * sinLU(ph[0]) + amp[1] * sinLU(ph[1]) + amp[2] * sinLU(ph[2]);
                if (t < att) {
                    s *= sq(sinLU(envPh));
                    envPh += envInc;
                } else if (t >= holdEnd) {  // envPh continues from a quarter turn to a half turn: cos^2 release
                    s *= sq(sinLU(envPh));
                    envPh += relInc;
                }
                out[i] += s;
                ph[0] += inc[0];
                ph[1] += inc[1];
                ph[2] += inc[2];
            }
            break;
    }
    if (t >= len) on = false;
}

// ---- Drone ------------------------------------------------------------------------------------------------------------
void Drone::setCenter(ws::Center c) { mix.rate(c == ws::Center::Major ? 1.0f : 0.0f, 8.0f); }
void Drone::setHighOctave(bool high) { oct.rate(high ? 1.0f : 0.0f, 2.0f); }
void Drone::setGain(float g) {
    if (g != gain.tgt) gain.over(g, g <= 0.0f ? 6.0f : 4.0f);
}

float Drone::pairHz(int chord, int voice) {
    // root, fifth, third an octave up, root an octave down: B2 F#3 D4 B1 | D3 A3 F#4 D2 | the same an octave higher
    static const uint8_t kMidi[4][4] = {{47, 54, 62, 35}, {50, 57, 66, 38}, {59, 66, 74, 47}, {62, 69, 78, 50}};
    return midiHz(kMidi[chord & 3][voice & 3]);
}

void Drone::render(float* out, int n) {
    if (!incSet) {
        for (int j = 0; j < 16; j++) inc[j] = phaseInc(pairHz(j >> 2, j & 3));
        incSet = true;
    }
    float g = gain.next(), m = mix.next(), o = oct.next();
    lfoPh += phaseInc(1.0f / 11.0f) * (uint32_t)n;
    float amp = g * (1.0f + 0.06f * sinLU(lfoPh));
    // Equal-power weights: cos/sin of (mix * pi/2) for the centre, the same for the octave.
    float cMin = sinLU(kQuarter + (uint32_t)(m * (float)kQuarter)), cMaj = sinLU((uint32_t)(m * (float)kQuarter));
    float oLow = sinLU(kQuarter + (uint32_t)(o * (float)kQuarter)), oHigh = sinLU((uint32_t)(o * (float)kQuarter));
    const float w[4] = {amp * cMin * oLow, amp * cMaj * oLow, amp * cMin * oHigh, amp * cMaj * oHigh};
    bool any = false;
    float a[4], da[4];
    bool on[4];
    for (int p = 0; p < 4; p++) {
        on[p] = lastW[p] != 0 || w[p] != 0;
        any |= on[p];
        a[p] = lastW[p];
        da[p] = (w[p] - a[p]) / n;
        lastW[p] = w[p];
    }
    if (!any) {
        for (int j = 0; j < 16; j++) ph[j] += inc[j] * (uint32_t)n;
        return;
    }
    for (int p = 0; p < 4; p++) {
        uint32_t* r = &ph[4 * p];
        const uint32_t* ir = &inc[4 * p];
        if (!on[p]) {  // silent chord: keep its oscillators running so a later fade-in starts mid-cycle, not at a jump
            for (int j = 0; j < 4; j++) r[j] += ir[j] * (uint32_t)n;
            continue;
        }
        float wp = a[p], dw = da[p];
        for (int i = 0; i < n; i++) {
            out[i] += wp * (0.42f * sinLU(r[0]) + 0.18f * sinLU(r[1]) + 0.10f * sinLU(r[2]) + 0.30f * sinLU(r[3]));
            wp += dw;
            for (int j = 0; j < 4; j++) r[j] += ir[j];
        }
    }
}

// ---- Room -------------------------------------------------------------------------------------------------------------
void Room::init() {
    memset(ap1, 0, sizeof ap1);
    memset(ap2, 0, sizeof ap2);
    memset(d0, 0, sizeof d0);
    memset(d1, 0, sizeof d1);
    memset(d2, 0, sizeof d2);
    memset(d3, 0, sizeof d3);
    const int len[4] = {kL0, kL1, kL2, kL3};
    for (int j = 0; j < 4; j++) {
        g[j] = powf(10.0f, -3.0f * len[j] / (kFs * 6.0f));
        lp[j] = 0;
        p[j] = 0;
    }
    aLp = 1.0f - expf(-kTwoPi * 2400.0f / kFs);
    hpR = expf(-kTwoPi * 70.0f / kFs);
    hpX = hpY = 0;
    i1 = i2 = 0;
}

void Room::process(const float* in, float* out, int n) {
    constexpr float c = 0.55f;
    // A constant far below audibility keeps the decaying loop out of denormal range; the return high-pass removes it.
    constexpr float kAntiDenormal = 1e-15f;
    for (int i = 0; i < n; i++) {
        float x = in[i] + kAntiDenormal;
        float dd = ap1[i1], w = x + c * dd;
        x = dd - c * w;
        ap1[i1] = w;
        if (++i1 == kAp1) i1 = 0;
        dd = ap2[i2];
        w = x + c * dd;
        x = dd - c * w;
        ap2[i2] = w;
        if (++i2 == kAp2) i2 = 0;

        float y0 = d0[p[0]], y1 = d1[p[1]], y2 = d2[p[2]], y3 = d3[p[3]];
        lp[0] += aLp * (y0 - lp[0]);
        lp[1] += aLp * (y1 - lp[1]);
        lp[2] += aLp * (y2 - lp[2]);
        lp[3] += aLp * (y3 - lp[3]);
        float z0 = g[0] * lp[0], z1 = g[1] * lp[1], z2 = g[2] * lp[2], z3 = g[3] * lp[3];
        float s01 = z0 + z1, d01 = z0 - z1, s23 = z2 + z3, d23 = z2 - z3;  // Hadamard 4x4 scaled by 0.5
        float inj = 0.5f * x;
        d0[p[0]] = 0.5f * (s01 + s23) + inj;
        d1[p[1]] = 0.5f * (d01 + d23) + inj;
        d2[p[2]] = 0.5f * (s01 - s23) + inj;
        d3[p[3]] = 0.5f * (d01 - d23) + inj;
        if (++p[0] == kL0) p[0] = 0;
        if (++p[1] == kL1) p[1] = 0;
        if (++p[2] == kL2) p[2] = 0;
        if (++p[3] == kL3) p[3] = 0;

        float r = 0.25f * (y0 - y1 + y2 - y3);
        hpY = hpR * (hpY + r - hpX);
        hpX = r;
        out[i] = hpY;
    }
}

// ---- Resonance --------------------------------------------------------------------------------------------------------
namespace {
const uint8_t kResMidi[5] = {50, 52, 54, 57, 59};            // D3 E3 F#3 A3 B3; the upper five are an octave above
const bool kResInMajor[5] = {true, false, true, true, false};  // D F# A
const bool kResInMinor[5] = {true, false, true, false, true};  // B D F#
}  // namespace

void Resonance::init() {
    // y[n] = b0 (x[n] - x[n-2]) + 2r cos(w) y[n-1] - r^2 y[n-2]: unit gain at w, amplitude decay r per sample.
    float r = expf(-6.9078f / (kT60 * kFs));
    a2 = r * r;
    b0 = 0.5f * (1.0f - a2);
    for (int j = 0; j < kN; j++) {
        a1[j] = 2.0f * r * cosf(kTwoPi * midiHz(kResMidi[j % 5] + 12 * (j / 5)) / kFs);
        y1[j] = y2[j] = 0;
    }
    x1 = x2 = 0;
}

void Resonance::process(const float* in, float* out, int n, float major) {
    constexpr float kAntiDenormal = 1e-20f;  // keeps a ringing-out resonator out of denormal range, far below audibility
    if (n > kBlock) n = kBlock;
    for (int i = 0; i < n; i++) {
        d[i] = b0 * (in[i] - x2);
        x2 = x1;
        x1 = in[i];
        out[i] = 0;
    }
    for (int j = 0; j < kN; j++) {
        float wMaj = kResInMajor[j % 5] ? 1.0f : kOffChord, wMin = kResInMinor[j % 5] ? 1.0f : kOffChord;
        float w = wMin + (wMaj - wMin) * major;
        float c = a1[j], p1 = y1[j], p2 = y2[j];
        for (int i = 0; i < n; i++) {
            float y = w * d[i] + c * p1 - a2 * p2 + kAntiDenormal;
            p2 = p1;
            p1 = y;
            out[i] += y;
        }
        y1[j] = p1;
        y2[j] = p2;
    }
}

// ---- Limiter ----------------------------------------------------------------------------------------------------------
void Limiter::init() {
    memset(ring, 0, sizeof ring);
    memset(mag, 0, sizeof mag);
    w = 0;
    gain = 1;
    minGain = 1;
    rel = 1.0f - expf(-1.0f / (0.180f * kFs));
}

void Limiter::process(float* buf, int n) {
    constexpr float kCeil = 0.70794578f;  // -3 dBFS
    for (int i = 0; i < n; i++) {
        ring[w] = buf[i];
        mag[w] = fabsf(buf[i]);
        float pk = 0;
        for (int j = 0; j <= kLook; j++) {
            float m = mag[(w - j) & (kRing - 1)];
            pk = m > pk ? m : pk;
        }
        float tg = pk > kCeil ? kCeil / pk : 1.0f;
        if (tg < gain) gain = tg;  // immediate: the peak is still kLook samples away from the output
        else gain += (tg - gain) * rel;
        if (gain < minGain) minGain = gain;
        buf[i] = ring[(w - kLook) & (kRing - 1)] * gain;
        w = (w + 1) & (kRing - 1);
    }
}

}  // namespace synth
