// Host tests for lib/scene. Build and run: tools/host_test.sh
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "Scene.h"

using namespace ws;

static int g_pass = 0, g_fail = 0;
#define CHECK(c)                                                       \
    do {                                                               \
        if (c) {                                                       \
            ++g_pass;                                                  \
        } else {                                                       \
            ++g_fail;                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);        \
        }                                                              \
    } while (0)
#define NEAR(a, b, eps) CHECK(fabs((double)(a) - (double)(b)) <= (eps))

// ---- fixtures -------------------------------------------------------------------------------------------------------
static ScanGeneration G;  // ~2.7 KB, keep it off the stack

struct Mac {
    uint8_t b[6];
};
static Mac mac(int id) { return Mac{{0x02, 0x00, 0x00, 0x00, (uint8_t)(id >> 8), (uint8_t)id}}; }

static void begin(uint32_t t) {
    memset(&G, 0, sizeof(G));
    G.t_ms = t;
    G.ok = true;
}
static void add(const Mac& m, int rssi, const char* ssid = "", uint8_t ch = 6) {
    if (G.count >= kMaxAps) {
        printf("fixture overflow\n");
        ++g_fail;
        return;
    }
    ApObs& o = G.aps[G.count++];
    memcpy(o.bssid, m.b, 6);
    snprintf(o.ssid, sizeof(o.ssid), "%s", ssid);
    o.rssi = (int8_t)rssi;
    o.channel = ch;
    o.auth = 3;
}
static void addId(int id, int rssi) { add(mac(id), rssi); }
static void failed(uint32_t t) {
    begin(t);
    G.ok = false;
}

static bool sameMac(const uint8_t* a, const Mac& m) { return memcmp(a, m.b, 6) == 0; }
static int slotOf(const Scene& s, const Mac& m) {
    ApView v;
    for (int k = 0; k < kMaxVoices; ++k)
        if (s.slotView(k, v) && sameMac(v.bssid, m)) return k;
    return -1;
}
static bool inTable(const Scene& s, const Mac& m, ApView* out = nullptr) {
    ApView v;
    for (int k = 0; k < kMaxVoices; ++k)
        if (s.slotView(k, v) && sameMac(v.bssid, m)) {
            if (out) *out = v;
            return true;
        }
    static ApView rows[kMaxAps];
    int n = s.othersView(rows, kMaxAps);
    for (int i = 0; i < n; ++i)
        if (sameMac(rows[i].bssid, m)) {
            if (out) *out = rows[i];
            return true;
        }
    return false;
}
static bool sameVoice(const VoiceTarget& a, const VoiceTarget& b) {
    return a.active == b.active && a.generation == b.generation && memcmp(a.bssid, b.bssid, 6) == 0 &&
           a.midi == b.midi && a.inst == b.inst && a.color == b.color && a.period == b.period &&
           a.entryDelay == b.entryDelay && a.x == b.x;
}
static bool sameTargets(const SceneTargets& a, const SceneTargets& b) {
    if (a.seq != b.seq || a.center != b.center || a.droneGain != b.droneGain) return false;
    for (int k = 0; k < kMaxVoices; ++k)
        if (!sameVoice(a.voice[k], b.voice[k])) return false;
    return true;
}
static uint32_t lcg(uint32_t& s) { return s = s * 1664525u + 1013904223u; }
// First BSSID id >= start whose home vote is `c`.
static int idWithHome(Center c, int start) {
    for (int id = start;; ++id) {
        Mac m = mac(id);
        if (mapping::home(m.b) == c) return id;
    }
}

