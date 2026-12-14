// Renderer task, buffer ownership with the M5 speaker, slot sequencing (fades, loop deadlines), stats.
//
// Buffer flow (DESIGN.md section 3): three static PCM blocks of 256 int16 at 24 kHz. The renderer fills free blocks
// and appends them to a small ready FIFO. The release callback runs in the speaker task when the mixer has finished
// reading a block (it has just adopted the next request, or the channel went idle) and only hands that exact block
// back to the renderer as a task-notification bit: the speaker task's stack is fixed by the library at
// 1536 + dma_buf_len*4 bytes (half of it a mix buffer), too small to call playRaw from there with a safe margin.
// The renderer enqueues the oldest ready block only when the channel's next library slot is empty (SpeakerPeek):
// playRaw with an explicit channel waits while that slot still holds a request the mixer has not adopted, which
// isPlaying() < 2 does not rule out (M5Unified 0.3.1 Speaker_Class.inl, _queue_raw / _set_next_wav_locked). Otherwise
// the block stays in the FIFO and is retried on the next release or a 1-tick poll. Steady state: one request playing,
// one queued in the library, one block rendered ahead.
#pragma GCC optimize("O2")
#include "Audio.h"
#include <M5Unified.h>
#include <esp_cpu.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <math.h>
#include <string.h>
#include <atomic>
#include "Synth.h"

