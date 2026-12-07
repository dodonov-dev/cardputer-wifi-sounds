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
float presenceSend(float x) { return presenceGain(x) * (0.15f + 0.75f * sq(1.0f - x)); }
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
    ph[0] = ph[1] = ph[2] = 0;
    switch (inst) {
        case ws::Instrument::Bell:  // 2-op FM, mod 2f, index 0.55+0.45v decaying tau 300 ms; amp tau 850 ms; 18 ms attack
            inc[0] = phaseInc(hz);
            inc[1] = phaseInc(2.0f * hz);
            fmIdx = 0.55f + 0.45f * v;
            fmK = expf(-1.0f / (0.300f * kFs));
            amp[0] = 1.0f;
            k[0] = expf(-1.0f / (0.850f * kFs));
            att = (uint32_t)(0.018f * kFs);
            len = (uint32_t)(4.5f * kFs);
            break;
        case ws::Instrument::Pluck: {  // f, 2f, 3f weights 1, 0.28, 0.10+0.10v (normalized); taus 720/210/110 ms
            float w3 = 0.10f + 0.10f * v, sum = 1.0f + 0.28f + w3;
            for (int i = 0; i < 3; i++) inc[i] = phaseInc(hz * (i + 1));
            amp[0] = 1.0f / sum;
            amp[1] = 0.28f / sum;
            amp[2] = w3 / sum;
            k[0] = expf(-1.0f / (0.720f * kFs));
            k[1] = expf(-1.0f / (0.210f * kFs));
            k[2] = expf(-1.0f / (0.110f * kFs));
            att = (uint32_t)(0.012f * kFs);
            len = (uint32_t)(3.5f * kFs);
            break;
        }
        case ws::Instrument::Pad:  // f and f + (2+3v) cents, 0.72/0.28; attack 800 ms, hold 1.2 s, release 2 s
            inc[0] = phaseInc(hz);
            inc[1] = phaseInc(hz * powf(2.0f, (2.0f + 3.0f * v) / 1200.0f));
            amp[0] = 0.72f;
            amp[1] = 0.28f;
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
                float s = sinLU(ph[0] + (uint32_t)(int32_t)(m * kRadToPhase));
                float e = amp[0];
                if (t < att) {
                    e *= sq(sinLU(envPh));
                    envPh += envInc;
                } else if (t >= fadeAt) {
                    e *= (float)(len - t) * kFadeNorm;
                }
                out[i] += s * e;
                amp[0] *= k[0];
                fmIdx *= fmK;
                ph[0] += inc[0];
                ph[1] += inc[1];
            }
            break;
        case ws::Instrument::Pluck:
            for (; i < n && t < len; i++, t++) {
                float s = amp[0] * sinLU(ph[0]) + amp[1] * sinLU(ph[1]) + amp[2] * sinLU(ph[2]);
                if (t < att) {
                    s *= sq(sinLU(envPh));
                    envPh += envInc;
                } else if (t >= fadeAt) {
                    s *= (float)(len - t) * kFadeNorm;
                }
                out[i] += s;
                amp[0] *= k[0];
                amp[1] *= k[1];
                amp[2] *= k[2];
                ph[0] += inc[0];
                ph[1] += inc[1];
                ph[2] += inc[2];
            }
            break;
        case ws::Instrument::Pad:
            for (; i < n && t < len; i++, t++) {
                float s = amp[0] * sinLU(ph[0]) + amp[1] * sinLU(ph[1]);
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

float Drone::pairHz(int pair, int voice) {
    static const uint8_t kMidi[4][2] = {{47, 54}, {50, 57}, {59, 66}, {62, 69}};  // B2/F#3 D3/A3 B3/F#4 D4/A4
    return midiHz(kMidi[pair & 3][voice & 1]);
}

void Drone::render(float* out, int n) {
    if (!incSet) {
        for (int j = 0; j < 8; j++) inc[j] = phaseInc(pairHz(j >> 1, j & 1));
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
        for (int j = 0; j < 8; j++) ph[j] += inc[j] * (uint32_t)n;
        return;
    }
    for (int p = 0; p < 4; p++) {
        uint32_t* r = &ph[2 * p];
        const uint32_t ir = inc[2 * p], i5 = inc[2 * p + 1];
        if (!on[p]) {  // silent pair: keep its oscillators running so a later fade-in starts mid-cycle, not at a jump
            r[0] += ir * (uint32_t)n;
            r[1] += i5 * (uint32_t)n;
            continue;
        }
        float wp = a[p], dw = da[p];
        for (int i = 0; i < n; i++) {
            out[i] += wp * (0.7f * sinLU(r[0]) + 0.3f * sinLU(r[1]));
            wp += dw;
            r[0] += ir;
            r[1] += i5;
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
        g[j] = powf(10.0f, -3.0f * len[j] / (kFs * 3.2f));
        lp[j] = 0;
        p[j] = 0;
    }
    aLp = 1.0f - expf(-kTwoPi * 2800.0f / kFs);
    hpR = expf(-kTwoPi * 120.0f / kFs);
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