// ---- tests ----------------------------------------------------------------------------------------------------------
static void testHash() {
    // Standard FNV-1a 32 vectors.
    CHECK(mapping::fnv1a32("", 0) == 0x811c9dc5u);
    CHECK(mapping::fnv1a32("a", 1) == 0xe40c292cu);
    CHECK(mapping::fnv1a32("foobar", 6) == 0xbf9cf968u);
    // H = FNV-1a over tag, 0, bytes.
    const uint8_t buf[] = {'d', 'e', 'g', 'r', 'e', 'e', 0, 1, 2, 3};
    CHECK(mapping::H("degree", buf + 7, 3) == mapping::fnv1a32(buf, sizeof(buf)));
    CHECK(mapping::kVersion == 1);

    // Pinned values (computed independently in Python); a change here means mapping version 1 changed.
    const Mac a{{0x80, 0x45, 0x6B, 0x77, 0x13, 0xB0}};
    CHECK(mapping::midiNote(a.b) == 81);
    CHECK(mapping::period(a.b) == 162254u);
    CHECK(mapping::entryDelay(a.b) == 35328u);
    CHECK(mapping::color(a.b) == 0.310f);
    CHECK(mapping::instrument("", a.b) == Instrument::Pluck);
    CHECK(mapping::home(a.b) == Center::Major);
    const Mac b{{0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
    CHECK(mapping::midiNote(b.b) == 66);
    CHECK(mapping::period(b.b) == 368400u);
    CHECK(mapping::entryDelay(b.b) == 65520u);
    CHECK(mapping::color(b.b) == 0.367f);
    CHECK(mapping::instrument(nullptr, b.b) == Instrument::Pluck);
    CHECK(mapping::home(b.b) == Center::Minor);
    CHECK(mapping::instrument("HomeNet", b.b) == Instrument::Pad);
    CHECK(mapping::instrument("eduroam", b.b) == Instrument::Pluck);
    CHECK(mapping::instrument("HomeNet", a.b) == Instrument::Pad);  // SSID family ignores the BSSID
}

static void testDeterminism() {
    const Mac a{{0x80, 0x45, 0x6B, 0x77, 0x13, 0xB0}};
    const Mac b{{0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
    static Scene s1, s2;
    s1 = Scene();
    s2 = Scene();
    begin(1000);
    add(a, -50, "HomeNet");
    add(b, -60, "");
    CHECK(s1.ingest(G));
    G.t_ms = 777777;  // different time, same identity
    CHECK(s2.ingest(G));
    for (int k = 0; k < 2; ++k) CHECK(sameVoice(s1.targets().voice[k], s2.targets().voice[k]));
    const VoiceTarget& va = s1.targets().voice[0];
    CHECK(sameMac(va.bssid, a));
    CHECK(va.midi == 81 && va.period == 162254u && va.entryDelay == 35328u && va.color == 0.310f);
    CHECK(va.inst == Instrument::Pad);
    const VoiceTarget& vb = s1.targets().voice[1];
    CHECK(sameMac(vb.bssid, b));
    CHECK(vb.midi == 66 && vb.period == 368400u && vb.entryDelay == 65520u && vb.color == 0.367f);
    CHECK(vb.inst == Instrument::Pluck);  // hidden: BSSID fallback
}

static void testRanges() {
    const uint8_t allowed[] = {62, 64, 66, 69, 71, 74, 76, 78, 81, 83};
    int deg[5] = {}, oct[2] = {}, inst[3] = {}, instB[3] = {}, home[2] = {};
    int bad = 0;
    float cmin = 1, cmax = 0;
    uint32_t pmin = UINT32_MAX, pmax = 0, emin = UINT32_MAX, emax = 0;
    uint32_t seed = 12345;
    const int N = 6000;
    for (int i = 0; i < N; ++i) {
        uint8_t m[6];
        for (int k = 0; k < 6; ++k) m[k] = (uint8_t)(lcg(seed) >> 24);
        uint8_t note = mapping::midiNote(m);
        bool ok = false;
        for (uint8_t a : allowed) ok |= note == a;
        bad += !ok;
        ++deg[mapping::degree(m)];
        ++oct[note >= 74];
        uint32_t p = mapping::period(m), e = mapping::entryDelay(m);
        pmin = p < pmin ? p : pmin;
        pmax = p > pmax ? p : pmax;
        emin = e < emin ? e : emin;
        emax = e > emax ? e : emax;
        bad += (e % 24) != 0;
        float c = mapping::color(m);
        cmin = c < cmin ? c : cmin;
        cmax = c > cmax ? c : cmax;
        char ssid[33];
        snprintf(ssid, sizeof(ssid), "net-%08x", (unsigned)lcg(seed));
        ++inst[(int)mapping::instrument(ssid, m)];
        ++instB[(int)mapping::instrument("", m)];
        ++home[(int)mapping::home(m)];
    }
    CHECK(bad == 0);
    CHECK(pmin >= 120000u && pmax <= 480000u && pmax - pmin > 340000u);
    CHECK(emin >= 9600u && emax <= 67200u && emax - emin > 50000u);
    CHECK(cmin >= 0.0f && cmax <= 1.0f && cmax - cmin > 0.95f);
    for (int d = 0; d < 5; ++d) CHECK(deg[d] > N / 5 * 0.9 && deg[d] < N / 5 * 1.1);
    for (int o = 0; o < 2; ++o) CHECK(oct[o] > N / 2 * 0.93 && oct[o] < N / 2 * 1.07);
    for (int f = 0; f < 3; ++f) CHECK(inst[f] > N / 3 * 0.9 && inst[f] < N / 3 * 1.1);
    for (int f = 0; f < 3; ++f) CHECK(instB[f] > N / 3 * 0.9 && instB[f] < N / 3 * 1.1);
    for (int h = 0; h < 2; ++h) CHECK(home[h] > N / 2 * 0.93 && home[h] < N / 2 * 1.07);
    CHECK(mapping::presence(-95) == 0.0f && mapping::presence(-40) == 1.0f && mapping::presence(-100) == 0.0f &&
          mapping::presence(-20) == 1.0f);
    NEAR(mapping::presence(-67.5f), 0.5, 1e-6);
}

static float smoothedAfter(int from, int to, uint32_t dtMs, int steps) {
    static Scene s;
    s = Scene();
    begin(10000);
    addId(1, from);
    s.ingest(G);
    for (int k = 1; k <= steps; ++k) {
        begin(10000 + dtMs * k / steps);
        addId(1, to);
        s.ingest(G);
    }
    ApView v;
    s.slotView(0, v);
    return v.rssi;
}

static void testSmoothing() {
    const double e1 = 1 - exp(-1.0);
    NEAR(smoothedAfter(-80, -80, 0, 0), -80, 1e-6);                          // r starts at the first RSSI
    NEAR(smoothedAfter(-80, -50, 2500, 1), -80 + 30 * e1, 1e-3);             // rise: tau 2.5 s
    NEAR(smoothedAfter(-50, -80, 6000, 1), -50 - 30 * e1, 1e-3);             // fall: tau 6 s
    NEAR(smoothedAfter(-50, -80, 2500, 1), -50 - 30 * (1 - exp(-2.5 / 6)), 1e-3);
    NEAR(smoothedAfter(-80, -50, 2500, 10), -80 + 30 * e1, 2e-3);            // depends on elapsed time only
    const float rise = smoothedAfter(-80, -50, 4000, 1) + 80, fall = -50 - smoothedAfter(-50, -80, 4000, 1);
    CHECK(rise > fall + 5);  // same step, same time: rising moves faster

    // Held between observations: a missed scan leaves r and x alone.
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    begin(4000);
    addId(1, -40);
    s.ingest(G);
    float x = s.targets().voice[0].x;
    begin(8000);
    s.ingest(G);
    CHECK(s.targets().voice[0].x == x);
    CHECK(s.targets().voice[0].active);
}

static void testOneAp() {
    static Scene s;
    s = Scene();
    CHECK(s.targets().seq == 0);
    CHECK(s.targets().droneGain == 0.0f);
    begin(500);
    addId(7, -60);
    CHECK(s.ingest(G));
    const SceneTargets& t = s.targets();
    CHECK(t.seq == 1);
    CHECK(t.voice[0].active && t.voice[0].generation == 1 && sameMac(t.voice[0].bssid, mac(7)));
    for (int k = 1; k < kMaxVoices; ++k) CHECK(!t.voice[k].active && t.voice[k].generation == 0);
    NEAR(t.voice[0].x, 35.0 / 55, 1e-6);
    CHECK(t.center == Center::Major);  // default mode
    NEAR(t.droneGain, pow(10, -34 / 20.0) * (0.25 + 0.75 * 35.0 / 55), 1e-6);
    SceneStatus st = s.status(1500);
    CHECK(st.voiced == 1 && st.seen == 1 && st.tableSize == 1 && st.scanAgeMs == 1000 && !st.stale);
    CHECK(s.othersCount() == 0);
}

static void testFortyAps() {
    static Scene s;
    s = Scene();
    begin(0);
    // ids 1..6 unique strengths, ids 7..12 tie at -60, the rest weaker; added in reverse order.
    for (int id = 40; id >= 1; --id) addId(id, id <= 6 ? -40 - id : (id <= 12 ? -60 : -70 - id / 4));
    s.ingest(G);
    const SceneTargets& t = s.targets();
    for (int k = 0; k < 6; ++k) CHECK(t.voice[k].active && sameMac(t.voice[k].bssid, mac(k + 1)));
    CHECK(sameMac(t.voice[6].bssid, mac(7)) && sameMac(t.voice[7].bssid, mac(8)));  // tie: ascending BSSID
    SceneStatus st = s.status(0);
    CHECK(st.voiced == 8 && st.seen == 40 && st.tableSize == 40);
    CHECK(s.othersCount() == 32);
    ApView rows[4];
    CHECK(s.othersView(rows, 4) == 4);
    CHECK(sameMac(rows[0].bssid, mac(9)) && sameMac(rows[3].bssid, mac(12)) && rows[0].slot == -1);
    CHECK(s.othersView(rows, 4, 30) == 2);
    CHECK(t.droneGain > 0.0f);

    // Row order is stable across scans even when ranks change.
    begin(4000);
    for (int id = 1; id <= 40; ++id) addId(id, id <= 8 ? -80 + id : -85);
    s.ingest(G);
    for (int k = 0; k < 6; ++k) CHECK(sameMac(s.targets().voice[k].bssid, mac(k + 1)));
    for (int k = 0; k < kMaxVoices; ++k) CHECK(s.targets().voice[k].generation == 1);
}

static void testMissAndRediscover() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    addId(2, -65);
    s.ingest(G);
    begin(4000);
    addId(2, -65);
    s.ingest(G);  // AP 1 missed once
    CHECK(s.targets().voice[0].active);
    ApView v;
    CHECK(s.slotView(0, v) && v.missed == 1 && !v.releasing);
    CHECK(s.status(4000).voiced == 2);
    begin(8000);
    addId(2, -65);
    s.ingest(G);  // missed twice: release
    CHECK(!s.targets().voice[0].active);
    CHECK(s.slotView(0, v) && v.releasing && v.slot == 0);
    CHECK(s.status(8000).voiced == 1 && s.status(8000).seen == 1);
    begin(12000);
    addId(1, -62);
    addId(2, -65);
    s.ingest(G);  // rediscovered: same slot, no generation bump
    CHECK(s.targets().voice[0].active && s.targets().voice[0].generation == 1);
    CHECK(sameMac(s.targets().voice[0].bssid, mac(1)));

    // Expiry 30 s after the loss was confirmed (second miss at t = 20000).
    for (uint32_t t = 16000; t <= 48000; t += 4000) {
        begin(t);
        addId(2, -65);
        s.ingest(G);
        CHECK(inTable(s, mac(1)));
    }
    begin(52000);
    addId(2, -65);
    s.ingest(G);  // 52000 - 20000 >= 30000
    CHECK(!inTable(s, mac(1)));
    CHECK(!s.slotView(0, v) && !s.targets().voice[0].active);
    CHECK(s.status(52000).tableSize == 1);

    // The same BSSID returning to its old (now empty) slot is not a different AP: no bump.
    begin(56000);
    addId(1, -60);
    addId(2, -65);
    s.ingest(G);
    CHECK(s.targets().voice[0].active && s.targets().voice[0].generation == 1);
}

static void testFailedScan() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    SceneTargets before = s.targets();
    failed(4000);
    CHECK(!s.ingest(G));
    CHECK(sameTargets(before, s.targets()));
    SceneStatus st = s.status(5000);
    CHECK(st.stale && st.scanAgeMs == 5000 && st.voiced == 1);
    ApView v;
    CHECK(s.slotView(0, v) && v.missed == 0);  // a failed scan is not a miss
    begin(8000);
    s.ingest(G);  // first real miss
    CHECK(s.targets().voice[0].active && !s.status(8000).stale);
    failed(12000);
    s.ingest(G);
    CHECK(s.targets().voice[0].active);
    begin(16000);
    s.ingest(G);  // second real miss
    CHECK(!s.targets().voice[0].active);
}

static void eightIncumbents(uint32_t t, int weak7, int weak8) {
    begin(t);
    for (int id = 1; id <= 6; ++id) addId(id, -50);
    addId(7, weak7);
    addId(8, weak8);
}

static void testStealing() {
    static Scene s;
    s = Scene();
    // Challenger 4 dB above the weakest: never steals.
    eightIncumbents(0, -75, -75);
    s.ingest(G);
    for (int k = 1; k <= 3; ++k) {
        eightIncumbents(4000 * k, -75, -75);
        addId(20, -71);
        s.ingest(G);
    }
    CHECK(slotOf(s, mac(20)) == -1);

    // Two challengers >= 5 dB above for two scans: one replacement per scan, strongest challenger first,
    // weakest incumbent (tie -> higher BSSID) first.
    s = Scene();
    eightIncumbents(0, -76, -76);
    s.ingest(G);
    uint16_t gen[kMaxVoices];
    for (int k = 0; k < kMaxVoices; ++k) gen[k] = s.targets().voice[k].generation;
    eightIncumbents(4000, -76, -76);
    addId(21, -60);
    addId(22, -61);
    s.ingest(G);  // streak 1
    CHECK(slotOf(s, mac(21)) == -1 && slotOf(s, mac(22)) == -1);
    eightIncumbents(8000, -76, -76);
    addId(21, -60);
    addId(22, -61);
    s.ingest(G);  // streak 2: 21 replaces 8 (slot 7)
    CHECK(slotOf(s, mac(21)) == 7 && slotOf(s, mac(22)) == -1 && slotOf(s, mac(8)) == -1);
    CHECK(s.targets().voice[7].active && sameMac(s.targets().voice[7].bssid, mac(21)));
    for (int k = 0; k < kMaxVoices; ++k) CHECK(s.targets().voice[k].generation == gen[k] + (k == 7));
    eightIncumbents(12000, -76, -76);
    addId(21, -60);
    addId(22, -61);
    s.ingest(G);  // 22 (streak 3) replaces 7 (slot 6)
    CHECK(slotOf(s, mac(22)) == 6 && slotOf(s, mac(7)) == -1);
    for (int k = 0; k < kMaxVoices; ++k) CHECK(s.targets().voice[k].generation == gen[k] + (k >= 6));
    CHECK(s.status(12000).voiced == 8);

    // A broken streak restarts: weakest -80, challenger 6 dB above, then falls away, then returns.
    s = Scene();
    eightIncumbents(0, -80, -80);
    s.ingest(G);
    eightIncumbents(4000, -80, -80);
    addId(30, -74);
    s.ingest(G);  // streak 1
    eightIncumbents(8000, -80, -80);
    addId(30, -90);
    s.ingest(G);  // r falls to about -81.8: reset
    eightIncumbents(12000, -80, -80);
    addId(30, -60);
    s.ingest(G);  // r rises to about -64.4: streak 1
    CHECK(slotOf(s, mac(30)) == -1);
    eightIncumbents(16000, -80, -80);
    addId(30, -60);
    s.ingest(G);  // streak 2
    CHECK(slotOf(s, mac(30)) == 7);

    // A challenger missed in a scan loses its streak.
    s = Scene();
    eightIncumbents(0, -80, -80);
    s.ingest(G);
    eightIncumbents(4000, -80, -80);
    addId(31, -60);
    s.ingest(G);
    eightIncumbents(8000, -80, -80);
    s.ingest(G);
    eightIncumbents(12000, -80, -80);
    addId(31, -60);
    s.ingest(G);
    CHECK(slotOf(s, mac(31)) == -1);
    eightIncumbents(16000, -80, -80);
    addId(31, -60);
    s.ingest(G);
    CHECK(slotOf(s, mac(31)) == 7);

    // A releasing slot is vacant: a newcomer takes it at once, without hysteresis, and bumps the generation.
    s = Scene();
    eightIncumbents(0, -70, -70);
    s.ingest(G);
    for (uint32_t t = 4000; t <= 8000; t += 4000) {
        begin(t);
        for (int id = 1; id <= 7; ++id) addId(id, -50);
        s.ingest(G);  // 8 missed twice by t = 8000
    }
    CHECK(!s.targets().voice[7].active && s.targets().voice[7].generation == 1);
    begin(12000);
    for (int id = 1; id <= 7; ++id) addId(id, -50);
    addId(40, -85);
    s.ingest(G);
    CHECK(slotOf(s, mac(40)) == 7 && s.targets().voice[7].active && s.targets().voice[7].generation == 2);
    ApView v;
    CHECK(inTable(s, mac(8), &v) && v.slot == -1 && v.releasing);
    // Rediscovered after losing its slot: an ordinary unvoiced candidate (would need to steal).
    begin(16000);
    for (int id = 1; id <= 7; ++id) addId(id, -50);
    addId(40, -85);
    addId(8, -82);
    s.ingest(G);
    CHECK(slotOf(s, mac(8)) == -1 && slotOf(s, mac(40)) == 7);
}

static void testBelowThreshold() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -96);
    s.ingest(G);
    CHECK(!s.targets().voice[0].active && s.status(0).voiced == 0 && s.status(0).seen == 1);
    CHECK(s.targets().droneGain > 0.0f);  // the bed still hears it
    begin(4000);
    addId(1, -95);
    s.ingest(G);  // r = -96 + 1 * (1 - e^-1.6) < -95
    CHECK(!s.targets().voice[0].active);
    begin(8000);
    addId(1, -87);
    s.ingest(G);
    CHECK(s.targets().voice[0].active);
}

