#include "Scene.h"

#include <math.h>
#include <string.h>

namespace ws {

// ---- mapping --------------------------------------------------------------------------------------------------------
namespace mapping {

uint32_t fnv1a32(const void* data, size_t n, uint32_t h) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= kFnvPrime;
    }
    return h;
}

uint32_t H(const char* tag, const void* bytes, size_t n) {
    const uint8_t zero = 0;
    uint32_t h = fnv1a32(tag, strlen(tag));
    h = fnv1a32(&zero, 1, h);
    return fnv1a32(bytes, n, h);
}

uint8_t degree(const uint8_t bssid[6]) { return (uint8_t)(H("degree", bssid, 6) % 5); }

uint8_t midiNote(const uint8_t bssid[6]) {
    static const uint8_t kSteps[5] = {0, 2, 4, 7, 9};
    return (uint8_t)(62 + kSteps[degree(bssid)] + 12 * (H("oct", bssid, 6) % 2));
}

uint32_t period(const uint8_t bssid[6]) { return 120000u + H("period", bssid, 6) % 360001u; }

// 0.4 + (h % 2401) / 1000 s at 24 kHz: 1 ms = 24 samples, so the value is exact in samples.
uint32_t entryDelay(const uint8_t bssid[6]) {
    return (400u + H("entry", bssid, 6) % 2401u) * (uint32_t)(kSampleRate / 1000);
}

float color(const uint8_t bssid[6]) { return (float)(H("color", bssid, 6) % 1001u) / 1000.0f; }

static size_t ssidLen(const char* ssid) {
    if (!ssid) return 0;
    size_t n = 0;
    while (n < 32 && ssid[n]) ++n;
    return n;
}

Instrument instrument(const char* ssid, const uint8_t bssid[6]) {
    size_t n = ssidLen(ssid);
    uint32_t h = n ? H("family", ssid, n) : H("family", bssid, 6);
    return static_cast<Instrument>(h % 3);
}

// Ambiguity: the spec says an AP "votes D major pentatonic or B minor pentatonic by H("home", BSSID)%2" without the
// order. Simplest reading, in the order written: 0 -> D major, 1 -> B minor.
Center home(const uint8_t bssid[6]) { return (H("home", bssid, 6) % 2) ? Center::Minor : Center::Major; }

float presence(float r) {
    float x = (r - kFloorDbm) / kSpanDb;
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

}  // namespace mapping

// ---- constants ------------------------------------------------------------------------------------------------------
namespace {
constexpr float kTauRise = 2.5f;          // s
constexpr float kTauFall = 6.0f;          // s
constexpr float kAdmitDbm = mapping::kFloorDbm;  // admission threshold = presence floor
constexpr float kStealMarginDb = 5.0f;
constexpr uint8_t kStealScans = 2;
constexpr uint8_t kMissesToRelease = 2;
constexpr uint32_t kReleaseMs = 6000;   // the renderer's release fade; afterwards the slot is empty
constexpr uint32_t kExpireMs = 30000;
// Auto switch share 60 %: tested as 2 * challenger >= 3 * incumbent.
constexpr uint32_t kAutoHoldMs = 20000;
constexpr int kVoters = 3;
}  // namespace

// ---- Scene ----------------------------------------------------------------------------------------------------------
Scene::Scene() {
    memset(ap_, 0, sizeof(ap_));
    for (int i = 0; i < kMaxAps; ++i) ap_[i].slot = -1;
    for (int s = 0; s < kMaxVoices; ++s) {
        slotAp_[s] = -1;
        slotEver_[s] = false;
    }
    memset(&work_, 0, sizeof(work_));
    seq_ = 0;
    lastScanMs_ = 0;
    haveScan_ = false;
    stale_ = false;
    frozen_ = false;
    mode_ = CenterMode::Major;
    autoInit_ = false;
    autoCenter_ = Center::Major;
    autoHolding_ = false;
    autoGap_ = false;
    autoLastMs_ = 0;
    autoHeldMs_ = 0;
    work_.center = currentCenter();
    work_.droneGain = 0.0f;
    pub_ = work_;  // seq 0: nothing published yet
}

bool Scene::stronger(const Ap& a, const Ap& b) {
    if (a.r != b.r) return a.r > b.r;
    return memcmp(a.bssid, b.bssid, 6) < 0;
}

int Scene::find(const uint8_t bssid[6]) const {
    for (int i = 0; i < kMaxAps; ++i)
        if (ap_[i].used && memcmp(ap_[i].bssid, bssid, 6) == 0) return i;
    return -1;
}