namespace audio {

// Reads the state of a channel's next request slot. A pointer to a protected member named through a derived class is
// legal C++ and works on the base object; nothing is written. Depends on M5Unified's slot layout (0.3.1).
struct SpeakerPeek : m5::Speaker_Class {
    static bool nextSlotFree(m5::Speaker_Class& spk, uint8_t ch) {
        auto& ci = (spk.*(&SpeakerPeek::_ch_info))[ch];
        bool f = ci.flip.load(std::memory_order_relaxed);
        // flip only moves when the mixer adopts the slot it points at, which needs a published request; we are the
        // only writer on this channel, so an empty slot seen here is the one playRaw will claim at once.
        return (ci.wavinfo[f].state.load(std::memory_order_acquire) & wav_phase_mask) == wav_phase_empty;
    }
    // The mixer clears a channel's bit when it runs out of requests and sets it again only once one is published,
    // so a clear bit inside the release callback means this release left the channel idle (an underrun), even if a
    // writer is halfway through claiming a slot (which isPlaying(ch) would already count).
    static bool channelRunning(m5::Speaker_Class& spk, uint8_t ch) {
        return (spk.*(&SpeakerPeek::_play_channel_bits)).load() & (1u << ch);
    }
};

namespace {

using synth::kBlock;
constexpr int kBufs = 3;
constexpr uint8_t kCh = 0;  // M5 speaker virtual channel used by the stream
constexpr int kCore = 1, kRenderPrio = 6, kSpeakerPrio = 7;
constexpr float kMaster = 0.65f, kDroneSend = 0.50f, kToneAmp = 0.25f;
constexpr float kResDry = 0.60f, kResSend = 0.80f;  // sympathetic resonance (synth::Resonance) into the dry mix / room
constexpr float kFadeInSec = 2.0f, kFadeOutSec = 6.0f, kStealSec = 0.4f, kXSec = 0.8f, kMuteSec = 0.1f;
constexpr uint32_t kMinPeriod = 2 * kBlock;  // defensive: a zero period would spin the onset loop
constexpr int kWinBlocks = 94;               // stats window, ~1.003 s
constexpr int kHistBins = 256;
constexpr float kHistBinMs = 0.05f;
constexpr int kEvCap = 32;

// ---- shared with other tasks ------------------------------------------------------------------------------------------
QueueHandle_t gQ;
StaticQueue_t gQBuf;
uint8_t gQStore[sizeof(ws::SceneTargets)];
StaticTask_t gTcb;
StackType_t gStack[4096];  // bytes on ESP-IDF
std::atomic<TaskHandle_t> gTask{nullptr};

std::atomic<bool> gMute[3];
std::atomic<int> gVol[2] = {{kStartVolumePct}, {kSpeakerStartVolumePct}};  // per Output profile, %
std::atomic<int> gProfile{(int)Output::Headphones};
std::atomic<int> gAuditionReq{-1};
std::atomic<bool> gToneOn{false};
std::atomic<float> gToneHz{440.0f};
std::atomic<bool> gResetReq{false};
std::atomic<bool> gPrimed{false};

NoteOn gEv[kEvCap];
std::atomic<uint32_t> gEvHead{0}, gEvTail{0}, gEvDropped{0};

std::atomic<uint32_t> gUnderruns{0}, gEnqFails{0}, gLate{0};
uint8_t gReady[4];  // renderer-private FIFO: rendered blocks waiting for the library, oldest first
uint32_t gReadyHead = 0, gReadyTail = 0;
std::atomic<uint32_t> gRelGapMaxUs{0};
int64_t gLastReleaseUs = 0;  // speaker task only

// Timing anchor for audible-time estimates: "sample anchorSample finished mixing at anchorUs". Written by the release
// callback, read by the renderer; both copies are a few words under a spinlock.
portMUX_TYPE gAnchorMux = portMUX_INITIALIZER_UNLOCKED;
uint64_t gAnchorSample = 0;
int64_t gAnchorUs = 0;
int64_t gDmaLatencyUs = 0;

portMUX_TYPE gSnapMux = portMUX_INITIALIZER_UNLOCKED;  // short copy only: safe for callers of any priority
Stats gSnap;

// ---- renderer-private -------------------------------------------------------------------------------------------------
alignas(4) int16_t gPcm[kBufs][kBlock];
uint64_t gBufStart[kBufs];  // sample clock of each block's first sample (read by the release callback)
float gTmp[kBlock], gDry[kBlock], gWet[kBlock], gRet[kBlock];
ws::SceneTargets gIn;

enum class St : uint8_t { Idle, Active, Releasing, Stealing };
struct Slot {
    St st = St::Idle;
    bool has = false;         // id holds an AP identity
    ws::VoiceTarget id{};     // latest target of the AP currently in the slot
    ws::VoiceTarget pending{};  // admitted when the steal fade reaches zero
    uint64_t nextOnset = 0;
    synth::Ramp fade, x;
    synth::Note note;
    synth::OnePole lp;
    float lastX = -1;
    float dryEnd = 0, sendEnd = 0;  // gains at the end of the previous block
};
Slot gSlot[ws::kMaxVoices];
synth::Note gAud;
synth::OnePole gAudLp;
float gAudDry = 0, gAudSend = 0;
synth::Ramp gAudFade;   // 1 while the audition sounds; a re-press fades the old note out first (no click)
int gAudPending = -1;   // slot waiting for that fade to finish
synth::Drone gDrone;
synth::Room gRoom;
synth::Resonance gRes;
synth::Limiter gLim;
synth::Ramp gMuteR[3], gStartR, gToneR;
uint32_t gTonePh = 0;
uint64_t gClock = 0;
constexpr float kVolStepPerBlock = 0.5f;  // % per block for [ ] (a 2 % step takes 43 ms)
int gVolCur = -1;                          // M5 speaker volume applied (-1 = not yet)
float gDrive = 1, gDriveDb = 0;            // gain into the limiter applied at the end of the last block
std::atomic<float> gVolApplied{(float)kStartVolumePct};
float gVolCurF = kStartVolumePct, gVolRate = kVolStepPerBlock;  // ramp position (%) and % per block
int gVolLastTarget = kStartVolumePct, gProfSeen = (int)Output::Headphones;
uint32_t gCpuMhz = 240;

struct Acc {
    uint32_t n;
    uint64_t sum;
    uint32_t max;
    float minGain;
    uint32_t hist[kHistBins];
} gCum;
uint32_t gWinN = 0, gWinMax = 0;
uint64_t gWinSum = 0;
float gWinMinGain = 1;
float gWinPk = 0, gCumPk = 0;  // mix peak (absolute, full scale 1) before the limiter: last window / since reset
double gWinSq = 0;             // sum of squares over the window, for its RMS
uint32_t gBaseUnder = 0, gBaseFail = 0, gBaseLate = 0, gBaseDrop = 0;
uint32_t gMaxTotal = 0;

inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
// Same AP in the slot: generation and BSSID both match (a generation number alone could collide across sources).
inline bool sameAp(const ws::VoiceTarget& a, const ws::VoiceTarget& b) {
    return a.generation == b.generation && memcmp(a.bssid, b.bssid, 6) == 0;
}
inline float cycMs(uint64_t c) { return (float)c / (gCpuMhz * 1000.0f); }

// ---- release callback (speaker task, priority 7): short, never blocks -------------------------------------------------
// Enqueue ready blocks while the library's next slot is free (renderer only). Never enters playRaw's wait.
void flushReady() {
    while (gReadyTail != gReadyHead && SpeakerPeek::nextSlotFree(M5.Speaker, kCh)) {
        if (!M5.Speaker.playRaw(gPcm[gReady[gReadyTail & 3]], kBlock, ws::kSampleRate, false, 1, kCh, false)) {
            gEnqFails.fetch_add(1, std::memory_order_relaxed);  // the block stays in the FIFO
            return;
        }
        gReadyTail++;
    }
}

void onRelease(void*, const void* data, uint8_t ch) {
    if (ch != kCh) return;
    for (int i = 0; i < kBufs; i++) {
        if (data != gPcm[i]) continue;
        int64_t now = esp_timer_get_time();
        portENTER_CRITICAL(&gAnchorMux);
        gAnchorSample = gBufStart[i] + kBlock;
        gAnchorUs = now;
        portEXIT_CRITICAL(&gAnchorMux);
        if (gLastReleaseUs) {
            uint32_t gap = (uint32_t)(now - gLastReleaseUs);
            if (gap > gRelGapMaxUs.load(std::memory_order_relaxed)) gRelGapMaxUs.store(gap, std::memory_order_relaxed);
        }
        gLastReleaseUs = now;
        // Released with no request left on the channel: the mixer runs dry (an audible gap).
        if (gPrimed.load(std::memory_order_relaxed) && !SpeakerPeek::channelRunning(M5.Speaker, kCh))
            gUnderruns.fetch_add(1);
        TaskHandle_t t = gTask.load(std::memory_order_acquire);
        if (t) xTaskNotify(t, 1u << i, eSetBits);
        return;
    }
}

int64_t audibleUs(uint64_t sample) {
    portENTER_CRITICAL(&gAnchorMux);
    uint64_t as = gAnchorSample;
    int64_t au = gAnchorUs;
    portEXIT_CRITICAL(&gAnchorMux);
    if (au == 0) {  // nothing released yet: this block starts after the two blocks ahead of it
        as = gClock - 2 * kBlock;
        au = esp_timer_get_time();
    }
    return au + ((int64_t)sample - (int64_t)as) * 1000000 / ws::kSampleRate + gDmaLatencyUs;
}

void pushEvent(int slot, bool aud, uint8_t midi, ws::Instrument inst, uint64_t at) {
    uint32_t h = gEvHead.load(std::memory_order_relaxed);
    if (h - gEvTail.load(std::memory_order_acquire) >= (uint32_t)kEvCap) {
        gEvDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    NoteOn& e = gEv[h % kEvCap];
    e.slot = (uint8_t)slot;
    e.audition = aud;
    e.midi = midi;
    e.inst = inst;
    e.sample = at;
    e.audibleUs = audibleUs(at);
    gEvHead.store(h + 1, std::memory_order_release);
}

// ---- slot sequencing --------------------------------------------------------------------------------------------------
void silence(Slot& s) {
    s.note.stop();
    s.lp.reset();
    s.dryEnd = s.sendEnd = 0;
}

void adopt(Slot& s, const ws::VoiceTarget& t, uint64_t admission) {
    s.id = t;
    s.has = true;
    s.x.jump(clamp01(t.x));
    s.lastX = -1;
    s.nextOnset = admission + t.entryDelay;
    silence(s);
    s.fade.jump(0);
    s.fade.rate(1, kFadeInSec);
    s.st = St::Active;
}

void applyTarget(Slot& s, const ws::VoiceTarget& t, uint64_t now) {
    if (!s.has) {
        if (t.active) adopt(s, t, now);
        return;
    }
    if (s.st == St::Stealing) {
        if (sameAp(t, s.id)) {  // the old AP is back before the steal finished: undo it
            s.id = t;
            s.x.over(clamp01(t.x), kXSec);
            s.st = t.active ? St::Active : St::Releasing;
            s.fade.rate(t.active ? 1 : 0, t.active ? kFadeInSec : kFadeOutSec);
        } else {
            s.pending = t;
        }
        return;
    }
    if (!sameAp(t, s.id)) {  // another AP took the slot
        if (s.fade.cur <= 0) {               // nothing audible to fade
            silence(s);
            if (t.active) adopt(s, t, now);
            else { s.id = t; s.st = St::Idle; }
            return;
        }
        s.pending = t;
        s.st = St::Stealing;
        s.fade.over(0, kStealSec);  // 400 ms from whatever level the old voice has
        return;
    }
    // Same AP: identity fields (inst, color, midi, period) apply at the next strike; x ramps; loops never restart.
    bool wasActive = s.id.active;
    float oldX = s.id.x;
    s.id = t;
    if (t.x != oldX) s.x.over(clamp01(t.x), kXSec);
    if (t.active && !wasActive) {
        if (s.st == St::Idle) adopt(s, t, now);  // fully faded out: a fresh admission
        else {  // still releasing: reverse the fade from its level; first strike after entryDelay, not a stale deadline
            s.st = St::Active;
            s.fade.rate(1, kFadeInSec);
            s.nextOnset = now + t.entryDelay;
        }
    } else if (!t.active && wasActive) {
        s.st = St::Releasing;
        s.fade.rate(0, kFadeOutSec);
    }
}

void renderSlot(int idx, uint64_t now, float mel) {
    Slot& s = gSlot[idx];
    if (s.st == St::Stealing && s.fade.cur <= 0) {
        silence(s);
        if (s.pending.active) adopt(s, s.pending, now);  // admission = now: entryDelay is not eaten by the tail
        else { s.id = s.pending; s.st = St::Idle; }
    }
    if (s.st == St::Releasing && s.fade.cur <= 0) {
        silence(s);
        s.st = St::Idle;
    }
    if (s.st == St::Idle) return;

    float f = s.fade.next(), x = s.x.next();
    if (x != s.lastX) {
        s.lp.setCutoff(synth::presenceCutoff(x));
        s.lastX = x;
    }
    float dEnd = synth::presenceGain(x) * f * mel, sEnd = synth::presenceSend(x) * f * mel;

    bool sound = s.note.active();
    if (sound) memset(gTmp, 0, sizeof gTmp);
    int pos = 0;
    uint64_t end = now + kBlock;
    uint32_t period = s.id.period < kMinPeriod ? kMinPeriod : s.id.period;
    if (s.st == St::Active) {
        while (s.nextOnset < end) {
            int k = s.nextOnset > now ? (int)(s.nextOnset - now) : 0;  // overdue (after a steal): strike at once
            if (!sound) {
                memset(gTmp, 0, sizeof gTmp);
                sound = true;
            }
            s.note.render(gTmp + pos, k - pos);
            pos = k;
            s.note.start(s.id.inst, synth::midiHz(s.id.midi), s.id.color);
            pushEvent(idx, false, s.id.midi, s.id.inst, now + k);
            s.nextOnset += period;
        }
    } else if (s.st == St::Releasing) {
        while (s.nextOnset < end) s.nextOnset += period;  // no strikes, but the grid keeps its phase
    }
    if (sound) s.note.render(gTmp + pos, kBlock - pos);

    float dg = s.dryEnd, sg = s.sendEnd;
    s.dryEnd = dEnd;
    s.sendEnd = sEnd;
    if (!sound) {
        if (fabsf(s.lp.z) < 1e-6f) {
            s.lp.z = 0;
            return;
        }
        memset(gTmp, 0, sizeof gTmp);  // let the filter state ring out
    }
    float ddg = (dEnd - dg) / kBlock, dsg = (sEnd - sg) / kBlock;
    float z = s.lp.z, a = s.lp.a;
    for (int i = 0; i < kBlock; i++) {
        z += a * (gTmp[i] - z);
        gDry[i] += z * dg;
        gWet[i] += z * sg;
        dg += ddg;
        sg += dsg;
    }
    s.lp.z = z;
}

void startAudition(int idx) {
    if (idx < 0 || idx >= ws::kMaxVoices) return;
    Slot& s = gSlot[idx];
    if (!s.has) return;
    float x = s.x.cur;
    gAudDry = synth::presenceGain(x);
    gAudSend = synth::presenceSend(x);
    gAudLp.setCutoff(synth::presenceCutoff(x));
    gAudLp.reset();
    gAudFade.jump(1);
    gAud.start(s.id.inst, synth::midiHz(s.id.midi), s.id.color);
    pushEvent(idx, true, s.id.midi, s.id.inst, gClock);
}

// ---- one block --------------------------------------------------------------------------------------------------------
void publishStats() {
    Stats s{};
    s.blockMs = 1000.0f * kBlock / ws::kSampleRate;
    s.winMeanMs = gWinN ? cycMs(gWinSum) / gWinN : 0;
    s.winMaxMs = cycMs(gWinMax);
    s.winLimDb = 20.0f * log10f(gWinMinGain);
    s.winPkDb = 20.0f * log10f(fmaxf(gWinPk, 1e-6f));
    s.winRmsDb = 10.0f * log10f(fmaxf((float)(gWinSq / (gWinN ? gWinN * kBlock : 1)), 1e-12f));
    s.pkDb = 20.0f * log10f(fmaxf(gCumPk, 1e-6f));
    s.winRelGapMaxMs = gRelGapMaxUs.exchange(0, std::memory_order_relaxed) / 1000.0f;
    s.blocks = gCum.n;
    s.meanMs = gCum.n ? cycMs(gCum.sum) / gCum.n : 0;
    s.maxMs = cycMs(gCum.max);
    s.limDb = 20.0f * log10f(gCum.minGain);
    uint32_t want = (uint32_t)ceilf(gCum.n * 0.99f), acc = 0;
    for (int b = 0; b < kHistBins; b++) {
        acc += gCum.hist[b];
        if (acc >= want) {
            s.p99Ms = fminf((b + 1) * kHistBinMs, s.maxMs);  // bin upper edge, never above the true max
            break;
        }
    }
    uint32_t under = gUnderruns.load(), fail = gEnqFails.load(), late = gLate.load(), drop = gEvDropped.load();
    s.underruns = under - gBaseUnder;
    s.enqueueFails = fail - gBaseFail;
    s.late = late - gBaseLate;
    s.eventsDropped = drop - gBaseDrop;
    s.underrunsTotal = under;
    s.lateTotal = late;
    s.maxMsTotal = cycMs(gMaxTotal);
    s.sampleClock = gClock;
    s.snapUs = esp_timer_get_time();
    s.volumeNow = gVolCurF;
    s.m5Volume = (uint8_t)(gVolCur < 0 ? 0 : gVolCur);
    s.driveDb = gDriveDb;
    s.droneMajor = gDrone.majorMix();
    s.droneHigh = gDrone.highMix();

    portENTER_CRITICAL(&gSnapMux);
    gSnap = s;
    portEXIT_CRITICAL(&gSnapMux);

    gWinN = 0;
    gWinSum = 0;
    gWinMax = 0;
    gWinMinGain = 1;
    gWinPk = 0;
    gWinSq = 0;
}

void renderBlock(int b) {
    if (gResetReq.exchange(false)) {
        memset(&gCum, 0, sizeof gCum);
        gCum.minGain = 1;
        gCumPk = 0;
        gBaseUnder = gUnderruns.load();
        gBaseFail = gEnqFails.load();
        gBaseLate = gLate.load();
        gBaseDrop = gEvDropped.load();
    }
    const uint64_t now = gClock;
    gBufStart[b] = now;

    if (xQueueReceive(gQ, &gIn, 0) == pdTRUE) {
        for (int i = 0; i < ws::kMaxVoices; i++) applyTarget(gSlot[i], gIn.voice[i], now);
        gDrone.setCenter(gIn.center);
        gDrone.setGain(gIn.droneGain > 0 ? gIn.droneGain : 0);
    }

    // controls
    float m0[3], m1[3];
    for (int i = 0; i < 3; i++) {
        float tgt = gMute[i].load(std::memory_order_relaxed) ? 0.0f : 1.0f;
        if (tgt != gMuteR[i].tgt) gMuteR[i].rate(tgt, kMuteSec);
        m0[i] = gMuteR[i].cur;
        m1[i] = gMuteR[i].next();
    }
    // Volume: 1 step per block for [ ], a 2 s ramp (whatever the distance) when the profile changes.
    int prof = gProfile.load(std::memory_order_relaxed);
    int vt = gVol[prof].load(std::memory_order_relaxed);
    if (prof != gProfSeen) {
        gProfSeen = prof;
        gDrone.setHighOctave(prof == (int)Output::Speaker);
        gVolRate = fmaxf(fabsf(vt - gVolCurF) * synth::kBlockSec / 2.0f, 0.01f);
    } else if (vt != gVolLastTarget) {
        gVolRate = kVolStepPerBlock;
    }
    gVolLastTarget = vt;
    float drive0 = gDrive;
    if (gVolCurF != vt || gVolCur < 0) {
        gVolCurF = vt > gVolCurF ? fminf(gVolCurF + gVolRate, (float)vt) : fmaxf(gVolCurF - gVolRate, (float)vt);
        uint8_t v;
        volumeStages(gVolCurF, v, gDriveDb);
        gDrive = powf(10.0f, gDriveDb / 20.0f);
        if (v != gVolCur) {
            gVolCur = v;
            M5.Speaker.setVolume(v);
        }
        gVolApplied.store(gVolCurF, std::memory_order_relaxed);
    }
    // audition(): the last request before a block wins. A note still sounding is faded out over one block (10.7 ms)
    // and the new one starts in the next block, so a re-press never clicks.
    int aud = gAuditionReq.exchange(-1);
    if (aud >= 0) {
        if (gAud.active() && gAudFade.cur > 0) {
            gAudPending = aud;
            gAudFade.rate(0, synth::kBlockSec);
        } else {
            startAudition(aud);
        }
    }
    if (gAudPending >= 0 && (gAudFade.cur <= 0 || !gAud.active())) {
        gAud.stop();
        startAudition(gAudPending);
        gAudPending = -1;
    }
    float toneTgt = gToneOn.load(std::memory_order_relaxed) ? 1.0f : 0.0f;
    if (toneTgt != gToneR.tgt) gToneR.rate(toneTgt, 0.05f);
    float t0 = gToneR.cur, t1 = gToneR.next();
    float s0 = gStartR.cur, s1 = gStartR.next();

    memset(gDry, 0, sizeof gDry);
    memset(gWet, 0, sizeof gWet);

    // melody: the mute ramp is folded into each slot's block-end gain, so it is interpolated with them
    for (int i = 0; i < ws::kMaxVoices; i++) renderSlot(i, now, m1[0]);

    if (gAud.active() || fabsf(gAudLp.z) > 1e-6f) {
        memset(gTmp, 0, sizeof gTmp);
        gAud.render(gTmp, kBlock);
        float f0 = gAudFade.cur, f1 = gAudFade.next(), df = (f1 - f0) / kBlock;
        for (int i = 0; i < kBlock; i++, f0 += df) gTmp[i] *= f0;
        float z = gAudLp.z, a = gAudLp.a;
        for (int i = 0; i < kBlock; i++) {
            z += a * (gTmp[i] - z);
            gDry[i] += z * gAudDry;
            gWet[i] += z * gAudSend;
        }
        gAudLp.z = z;
    }

    // The melody so far (slots and audition, with the melody mute folded in) drives the sympathetic resonators.
    gRes.process(gDry, gTmp, kBlock, gDrone.majorMix());
    for (int i = 0; i < kBlock; i++) {
        gDry[i] += kResDry * gTmp[i];
        gWet[i] += kResSend * gTmp[i];
    }

    {  // always rendered: its gain and centre ramps must advance while silent (render returns early when silent)
        memset(gTmp, 0, sizeof gTmp);
        gDrone.render(gTmp, kBlock);
        float m = m0[1], dm = (m1[1] - m0[1]) / kBlock;
        for (int i = 0; i < kBlock; i++, m += dm) {
            float v = gTmp[i] * m;
            gDry[i] += v;
            gWet[i] += kDroneSend * v;
        }
    }

    gRoom.process(gWet, gRet, kBlock);

    float wm = m0[2], dwm = (m1[2] - m0[2]) / kBlock;
    float st = s0, dst = (s1 - s0) / kBlock;
    for (int i = 0; i < kBlock; i++, wm += dwm, st += dst) gDry[i] = (gDry[i] + gRet[i] * wm) * kMaster * st;
    if (t0 > 0 || t1 > 0) {
        uint32_t inc = synth::phaseInc(gToneHz.load(std::memory_order_relaxed));
        float ta = t0 * kToneAmp * s0, dta = (t1 * s1 - t0 * s0) * kToneAmp / kBlock;
        for (int i = 0; i < kBlock; i++, ta += dta) {
            gDry[i] += synth::sinLU(gTonePh) * ta;
            gTonePh += inc;
        }
    }

    float pk = 0, sq = 0;
    for (int i = 0; i < kBlock; i++) {
        float a = fabsf(gDry[i]);
        pk = a > pk ? a : pk;
        sq += gDry[i] * gDry[i];
    }
    if (pk > gWinPk) gWinPk = pk;
    if (pk > gCumPk) gCumPk = pk;
    gWinSq += sq;

    if (drive0 != 1.0f || gDrive != 1.0f) {  // drive, interpolated over the block
        float d = drive0, dd = (gDrive - drive0) / kBlock;
        for (int i = 0; i < kBlock; i++, d += dd) gDry[i] *= d;
    }
    gLim.process(gDry, kBlock);
    int16_t* out = gPcm[b];
    for (int i = 0; i < kBlock; i++) {
        float v = gDry[i] * 32767.0f;
        v = v > 32767.0f ? 32767.0f : (v < -32768.0f ? -32768.0f : v);
        out[i] = (int16_t)v;
    }
    gClock += kBlock;

    if (gLim.minGain < gWinMinGain) gWinMinGain = gLim.minGain;
    if (gLim.minGain < gCum.minGain) gCum.minGain = gLim.minGain;
    gLim.minGain = 1;
}

// Render time covers the whole block including the stats publish every kWinBlocks-th block.
void recordTiming(uint32_t cyc) {
    bool primed = gPrimed.load(std::memory_order_relaxed);
    if (primed && cycMs(cyc) > 1000.0f * kBlock / ws::kSampleRate) gLate.fetch_add(1);
    int bin = (int)(cycMs(cyc) / kHistBinMs);
    gCum.hist[bin < kHistBins ? bin : kHistBins - 1]++;
    gCum.n++;
    gCum.sum += cyc;
    if (cyc > gCum.max) gCum.max = cyc;
    if (primed && cyc > gMaxTotal) gMaxTotal = cyc;
    gWinN++;
    gWinSum += cyc;
    if (cyc > gWinMax) gWinMax = cyc;
}

void renderTask(void*) {
    gTask.store(xTaskGetCurrentTaskHandle(), std::memory_order_release);  // before the first play: see onRelease
    uint32_t freeMask = (1u << kBufs) - 1;
    int rendered = 0;
    for (;;) {
        flushReady();
        if (freeMask) {  // one block at a time, flushing in between, so priming fills the library as soon as it can
            int b = __builtin_ctz(freeMask);
            freeMask &= ~(1u << b);
            uint32_t c0 = esp_cpu_get_cycle_count();
            renderBlock(b);
            gReady[gReadyHead & 3] = (uint8_t)b;
            gReadyHead++;
            if (gWinN >= kWinBlocks) publishStats();  // timed with this block
            recordTiming(esp_cpu_get_cycle_count() - c0);
            if (rendered < kBufs && ++rendered == kBufs) gPrimed.store(true);
            continue;
        }
        // A ready block that could not go out: with both library slots taken the next release frees one; with one
        // published but not yet adopted (startup, after running dry) no release is coming, so poll every tick.
        bool poll = gReadyTail != gReadyHead && M5.Speaker.isPlaying(kCh) < 2;
        uint32_t bits = 0;
        xTaskNotifyWait(0, 0xFFFFFFFFu, &bits, poll ? 1 : pdMS_TO_TICKS(100));
        freeMask |= bits & ((1u << kBufs) - 1);
    }
}

}  // namespace

// ---- public API -------------------------------------------------------------------------------------------------------
bool begin() {
    synth::init();
    gRoom.init();
    gRes.init();
    gLim.init();
    memset(&gCum, 0, sizeof gCum);
    gCum.minGain = 1;
    for (auto& m : gMuteR) m.jump(1);
    gStartR.jump(0);
    gStartR.rate(1, 0.5f);  // ramp the output up from silence
    gToneR.jump(0);
    gCpuMhz = getCpuFrequencyMhz();
    gQ = xQueueCreateStatic(1, sizeof(ws::SceneTargets), gQStore, &gQBuf);

    auto& spk = M5.Speaker;
    spk.end();
    auto cfg = spk.config();
    cfg.task_priority = kSpeakerPrio;
    cfg.task_pinned_core = kCore;
    spk.config(cfg);
    gDmaLatencyUs = (int64_t)cfg.dma_buf_count * cfg.dma_buf_len * 1000000 / cfg.sample_rate;
    spk.setBufferReleaseCallback(nullptr, onRelease);  // before the first play*()
    uint8_t v0;
    float d0;
    volumeStages(kStartVolumePct, v0, d0);
    spk.setVolume(v0);
    spk.setChannelVolume(kCh, 255);
    if (!spk.begin()) return false;
    return xTaskCreateStaticPinnedToCore(renderTask, "render", sizeof gStack, nullptr, kRenderPrio, gStack, &gTcb,
                                         kCore) != nullptr;
}

void publish(const ws::SceneTargets& t) { xQueueOverwrite(gQ, &t); }

void setMute(Bus b, bool m) { gMute[(int)b].store(m); }
bool muted(Bus b) { return gMute[(int)b].load(); }
float volumeGain(float pct) {
    if (pct <= 0) return 0;
    if (pct > 100) pct = 100;
    float a = powf(10.0f, (kDriveDb - kVolRangeDb * (1.0f - pct / 100.0f)) / 20.0f);
    return pct < kVolTaperPct ? a * pct / kVolTaperPct : a;
}
void volumeStages(float pct, uint8_t& m5Volume, float& driveDb) {
    float a = volumeGain(pct);
    m5Volume = (uint8_t)lrintf(kUnityVolume * sqrtf(fminf(a, 1.0f)));  // the library's gain is quadratic
    driveDb = a > 1.0f ? 20.0f * log10f(a) : 0.0f;
}
void setVolume(int pct) { gVol[gProfile.load()].store(pct < 0 ? 0 : (pct > 100 ? 100 : pct)); }
int volume() { return gVol[gProfile.load()].load(); }
void setOutputProfile(Output o) { gProfile.store((int)o); }
Output outputProfile() { return (Output)gProfile.load(); }
float appliedVolume() { return gVolApplied.load(); }
void audition(int slot) { gAuditionReq.store(slot); }
void setTestTone(bool on, float hz) {
    gToneHz.store(hz);
    gToneOn.store(on);
}

bool pollNoteOn(NoteOn& e) {
    uint32_t t = gEvTail.load(std::memory_order_relaxed);
    if (t == gEvHead.load(std::memory_order_acquire)) return false;
    e = gEv[t % kEvCap];
    gEvTail.store(t + 1, std::memory_order_release);
    return true;
}

void getStats(Stats& out) {
    portENTER_CRITICAL(&gSnapMux);
    out = gSnap;
    portEXIT_CRITICAL(&gSnapMux);
    TaskHandle_t t = gTask.load();
    out.renderStackFree = t ? uxTaskGetStackHighWaterMark(t) : 0;
    static TaskHandle_t spk = nullptr;  // the callback (with its playRaw) runs on this stack
    if (!spk) spk = xTaskGetHandle("spk_task");
    out.spkStackFree = spk ? uxTaskGetStackHighWaterMark(spk) : 0;
}

void resetStats() { gResetReq.store(true); }

}  // namespace audio