static void testEviction() {
    static Scene s;
    s = Scene();
    auto full = [](uint32_t t, bool with64) {
        begin(t);
        for (int id = 1; id <= 63; ++id) addId(id, id <= 8 ? -40 : -80);
        if (with64) addId(64, -80);
    };
    full(0, true);
    s.ingest(G);
    CHECK(s.status(0).tableSize == 64);
    // Weaker newcomer: rejected.
    full(4000, false);  // a scan carries at most 64 APs; 64 is missed once and stays
    addId(100, -90);
    s.ingest(G);
    CHECK(!inTable(s, mac(100)) && s.status(4000).tableSize == 64);
    // Stronger newcomer: evicts the weakest unvoiced entry (all -80: highest BSSID, id 64).
    full(8000, false);
    addId(101, -70);
    s.ingest(G);
    CHECK(inTable(s, mac(101)) && !inTable(s, mac(64)) && s.status(8000).tableSize == 64);
    for (int id = 1; id <= 8; ++id) CHECK(slotOf(s, mac(id)) >= 0);  // voiced entries are never evicted

    // Expired entries go first, within the same scan.
    s = Scene();
    full(0, true);
    s.ingest(G);
    full(4000, false);
    s.ingest(G);
    full(8000, false);
    s.ingest(G);  // 64 lost at 8000
    full(36000, false);
    addId(103, -95);
    s.ingest(G);  // not yet expired, newcomer weaker than everyone: rejected
    CHECK(!inTable(s, mac(103)) && inTable(s, mac(64)));
    full(38000, false);
    addId(103, -95);
    s.ingest(G);  // 38000 - 8000 = 30000: expired, room for the weak newcomer
    CHECK(inTable(s, mac(103)) && !inTable(s, mac(64)));
}