void Scene::setName(Ap& a, const char* ssid) {
    size_t n = 0;
    while (n < 32 && ssid[n]) ++n;
    if (n == 0) return;  // hidden: keep the last known name (and its family)
    memcpy(a.ssid, ssid, n);
    a.ssid[n] = 0;
    // A newly resolved family goes out with the next publish; the renderer applies it on the next strike.
    a.inst = mapping::instrument(a.ssid, a.bssid);
}

void Scene::observe(Ap& a, const ApObs& o, uint32_t now) {
    float dt = (float)(uint32_t)(now - a.lastObsMs) / 1000.0f;  // modular: survives the 49.7-day wrap
    float raw = (float)o.rssi;
    float tau = raw > a.r ? kTauRise : kTauFall;
    a.r += (raw - a.r) * (1.0f - expf(-dt / tau));
    a.raw = o.rssi;
    a.channel = o.channel;
    a.auth = o.auth;
    a.lastObsMs = now;
    a.missed = 0;
    a.lostMs = 0;
    a.seenNow = true;
    setName(a, o.ssid);
}

int Scene::insert(const ApObs& o, uint32_t now) {
    int idx = -1;
    for (int i = 0; i < kMaxAps && idx < 0; ++i)
        if (!ap_[i].used) idx = i;
    if (idx < 0) {
        // Table full (expired entries were already removed this scan): evict the weakest unvoiced entry if the
        // newcomer is stronger. Ambiguity: "unvoiced" = holds no slot. Lost entries whose release has finished
        // have already given up their slot (step 0) and qualify; entries still fading out do not.
        int victim = -1;
        for (int i = 0; i < kMaxAps; ++i) {
            if (ap_[i].slot >= 0) continue;
            if (victim < 0 || stronger(ap_[victim], ap_[i])) victim = i;
        }
        if (victim < 0 || !((float)o.rssi > ap_[victim].r)) return -1;
        idx = victim;
        dropSlot(ap_[idx]);  // no-op: victims hold no slot
    }
    Ap& a = ap_[idx];
    memset(&a, 0, sizeof(a));
    memcpy(a.bssid, o.bssid, 6);
    a.used = true;
    a.slot = -1;
    a.r = (float)o.rssi;  // r starts at the first RSSI
    a.midi = mapping::midiNote(a.bssid);
    a.color = mapping::color(a.bssid);
    a.period = mapping::period(a.bssid);
    a.entryDelay = mapping::entryDelay(a.bssid);
    a.home = mapping::home(a.bssid);
    a.inst = mapping::instrument(nullptr, a.bssid);
    a.lastObsMs = now;
    observe(a, o, now);  // dt = 0: r stays at the first RSSI; fills channel, auth, name
    return idx;
}

void Scene::assign(int slot, int idx) {
    Ap& a = ap_[idx];
    VoiceTarget& v = work_.voice[slot];
    if (!slotEver_[slot] || memcmp(v.bssid, a.bssid, 6) != 0) ++v.generation;
    slotEver_[slot] = true;
    memcpy(v.bssid, a.bssid, 6);
    slotAp_[slot] = (int8_t)idx;
    a.slot = (int8_t)slot;
    a.streak = 0;
}

void Scene::dropSlot(Ap& a) {
    if (a.slot < 0) return;
    slotAp_[a.slot] = -1;
    work_.voice[a.slot].active = false;
    a.slot = -1;
}

bool Scene::ingest(const ScanGeneration& g) {
    if (!g.ok) {
        // A failed scan holds everything (no misses counted, no timers advanced) and marks the scene stale.
        stale_ = true;
        autoGap_ = true;
        return false;
    }
    const uint32_t now = g.t_ms;
    stale_ = false;
    haveScan_ = true;
    lastScanMs_ = now;

    const int count = g.count > kMaxAps ? kMaxAps : g.count;
    for (int i = 0; i < kMaxAps; ++i) ap_[i].seenNow = false;

    // 0. Deadlines of confirmed-lost APs, before this scan's observations can revive them. Ambiguity: "30 s of
    //    confirmed absence" counts from the completed scan that confirmed the loss (the second consecutive miss) and
    //    is checked at completed scans. Once the 6 s release fade is over, the AP gives up its slot: it is then an
    //    ordinary unvoiced entry (evictable; on return it goes through admission). An expired AP that returns is
    //    a new record, so its smoothing restarts.
    for (int i = 0; i < kMaxAps; ++i) {
        Ap& a = ap_[i];
        if (!a.used || a.missed < kMissesToRelease) continue;
        uint32_t lost = now - a.lostMs;
        if (lost >= kReleaseMs) dropSlot(a);
        if (lost >= kExpireMs) a.used = false;
    }

    // 1. Update known APs; collect newcomers (deduplicated by BSSID within the scan).
    uint8_t newIdx[kMaxAps];
    int nNew = 0;
    bool newDup = false;
    for (int k = 0; k < count; ++k) {
        const ApObs& o = g.aps[k];
        int i = find(o.bssid);
        if (i >= 0) {
            observe(ap_[i], o, now);
            continue;
        }
        bool dup = false;
        for (int j = 0; j < nNew && !dup; ++j) dup = memcmp(g.aps[newIdx[j]].bssid, o.bssid, 6) == 0;
        if (!dup) newIdx[nNew++] = (uint8_t)k;
        newDup |= dup;
    }

    // 2. Misses; the second consecutive miss confirms the loss (release starts, voice goes inactive).
    for (int i = 0; i < kMaxAps; ++i) {
        Ap& a = ap_[i];
        if (!a.used || a.seenNow) continue;
        if (a.missed < 255) ++a.missed;
        if (a.missed == kMissesToRelease) a.lostMs = now;
    }

    // 3. Insert newcomers strongest first (ties by ascending BSSID), so a newcomer never evicts a stronger one.
    for (int k = 1; k < nNew; ++k) {
        uint8_t v = newIdx[k];
        int j = k;
        while (j > 0) {
            const ApObs& a = g.aps[v];
            const ApObs& b = g.aps[newIdx[j - 1]];
            bool before = a.rssi != b.rssi ? a.rssi > b.rssi : memcmp(a.bssid, b.bssid, 6) < 0;
            if (!before) break;
            newIdx[j] = newIdx[j - 1];
            --j;
        }
        newIdx[j] = v;
    }
    for (int k = 0; k < nNew; ++k) insert(g.aps[newIdx[k]], now);
    if (newDup) {
        // A newcomer listed more than once: its later entries were skipped above. Keep the last non-empty SSID,
        // as observe() does for known APs (RSSI: the first entry; a repeat at dt = 0 would not move r anyway).
        for (int k = 0; k < count; ++k) {
            if (!g.aps[k].ssid[0]) continue;
            int i = find(g.aps[k].bssid);
            if (i >= 0) setName(ap_[i], g.aps[k].ssid);
        }
    }

    // 4. Slots, center, drone.
    allocate();
    updateAuto(now);
    autoLastMs_ = now;
    autoGap_ = false;
    refreshTargets();
    if (frozen_) return false;
    publish();
    return true;
}

void Scene::allocate() {
    // Candidates: fresh (missed < 2) entries without a slot and r >= kAdmitDbm, strongest first.
    uint8_t cand[kMaxAps];
    int n = 0;
    for (int i = 0; i < kMaxAps; ++i) {
        Ap& a = ap_[i];
        if (!a.used) continue;
        if (a.slot >= 0 || !fresh(a) || a.r < kAdmitDbm) {
            a.streak = 0;
            continue;
        }
        int j = n++;
        while (j > 0 && stronger(a, ap_[cand[j - 1]])) {
            cand[j] = cand[j - 1];
            --j;
        }
        cand[j] = (uint8_t)i;
    }

    // Fill vacant slots immediately. Ambiguity: a slot whose AP is confirmed lost (releasing) counts as vacant, but
    // truly empty slots are used first (lowest index), then the releasing slot lost longest ago (ties: lowest index),
    // so a voice fading out is reclaimed only when needed. The released AP keeps its table entry without a slot.
    // (A releasing slot exists only during the 6 s fade; afterwards step 0 of ingest() has emptied it.)
    int ci = 0;
    while (ci < n) {
        int s = -1;
        for (int k = 0; k < kMaxVoices && s < 0; ++k)
            if (slotAp_[k] < 0) s = k;
        if (s < 0) {
            uint32_t oldest = 0;
            for (int k = 0; k < kMaxVoices; ++k) {
                const Ap& o = ap_[slotAp_[k]];
                if (fresh(o)) continue;
                uint32_t age = lastScanMs_ - o.lostMs;
                if (s < 0 || age > oldest) {
                    s = k;
                    oldest = age;
                }
            }
        }
        if (s < 0) break;
        if (slotAp_[s] >= 0) ap_[slotAp_[s]].slot = -1;
        assign(s, cand[ci++]);
    }
    if (ci >= n) return;

    // All slots hold fresh APs. Stealing: a challenger must beat the weakest incumbent by >= 5 dB on two consecutive
    // completed scans in which it was observed. Ambiguity: "the weakest incumbent" is re-evaluated at each scan
    // (it need not be the same AP both times); weakest = last in strength order (lowest r, ties: higher BSSID).
    int w = -1;
    for (int k = 0; k < kMaxVoices; ++k)
        if (w < 0 || stronger(ap_[slotAp_[w]], ap_[slotAp_[k]])) w = k;
    Ap& weak = ap_[slotAp_[w]];
    int best = -1;
    for (int j = ci; j < n; ++j) {
        Ap& c = ap_[cand[j]];
        if (c.seenNow && c.r >= weak.r + kStealMarginDb) {
            if (c.streak < 255) ++c.streak;
        } else {
            c.streak = 0;
        }
        if (best < 0 && c.streak >= kStealScans) best = cand[j];  // cand is sorted: first hit is the strongest
    }
    if (best >= 0) {  // at most one replacement per scan
        weak.slot = -1;
        weak.streak = 0;
        assign(w, best);
    }
}