static void testCenter() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -50);
    s.ingest(G);
    CHECK(s.targets().center == Center::Major);  // default mode
    uint32_t seq = s.targets().seq;
    s.setCenterMode(CenterMode::Minor);
    CHECK(s.targets().center == Center::Minor && s.targets().seq == seq + 1);
    s.setCenterMode(CenterMode::Minor);
    CHECK(s.targets().seq == seq + 1);  // no change, no publish
    s.setCenterMode(CenterMode::Major);
    CHECK(s.targets().center == Center::Major);

    // Auto: initial tie -> D major.
    const int maj1 = idWithHome(Center::Major, 1000), maj2 = idWithHome(Center::Major, maj1 + 1),
              maj3 = idWithHome(Center::Major, maj2 + 1), maj4 = idWithHome(Center::Major, maj3 + 1),
              maj5 = idWithHome(Center::Major, maj4 + 1);
    const int min1 = idWithHome(Center::Minor, 1000), min2 = idWithHome(Center::Minor, min1 + 1),
              min3 = idWithHome(Center::Minor, min2 + 1);
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    CHECK(s.targets().center == Center::Major);  // nothing voted yet
    begin(0);
    addId(maj1, -60);
    addId(min1, -60);
    s.ingest(G);
    CHECK(s.targets().center == Center::Major);
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    begin(0);
    addId(maj1, -60);
    addId(min1, -59);
    s.ingest(G);
    CHECK(s.targets().center == Center::Minor);  // initial majority

    // Hysteresis: 60 % for 20 s of completed scans; a failed scan neither resets nor confirms.
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    auto base = [&](uint32_t t) {
        begin(t);
        addId(maj1, -50);
        addId(maj2, -55);
        addId(min1, -60);
    };
    base(0);
    s.ingest(G);
    CHECK(s.targets().center == Center::Major);
    // Hold starts at 4000; the 12000..16000 interval contains a failed scan and does not count: switch at 28000.
    for (uint32_t t = 4000; t <= 28000; t += 4000) {
        base(t);
        addId(min2, -40);
        addId(min3, -40);
        addId(min1 + 0, -40);  // duplicate BSSID in one scan: harmless
        s.ingest(G);
        if (t == 12000) {
            failed(14000);
            s.ingest(G);
        }
        CHECK(s.targets().center == (t < 28000 ? Center::Major : Center::Minor));
    }
    // In Minor mode the published center ignores the vote; Auto picks it up again.
    s.setCenterMode(CenterMode::Major);
    CHECK(s.targets().center == Center::Major);
    s.setCenterMode(CenterMode::Auto);
    CHECK(s.targets().center == Center::Minor);

    // An interruption restarts the 20 s.
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    base(0);
    s.ingest(G);
    for (uint32_t t = 4000; t <= 44000; t += 4000) {
        base(t);
        addId(min2, -40);
        addId(min3, -40);
        if (t == 12000) {  // two strong major APs: minor share 1.25/3.75 < 60 %; they stay fresh through 16000
            addId(maj3, -30);
            addId(maj4, -30);
        }
        s.ingest(G);
        // hold restarts at 20000 (maj3/maj4 released): switch at 40000
        CHECK(s.targets().center == (t < 40000 ? Center::Major : Center::Minor));
    }
    (void)maj5;
}