void Scene::updateAuto(uint32_t now) {
    // Strongest three fresh APs vote, weighted 0.25 + x.
    int top[kVoters];
    int nTop = 0;
    for (int i = 0; i < kMaxAps; ++i) {
        const Ap& a = ap_[i];
        if (!a.used || !fresh(a)) continue;
        int j;
        if (nTop < kVoters) {
            j = nTop++;
        } else if (stronger(a, ap_[top[kVoters - 1]])) {
            j = kVoters - 1;  // drops the current third
        } else {
            continue;
        }
        while (j > 0 && stronger(a, ap_[top[j - 1]])) {
            top[j] = top[j - 1];
            --j;
        }
        top[j] = i;
    }
    if (nTop == 0) {
        // No evidence: keep the current center and restart the hold timer. Ambiguity: the spec does not say.
        autoHolding_ = false;
        return;
    }
    // Weights 0.25 + x scaled by the span (55 dB): 13.75 + clamp(r - floor, 0, 55), summed in double. 13.75 is exact
    // in binary, so ties and the exact 60 % boundary are not lost to rounding (exact for integer RSSI, which a steady
    // AP has).
    double wMajor = 0, wMinor = 0;
    for (int k = 0; k < nTop; ++k) {
        const Ap& a = ap_[top[k]];
        const double span = mapping::kSpanDb;
        double d = (double)a.r - (double)mapping::kFloorDbm;
        double w = 0.25 * span + (d < 0 ? 0 : (d > span ? span : d));
        (a.home == Center::Major ? wMajor : wMinor) += w;
    }
    if (!autoInit_) {  // initial majority wins, ties choose D
        autoInit_ = true;
        autoCenter_ = wMinor > wMajor ? Center::Minor : Center::Major;
        autoHolding_ = false;
        return;
    }
    const bool major = autoCenter_ == Center::Major;
    const double challenger = major ? wMinor : wMajor, incumbent = major ? wMajor : wMinor;
    if (2 * challenger >= 3 * incumbent) {  // challenger >= 60 % of the total weight
        // "20 s of successful observations": only the interval between two consecutive completed scans counts;
        // an interval containing a failed scan adds nothing (but does not reset the hold).
        if (!autoHolding_) {
            autoHolding_ = true;
            autoHeldMs_ = 0;
        } else if (!autoGap_) {
            autoHeldMs_ += (uint32_t)(now - autoLastMs_);
        }
        if (autoHeldMs_ >= kAutoHoldMs) {
            autoCenter_ = major ? Center::Minor : Center::Major;
            autoHolding_ = false;
        }
    } else {
        autoHolding_ = false;
    }
}

Center Scene::currentCenter() const {
    switch (mode_) {
        case CenterMode::Minor: return Center::Minor;
        case CenterMode::Major: return Center::Major;
        default: return autoInit_ ? autoCenter_ : Center::Major;  // nothing voted yet: the tie rule picks D
    }
}

void Scene::refreshTargets() {
    for (int s = 0; s < kMaxVoices; ++s) {
        VoiceTarget& v = work_.voice[s];
        if (slotAp_[s] < 0) {
            v.active = false;  // other fields keep the last occupant's values
            continue;
        }
        const Ap& a = ap_[slotAp_[s]];
        v.active = fresh(a);
        v.midi = a.midi;
        v.inst = a.inst;
        v.color = a.color;
        v.period = a.period;
        v.entryDelay = a.entryDelay;
        v.x = mapping::presence(a.r);
    }
    work_.center = currentCenter();

    // Drone: 10^((-34 + 7*min(1, sum x_unvoiced / 12)) / 20) * (0.25 + 0.75 * x_strongest).
    // Ambiguity: only fresh APs count; "unvoiced" = fresh APs without a slot (a fresh AP with a slot is voiced).
    const Ap* best = nullptr;
    float sumU = 0;
    for (int i = 0; i < kMaxAps; ++i) {
        const Ap& a = ap_[i];
        if (!a.used || !fresh(a)) continue;
        if (!best || stronger(a, *best)) best = &a;
        if (a.slot < 0) sumU += mapping::presence(a.r);
    }
    if (!best) {
        work_.droneGain = 0.0f;
    } else {
        float bed = sumU / 12.0f;
        if (bed > 1.0f) bed = 1.0f;
        work_.droneGain = powf(10.0f, (-34.0f + 7.0f * bed) / 20.0f) * (0.25f + 0.75f * mapping::presence(best->r));
    }
}

void Scene::publish() {
    // After a freeze, a slot may hold the same AP it had at the last publish although the live generation moved on
    // (replaced and restored while frozen). The renderer never saw the replacement: keep the published generation.
    // Without a freeze this is a no-op, since the generation only changes together with the BSSID.
    for (int s = 0; s < kMaxVoices; ++s) {
        VoiceTarget& w = work_.voice[s];
        const VoiceTarget& p = pub_.voice[s];
        if (p.generation != 0 && memcmp(w.bssid, p.bssid, 6) == 0) w.generation = p.generation;
    }
    work_.seq = ++seq_;
    pub_ = work_;
}

void Scene::setCenterMode(CenterMode m) {
    if (m == mode_) return;
    mode_ = m;
    work_.center = currentCenter();
    if (!frozen_) publish();
}

void Scene::setFrozen(bool f) {
    if (f == frozen_) return;
    frozen_ = f;
    if (!f) publish();
}

// ---- view -----------------------------------------------------------------------------------------------------------
void Scene::fillView(const Ap& a, ApView& out) const {
    memcpy(out.bssid, a.bssid, 6);
    memcpy(out.ssid, a.ssid, sizeof(out.ssid));
    out.rssi = a.r;
    out.rawRssi = a.raw;
    out.x = mapping::presence(a.r);
    out.channel = a.channel;
    out.auth = a.auth;
    out.midi = a.midi;
    out.inst = a.inst;
    out.slot = a.slot;
    out.missed = a.missed;
    out.releasing = !fresh(a);
}

bool Scene::slotView(int slot, ApView& out) const {
    if (slot < 0 || slot >= kMaxVoices || slotAp_[slot] < 0) return false;
    fillView(ap_[slotAp_[slot]], out);
    return true;
}

int Scene::sortedOthers(uint8_t* idx) const {
    int n = 0;
    for (int i = 0; i < kMaxAps; ++i) {
        const Ap& a = ap_[i];
        if (!a.used || a.slot >= 0) continue;
        int j = n++;
        while (j > 0 && stronger(a, ap_[idx[j - 1]])) {
            idx[j] = idx[j - 1];
            --j;
        }
        idx[j] = (uint8_t)i;
    }
    return n;
}

int Scene::othersCount() const {
    int n = 0;
    for (int i = 0; i < kMaxAps; ++i)
        if (ap_[i].used && ap_[i].slot < 0) ++n;
    return n;
}

int Scene::othersView(ApView* out, int maxRows, int skip) const {
    uint8_t idx[kMaxAps];
    int n = sortedOthers(idx);
    int w = 0;
    for (int k = skip < 0 ? 0 : skip; k < n && w < maxRows; ++k) fillView(ap_[idx[k]], out[w++]);
    return w;
}

SceneStatus Scene::status(uint32_t now_ms) const {
    SceneStatus st;
    st.voiced = 0;
    st.seen = 0;
    st.tableSize = 0;
    for (int s = 0; s < kMaxVoices; ++s)
        if (slotAp_[s] >= 0 && fresh(ap_[slotAp_[s]])) ++st.voiced;
    for (int i = 0; i < kMaxAps; ++i) {
        if (!ap_[i].used) continue;
        ++st.tableSize;
        if (fresh(ap_[i])) ++st.seen;
    }
    st.haveScan = haveScan_;
    st.scanAgeMs = haveScan_ ? now_ms - lastScanMs_ : UINT32_MAX;
    st.stale = stale_;
    st.frozen = frozen_;
    st.mode = mode_;
    st.center = pub_.center;
    return st;
}

}  // namespace ws