static void testDrone() {
    static Scene s;
    s = Scene();
    begin(0);
    s.ingest(G);
    CHECK(s.targets().droneGain == 0.0f);
    const double floor = pow(10, -34 / 20.0) * 0.25, cap = pow(10, -27 / 20.0);
    begin(0);
    addId(1, -95);
    s.ingest(G);
    NEAR(s.targets().droneGain, floor, 1e-7);
    s = Scene();
    begin(0);
    for (int id = 1; id <= 40; ++id) addId(id, -35);
    s.ingest(G);
    NEAR(s.targets().droneGain, cap, 1e-6);  // 32 unvoiced at x = 1
    s = Scene();
    begin(0);
    for (int id = 1; id <= 8; ++id) addId(id, -40);
    s.ingest(G);
    NEAR(s.targets().droneGain, pow(10, -34 / 20.0), 1e-6);  // all voiced: no bed term
    // Random scenes stay inside [floor, cap].
    uint32_t seed = 99;
    bool inside = true;
    for (int trial = 0; trial < 200; ++trial) {
        s = Scene();
        for (int scan = 0; scan < 4; ++scan) {
            begin(scan * 4000);
            int n = 1 + lcg(seed) % kMaxAps;
            for (int k = 0; k < n; ++k) addId(1 + lcg(seed) % 100, -100 + (int)(lcg(seed) % 80));
            s.ingest(G);
            float g = s.targets().droneGain;
            inside &= g >= floor * 0.999 && g <= cap * 1.0001;
        }
    }
    CHECK(inside);
    // All APs lost: silent.
    s = Scene();
    begin(0);
    addId(1, -50);
    s.ingest(G);
    begin(4000);
    s.ingest(G);
    CHECK(s.targets().droneGain > 0.0f);  // one miss holds
    begin(8000);
    s.ingest(G);
    CHECK(s.targets().droneGain == 0.0f);
}

static void testFreeze() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    SceneTargets before = s.targets();
    s.setFrozen(true);
    CHECK(s.frozen() && s.status(0).frozen);
    begin(4000);
    addId(1, -45);
    addId(2, -50);
    CHECK(!s.ingest(G));
    s.setCenterMode(CenterMode::Major);
    CHECK(sameTargets(before, s.targets()));
    CHECK(slotOf(s, mac(2)) == 1);  // the live view keeps updating
    s.setFrozen(false);
    const SceneTargets& t = s.targets();
    CHECK(t.seq == before.seq + 1);
    CHECK(t.voice[1].active && sameMac(t.voice[1].bssid, mac(2)) && t.center == Center::Major);
    CHECK(t.voice[0].x > before.voice[0].x);
}

static void testFamilyResolution() {
    static Scene s;
    s = Scene();
    const Mac b{{0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
    begin(0);
    add(b, -50, "");
    s.ingest(G);
    CHECK(s.targets().voice[0].inst == Instrument::Pluck);  // hidden: BSSID fallback
    begin(4000);
    add(b, -50, "HomeNet");
    s.ingest(G);
    CHECK(s.targets().voice[0].inst == Instrument::Pad && s.targets().voice[0].generation == 1);
    begin(8000);
    add(b, -50, "");
    s.ingest(G);  // hidden again: remembered
    CHECK(s.targets().voice[0].inst == Instrument::Pad);
    ApView v;
    CHECK(s.slotView(0, v) && strcmp(v.ssid, "HomeNet") == 0 && v.channel == 6 && v.auth == 3 && v.midi == 66);
}

// ---- review regressions ---------------------------------------------------------------------------------------------
// R1: a table full of confirmed-lost entries must not lock out a live newcomer once their release has finished.
static void testFullTableAfterLoss() {
    static Scene s;
    s = Scene();
    begin(0);
    for (int id = 1; id <= 8; ++id) addId(id, -85);
    s.ingest(G);
    begin(4000);
    for (int id = 1; id <= 64; ++id) addId(id, id <= 8 ? -85 : -81);  // 4 dB: no stealing
    s.ingest(G);
    CHECK(s.status(4000).tableSize == 64 && s.status(4000).voiced == 8);
    begin(8000);
    s.ingest(G);
    begin(12000);
    s.ingest(G);  // everything confirmed lost at 12000
    begin(20000);  // 8 s later: the 6 s release is over
    addId(200, -83);
    s.ingest(G);
    SceneStatus st = s.status(20000);
    CHECK(inTable(s, mac(200)));
    CHECK(st.seen == 1 && st.voiced == 1 && slotOf(s, mac(200)) >= 0);
}

// R2: after its release has ended a returning AP goes through admission, and an expired one starts afresh.
static void testReturnAfterRelease() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    for (uint32_t t = 4000; t <= 12000; t += 4000) {
        begin(t);
        s.ingest(G);  // lost at 8000, release over at 14000
    }
    begin(16000);
    addId(1, -100);
    s.ingest(G);
    ApView v;
    CHECK(!s.targets().voice[0].active && s.status(16000).voiced == 0);
    CHECK(inTable(s, mac(1), &v) && v.slot == -1 && v.missed == 0);

    // Expired (lost at 8000, 32 s of absence at 40000): a fresh record, smoothing restarts at the new RSSI.
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    for (uint32_t t = 4000; t <= 36000; t += 4000) {
        begin(t);
        s.ingest(G);
    }
    begin(40000);
    addId(1, -70);
    s.ingest(G);
    CHECK(inTable(s, mac(1), &v) && v.rssi == -70.0f);
    CHECK(s.targets().voice[0].active && s.targets().voice[0].generation == 1);  // same AP back in slot 0
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    for (uint32_t t = 4000; t <= 36000; t += 4000) {
        begin(t);
        s.ingest(G);
    }
    begin(40000);
    addId(1, -100);
    s.ingest(G);
    CHECK(!s.targets().voice[0].active && s.status(40000).voiced == 0);
}

// R3: only time covered by successful observations counts toward the Auto hold.
static void testAutoIgnoresFailedTime() {
    const int maj1 = idWithHome(Center::Major, 1000);
    const int min1 = idWithHome(Center::Minor, 1000), min2 = idWithHome(Center::Minor, min1 + 1);
    static Scene s;
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    auto scan = [&](uint32_t t, bool minors) {
        begin(t);
        addId(maj1, -50);
        if (minors) {
            addId(min1, -40);
            addId(min2, -40);
        }
        s.ingest(G);
    };
    scan(0, false);
    CHECK(s.targets().center == Center::Major);
    scan(4000, true);  // hold starts
    for (uint32_t t = 8000; t <= 24000; t += 4000) {
        failed(t);
        s.ingest(G);
    }
    for (uint32_t t = 28000; t <= 52000; t += 4000) {
        scan(t, true);  // accumulates 4 s per scan from 28000: 20 s reached at 48000
        CHECK(s.targets().center == (t < 48000 ? Center::Major : Center::Minor));
    }
}

// R4: a slot that ends a freeze with the AP it had when frozen keeps its published generation.
static void testThawKeepsGeneration() {
    static Scene s;
    s = Scene();
    eightIncumbents(0, -80, -80);
    s.ingest(G);
    SceneTargets before = s.targets();
    s.setFrozen(true);
    for (uint32_t t = 4000; t <= 8000; t += 4000) {
        eightIncumbents(t, -80, -80);
        addId(50, -60);
        s.ingest(G);  // 50 steals slot 7 from 8 at 8000
    }
    CHECK(slotOf(s, mac(50)) == 7);
    for (uint32_t t = 12000; t <= 16000; t += 4000) {
        eightIncumbents(t, -80, -80);
        s.ingest(G);  // 50 lost at 16000; 8 takes slot 7 back
    }
    CHECK(slotOf(s, mac(8)) == 7);
    s.setFrozen(false);
    const SceneTargets& t = s.targets();
    CHECK(t.seq == before.seq + 1);
    CHECK(sameMac(t.voice[7].bssid, mac(8)) && t.voice[7].active);
    CHECK(t.voice[7].generation == before.voice[7].generation);
    // A real replacement after the thaw still changes the generation.
    for (uint32_t t2 = 20000; t2 <= 24000; t2 += 4000) {
        eightIncumbents(t2, -80, -80);
        addId(51, -60);
        s.ingest(G);
    }
    CHECK(slotOf(s, mac(51)) == 7 && s.targets().voice[7].generation != before.voice[7].generation);
}

// R5: exact Auto boundaries survive rounding.
static void testAutoExactBoundaries() {
    const int maj1 = idWithHome(Center::Major, 1000), maj2 = idWithHome(Center::Major, maj1 + 1);
    const int min1 = idWithHome(Center::Minor, 1000), min2 = idWithHome(Center::Minor, min1 + 1);
    static Scene s;
    s = Scene();
    s.setCenterMode(CenterMode::Auto);
    // Weights scaled by the 55 dB span: 13.75 + clamp(r + 95, 0, 55). Three integer-RSSI voters cannot tie exactly
    // (the 13.75 terms never cancel), so the tie uses two voters, one clamped at the floor: 13.75 each -> D.
    begin(0);
    addId(maj1, -100);
    addId(min1, -95);
    s.ingest(G);
    CHECK(s.targets().center == Center::Major);
    (void)min2;

    // Exactly 60 %: minor 13.75 + 29 = 42.75 vs major (13.75 + 1) + 13.75 = 28.5; 2 x 42.75 == 3 x 28.5.
    for (int k = 0; k < 2; ++k) {  // -67: one dB short (41.75), never switches
        const int minRssi = k == 0 ? -66 : -67;
        s = Scene();
        s.setCenterMode(CenterMode::Auto);
        begin(0);
        addId(maj1, -94);
        addId(maj2, -95);
        s.ingest(G);
        for (uint32_t t = 4000; t <= 28000; t += 4000) {
            begin(t);
            addId(maj1, -94);
            addId(maj2, -95);
            addId(min1, minRssi);
            s.ingest(G);
            bool minor = minRssi == -66 && t >= 24000;
            CHECK(s.targets().center == (minor ? Center::Minor : Center::Major));
        }
    }
}

// R6: a newcomer listed twice in one scan, hidden first and named second, keeps the name.
static void testDuplicateNewcomerName() {
    static Scene s;
    s = Scene();
    const Mac b{{0x00, 0x11, 0x22, 0x33, 0x44, 0x55}};
    begin(0);
    add(b, -50, "");
    add(b, -50, "HomeNet");
    add(b, -50, "");
    s.ingest(G);
    ApView v;
    CHECK(s.slotView(0, v) && strcmp(v.ssid, "HomeNet") == 0);
    CHECK(s.targets().voice[0].inst == Instrument::Pad);
    CHECK(s.status(0).tableSize == 1);
}

// R7: elapsed time is the unsigned modular difference of the millisecond stamps.
static void testElapsedTime() {
    static Scene s;
    s = Scene();
    begin(0);
    addId(1, -60);
    s.ingest(G);
    begin(0x80000000u + 1000u);  // > 2^31 ms later (only failed scans in between)
    addId(1, -40);
    s.ingest(G);
    ApView v;
    CHECK(s.slotView(0, v));
    NEAR(v.rssi, -40, 1e-3);
    // Wrap of the 32-bit clock.
    s = Scene();
    begin(0xFFFFF000u);
    addId(1, -80);
    s.ingest(G);
    begin(0xFFFFF000u + 2500u);
    addId(1, -50);
    s.ingest(G);
    CHECK(s.slotView(0, v));
    NEAR(v.rssi, -80 + 30 * (1 - exp(-1.0)), 1e-3);
}

int main() {
    testHash();
    testDeterminism();
    testRanges();
    testSmoothing();
    testOneAp();
    testFortyAps();
    testMissAndRediscover();
    testFailedScan();
    testStealing();
    testBelowThreshold();
    testEviction();
    testCenter();
    testDrone();
    testFreeze();
    testFamilyResolution();
    testFullTableAfterLoss();
    testReturnAfterRelease();
    testAutoIgnoresFailedTime();
    testThawKeepsGeneration();
    testAutoExactBoundaries();
    testDuplicateNewcomerName();
    testElapsedTime();
    printf("sizeof(Scene) = %zu bytes (includes 2 x SceneTargets = %zu)\n", sizeof(Scene), 2 * sizeof(SceneTargets));
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
