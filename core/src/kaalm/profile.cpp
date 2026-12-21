// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include <cmath>
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/profile.h"
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <deque>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>

namespace dect2::kaalm {

namespace {
BroadcastProfile make(ProfileId id, const char* name, int K, int slots, int nl, LevelSpec a, LevelSpec b, LevelSpec c, int layers,
                      kaalm::Profile codec, int rate) {
    BroadcastProfile p;
    p.id = id; p.name = name; p.numCarriers = K; p.slots = slots; p.numLevels = nl;
    p.levels[0] = a; p.levels[1] = b; p.levels[2] = c;
    p.audioLayers = layers; p.codec = codec; p.internalRate = rate;
    return p;
}
BroadcastProfile withBase28(BroadcastProfile p, int total) { p.baseTotalBytes = total; return p; }
BroadcastProfile withLayers(BroadcastProfile p, std::initializer_list<int> bytes) {
    p.layerCount = (int)bytes.size();
    int i = 0;
    for (int b : bytes) p.layerBytes[i++] = b;
    return p;
}
BroadcastProfile withNeed(BroadcastProfile p, int kbps, int base, int full) {
    p.netKbps = kbps; p.baseThresholdDb = base; p.fullThresholdDb = full;
    return p;
}
// Narrow mono audio profile: one slot, three QPSK levels, layer sizes from the level capacities (see ProfileId::Audio1x12).
BroadcastProfile narrowAudio(ProfileId id, const char* name, int K, LevelSpec a, LevelSpec b, LevelSpec c, int bandLimit, int h0, int h1, int h2) {
    BroadcastProfile p = make(id, name, K, 1, 3, a, b, c, 3, kaalm::Profile::Std, 24000);
    p.autoLayers = true; p.bandLimit = bandLimit;
    p.layerHiBand[0] = h0; p.layerHiBand[1] = h1; p.layerHiBand[2] = h2;
    return p;
}
// ---- the width variants -----------------------------------------------------------------------------------------------
// Measured thresholds (receiver-reported SNR, AWGN / moderate fading) per width variant id, filled from tests/kaalm/test_kaalm_widths.cpp
// (KAALM_WIDTHS=1 prints the table). {id, base, full, fading}
struct Measured { int id, base, full, fading; };
const Measured kMeasured[] = {
#include "profile_measured.inc"
};

struct RateSpec {
    int kbps;
    bool stereo;
    int sampleInternal;          // codec internal rate
    kaalm::Profile codec;
    std::initializer_list<int> layers;   // bytes per 40 ms; empty = the codec's own table
    int hi0 = 0, hi1 = 0;                // top band of the first and second layer (0 = the codec's own)
    int bandLimit = 0;
    bool longBlocks = false;
    int baseTotalBytes = 0;              // > 0 (and no layers): the codec's layered table, 28 B base layer + this many bytes per 40 ms in all
};
// Layer sizes and bands were chosen by scoring decoded music against the original, left and right separately (2026-12-10). A width variant
// carries all its layers in one code level, so they are lost or received together: a mono rate uses a single layer (splitting it only costs
// bytes), a stereo rate two (the second carries the stereo part). The very low rates run the codec on a narrow band: spread over the whole
// spectrum their few bytes turn music into noise.
const RateSpec kRates[kNumWidthRates] = {
    {72, true, 32000, kaalm::Profile::Hi, {240, 120}, 44, 48},
    {32, true, 32000, kaalm::Profile::Std, {120, 40}, 32, 44, 0, true},
    {24, true, 32000, kaalm::Profile::Std, {100, 20}, 40, 44, 0, true},   // chosen by ear (a 24 kHz internal rate sounded muffled)
    {16, true, 32000, kaalm::Profile::Std, {64, 16}, 20, 24, 0, true},   // chosen by ear; the codec has its own tuning for this
    {8, false, 24000, kaalm::Profile::Std, {40}, 16, 0, 0, true},
    {4, false, 8000, kaalm::Profile::Std, {20}, 16, 0, 0, true},
    {2, false, 6000, kaalm::Profile::Std, {10}, 10, 0, 0, true},
    {1, false, 24000, kaalm::Profile::Std, {5}, 4, 0, 16},
    {128, true, 48000, kaalm::Profile::Hi, {400, 240}, 44, 48},
    {192, true, 48000, kaalm::Profile::Hi, {640, 320}, 44, 48},
    {256, true, 48000, kaalm::Profile::Hi, {853, 427}, 44, 48},
};

struct LevelCap { int Z = 0, codewords = 0; size_t infoBytes = 0; };
LevelCap levelCap(size_t cells, int axisBits, int kb, CodeFamily family) {
    LevelCap c;
    const size_t bits = cells * 2 * (size_t)axisBits;
    const size_t most = (size_t)maxCodewordBits(family);
    c.codewords = (int)((bits + most - 1) / most);
    c.Z = (int)(bits / (24 * (size_t)c.codewords));
    c.infoBytes = (size_t)c.codewords * (size_t)kb * (size_t)c.Z / 8;
    return c;
}

// Calibration of the planner's cost to the receiver-reported SNR (AWGN): fitted to the measured thresholds (tests/kaalm/test_kaalm_widths.cpp,
// KAALM_WIDTHS=1; docs/KAAL-PROFILES.md): reported dB = cost + kFitOffset + kFit64Qam (64-QAM labels, one level, lose more).
constexpr double kFitOffset = 3.4, kFit64Qam = 0.0;
// What is left over per rate and variant {strong, weak} after the common fit (measured minus planned, dB; the codeword length and the codec
// layer split change the real threshold of the same code by a few dB between rates): re-fitted by KAALM_WIDTHS=1 runs until the measured
// threshold of every row is within 1 dB of its target.
constexpr double kTrimDb[kNumWidthRates][2] = {
    {0, 3.6}, {0, 0}, {0, 0}, {0, 1.5}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0},
};
constexpr int kMinCarriers = 16;   // narrowest channel the OFDM grid (pilots, preamble, sync) supports
constexpr int kMaxSearchCarriers = 65535;   // safety bound of the width search (1.5 MHz: the cell carrier index is 16 bit): every row meets its target far below it
constexpr uint32_t kStrongSeed = 0x4b414153u;   // pilot and preamble seed of the strong code family ("KAAS"); the first family has OfdmConfig's own. Part of the signal format.
constexpr double kPlanSlackDb = 0.5;   // the planner estimate may exceed the target by this much (the next code rate step is about 1.2 dB)

// The lowest-SNR single level code that carries the control block and every audio layer of one slot: the smallest code rate (hence the
// smallest SNR for the width) that still fits, over QPSK, 16 and 64-QAM labels; a higher order costs a little (BICM loss). Returns the
// planner's cost in dB (the estimate of the SNR the code needs), NAN when no code fits.
double planLevels(BroadcastProfile& p) {
    // The cells of the slot with the fewest: slotOfCells gives every slot one cell of each full run of slots cells, the last partial run only
    // to some, so it is the floor of the share. (Not built here: for the widest channels it is megabytes, 49 times, and the freed heap stays dirty.)
    const size_t dataCells = OfdmLayout::countDataCells(ofdmConfigFor(p));
    const size_t cells = p.slots <= 1 ? dataCells : dataCells / (size_t)p.slots;
    const ProfileInfo pi = profileInfo(codecConfigFor(p, 2));
    size_t need = kControlBytes + (size_t)p.pictureRecordsPerSlot() * kPictureRecordBytes;
    for (int i = 0; i < p.audioLayers; i++) need += (size_t)pi.layerBytes[i] * (size_t)p.groupsPerSuperframe();
    double best = 1e9;
    p.numLevels = 1;
    for (int a = 1; a <= 3; a++)
        for (int kb = 1; kb <= 21; kb++) {   // 22 has no valid code (LdpcLong)
            const LevelCap c = levelCap(cells, a, kb, p.family);
            if (c.infoBytes < need) continue;
            const double eta = 2.0 * a * kb / 24.0;
            const double cost = 10.0 * std::log10(std::pow(2.0, eta) - 1.0) + 0.6 * (a - 1) + (kb > 17 ? 0.4 * (kb - 17) : 0.0);
            if (cost < best) { best = cost; p.levels[0] = {a, kb}; }
            break;
        }
    return best > 1e8 ? NAN : best;
}

const Measured* findMeasured(int id) {
    for (const Measured& m : kMeasured) if (m.id == id) return &m;
    return nullptr;
}

// Everything of a width variant except the level code, for `carriers` carriers.
BroadcastProfile variantSkeleton(int stations, int ri, SignalVariant v, int carriers) {
    const RateSpec& r = kRates[ri];
    BroadcastProfile p;
    p.id = widthProfileId(stations, ri, v);
    p.variantProfile = true; p.variant = v; p.slots = stations; p.stereo = r.stereo;
    p.numCarriers = carriers;
    // From 32 kbit/s up, half the reference tones of the first format: 6 to 7 % narrower, and the power they took goes to the data, so the signal
    // needed is the same or a little less (measured in noise, slow fading and with a 1.5 ms echo). Twice as sparse again fails with echoes.
    if (r.kbps >= 32) p.pilotDx = 16;
    // 16 kbit/s and up use 1.2 s superframes, so a receiver locks in half the time; the slow rates keep 2.4 s, where the control block
    // sent twice as often would take too much of the channel
    p.cpLen = kShortCp;
    p.dataSymbols = r.kbps >= 16 ? kFastDataSymbols : kSlowDataSymbols;
    p.codec = r.codec; p.internalRate = r.sampleInternal; p.netKbps = r.kbps; p.baseTotalBytes = r.baseTotalBytes;
    p.layerHiBand[0] = r.hi0; p.layerHiBand[1] = r.hi1; p.bandLimit = r.bandLimit; p.longBlocks = r.longBlocks;
    p.sampleRate = variantSampleRate(p.numCarriers);
    if (r.layers.size()) {
        p.layerCount = (int)r.layers.size();
        int i = 0;
        for (int b : r.layers) p.layerBytes[i++] = b;
        p.audioLayers = p.layerCount;
    } else {
        p.audioLayers = profileInfo(codecConfigFor(p, 2)).numLayers;
    }
    return p;
}

BroadcastProfile makeVariant(int stations, int ri, SignalVariant v) {
    const RateSpec& r = kRates[ri];
    const int one = variantCarriers(ri, v);
    BroadcastProfile p = variantSkeleton(stations, ri, v, one * stations);
    static std::deque<std::string> text;   // stable storage for the names and reasons (table() builds once)
    char buf[96];
    if (stations > 1) std::snprintf(buf, sizeof buf, "%d x %d kbit/s, %s signal", stations, r.kbps, v == SignalVariant::Strong ? "strong" : "weak");
    else std::snprintf(buf, sizeof buf, "%d kbit/s, %s signal", r.kbps, v == SignalVariant::Strong ? "strong" : "weak");
    text.emplace_back(buf);
    p.name = text.back().c_str();
    if (std::isnan(planLevels(p))) throw std::runtime_error("kaalm: no code fits the width variant");
    // A station of an N station channel has the same width and code rate as a single station, so the thresholds of N > 1 that are not
    // measured themselves are taken from the single station row of the same rate and variant.
    const Measured* m = findMeasured((int)p.id);
    if (!m) m = findMeasured((int)widthProfileId(1, ri, v));
    if (m) { p.baseThresholdDb = m->base; p.fullThresholdDb = m->full; p.fadingDb = m->fading; }
    return p;
}

std::vector<BroadcastProfile> legacy();
const std::vector<BroadcastProfile>& table() {
    static const std::vector<BroadcastProfile> t = [] {
        std::vector<BroadcastProfile> v = legacy();
        for (int st = 1; st <= kMaxVariantStations; st++)
            for (const int ri : {kRate256, kRate192, kRate128, 0, 1, 2, 3, 4, 5, 6, 7}) {   // highest rate first
                if (st > maxStationsForRate(ri)) continue;
                for (int vv = 0; vv < 2; vv++) v.push_back(makeVariant(st, ri, (SignalVariant)vv));
            }
        return v;
    }();
    return t;
}
std::vector<BroadcastProfile> legacy() {
    return {
        withNeed(withBase28(make(ProfileId::Layered2x24, "2x24 layered", 800, 2, 3, {1, 12}, {1, 11}, {1, 18}, 3, kaalm::Profile::Std, 32000), 96), 24, 7, 18),
        withNeed(withLayers(make(ProfileId::Strong2x32, "2x22 clearer signal", 800, 2, 3, {1, 14}, {1, 13}, {1, 10}, 3, kaalm::Profile::Std, 32000), {39, 38, 29}), 22, 10, 16),
        withNeed(withLayers(make(ProfileId::Stereo1x72, "1x54 stereo", 800, 1, 2, {1, 12}, {2, 17}, {0, 0}, 6, kaalm::Profile::Hi, 32000), {40, 28, 36, 36, 66, 62}), 54, 8, 18),
        withNeed(withLayers(make(ProfileId::Narrow1x32, "1x22 at 10 kHz", 400, 1, 3, {1, 14}, {1, 13}, {1, 10}, 3, kaalm::Profile::Std, 32000), {39, 38, 29}), 22, 11, 15),
        withNeed(withLayers(make(ProfileId::Narrow1x16, "1x11 at 5 kHz", 200, 1, 3, {1, 14}, {1, 13}, {1, 10}, 3, kaalm::Profile::Std, 24000), {19, 19, 14}), 11, 11, 15),
        make(ProfileId::Ssb1x6, "1x6.5 at 2.7 kHz", 96, 1, 3, {1, 12}, {1, 14}, {1, 19}, 0, kaalm::Profile::Std, 24000),
        narrowAudio(ProfileId::Audio1x12, "1x12 audio at 4 kHz", 170, {1, 8}, {1, 14}, {1, 19}, 22, 14, 18, 22),
        narrowAudio(ProfileId::Audio1x8, "1x8 audio at 2.7 kHz", 115, {1, 10}, {1, 14}, {1, 19}, 20, 12, 16, 20),
        narrowAudio(ProfileId::Audio1x6, "1x6 audio at 2 kHz", 85, {1, 12}, {1, 16}, {1, 20}, 16, 10, 13, 16),
        narrowAudio(ProfileId::Audio1x4, "1x4 audio at 1.5 kHz", 64, {1, 10}, {1, 17}, {1, 20}, 14, 8, 11, 14),
        narrowAudio(ProfileId::Audio1x2, "1x2 audio at 1 kHz", 43, {1, 12}, {1, 17}, {1, 20}, 12, 8, 10, 12),
    };
}
}  // namespace

namespace {
struct RateDef {
    LevelSpec lv[3];
    int bandLimit, hi[3], internalRate;
};
RateDef rateDef(StationRate r) {
    switch (r) {
        case StationRate::K1: case StationRate::K2: return {{{1, 12}, {1, 17}, {1, 20}}, 12, {8, 10, 12}, 24000};
        case StationRate::K4: return {{{1, 10}, {1, 17}, {1, 20}}, 14, {8, 11, 14}, 24000};
        case StationRate::K8: return {{{1, 8}, {1, 14}, {1, 19}}, 22, {14, 18, 22}, 24000};
        case StationRate::K16: return {{{1, 17}, {1, 19}, {1, 21}}, 0, {12, 24, 40}, 24000};
        default: return {{{1, 16}, {1, 19}, {1, 21}}, 0, {12, 24, 40}, 32000};
    }
}
const int kWidths[] = {32, 43, 64, 85, 115, 170, 200, 400, 800};   // 48 kHz passband audio holds at most K = 1010 (23.6 kHz): wider channels need a higher sample rate   // numerology widths (carriers at 23.4375 Hz)

BroadcastProfile runtimeProfile(int stations, StationRate r, int K, const char* name) {
    const RateDef d = rateDef(r);
    BroadcastProfile p = make(multiSlotId(stations, r), name, K, stations, 3, d.lv[0], d.lv[1], d.lv[2], 3, kaalm::Profile::Std, d.internalRate);
    p.autoLayers = true;
    p.bandLimit = d.bandLimit;
    for (int i = 0; i < 3; i++) p.layerHiBand[i] = d.hi[i];
    p.netKbps = stationRateKbps(r);
    return p;
}
size_t minSlotBytes(const BroadcastProfile& p) {
    const ProfileBudget b = computeBudget(p);
    size_t m = SIZE_MAX;
    for (const auto& s : b.slots) m = std::min(m, s.infoBytes);
    return m;
}
}  // namespace

bool multiSlotProfile(int stations, StationRate r, BroadcastProfile& out, std::string* err) {
    auto fail = [&](const std::string& m) { if (err) *err = m; return false; };
    if (stations < 1 || stations > kMaxStations) return fail("kaalm: stations must be 1.." + std::to_string(kMaxStations));
    if ((int)r < 0 || (int)r >= kNumStationRates) return fail("kaalm: unknown station rate");
    const int kbps = stationRateKbps(r);
    if (r == StationRate::K72) {   // the stereo 64-QAM profile, one station
        if (stations != 1) return fail("kaalm: 54 kbit/s stereo is for one station per channel");
        out = profileById(ProfileId::Stereo1x72);
        out.id = multiSlotId(1, r);
        return true;
    }
    const size_t need = (size_t)kbps * 300 + kCompactControlBytes;   // net bytes per 2.4 s superframe plus the control block
    for (int K : kWidths) {
        if (K * 48000.0 / 2048 > kMaxChannelHz) break;
        BroadcastProfile p = runtimeProfile(stations, r, K, "");
        if (minSlotBytes(p) < need) continue;
        const kaalm::Config cc = codecConfigFor(p, 1);
        bool ok = true;
        for (int l = 0; l < 3; l++) ok = ok && cc.layerBytesOverride[l] >= 3;
        if (!ok) continue;
        out = p;
        return true;
    }
    return fail("too many stations for this rate: " + std::to_string(stations) + " x " + std::to_string(kbps) + " kbit/s does not fit " + std::to_string((int)kMaxChannelHz / 1000) + " kHz");
}

int multiSlotMaxStations(StationRate r) {
    int n = 0;
    BroadcastProfile p;
    while (n < kMaxStations && multiSlotProfile(n + 1, r, p)) n++;
    return n;
}

double plannedThresholdDb(int rateIndex, SignalVariant v, int stations, int carriers, LevelSpec* picked) {
    BroadcastProfile p = variantSkeleton(stations, rateIndex, v, carriers);
    const double c = planLevels(p);
    if (picked) *picked = p.levels[0];
    return std::isnan(c) ? c : c + kFitOffset + (p.levels[0].axisBits == 3 ? kFit64Qam : 0.0) + kTrimDb[rateIndex][(int)v];
}

int variantCarriers(int rateIndex, SignalVariant v) {
    static std::mutex mu;
    static int cache[kNumWidthRates][2] = {};
    std::lock_guard<std::mutex> lk(mu);
    int& k = cache[rateIndex][(int)v];
    if (k) return k;
    const double target = v == SignalVariant::Strong ? kStrongTargetDb : kWeakTargetDb;
    for (int c = kMinCarriers; c <= kMaxSearchCarriers; c++) {
        const double t = plannedThresholdDb(rateIndex, v, 1, c);
        if (!std::isnan(t) && t <= target + kPlanSlackDb) return k = c;
    }
    throw std::runtime_error("kaalm: no width meets the target SNR");
}

int variantSampleRate(int carriers) {
    const double edge = (13 + carriers) * 23.4375;
    if (edge < 20000) return 48000;
    if (edge < 46000) return 96000;
    int fs = 192000;
    while (edge >= 0.48 * fs) fs *= 2;
    return fs;
}

const BroadcastProfile& profileById(ProfileId id) {
    if (isMultiSlotId(id)) {
        static std::mutex mu;
        static std::map<int, std::unique_ptr<std::pair<std::string, BroadcastProfile>>> cache;
        std::lock_guard<std::mutex> lk(mu);
        auto& e = cache[(int)id];
        if (!e) {
            BroadcastProfile p;
            std::string err;
            if (!multiSlotProfile(multiSlotStations(id), multiSlotRate(id), p, &err)) { cache.erase((int)id); throw std::invalid_argument(err); }
            e.reset(new std::pair<std::string, BroadcastProfile>());
            char nm[64];
            std::snprintf(nm, sizeof nm, "%dx%d", multiSlotStations(id), stationRateKbps(multiSlotRate(id)));
            e->first = nm;
            e->second = p;
            e->second.name = e->first.c_str();
        }
        return e->second;
    }
    for (const auto& p : table()) if (p.id == id) return p;
    throw std::invalid_argument("kaalm: unknown profile");
}
const std::vector<ProfileId>& allProfiles() {
    static const std::vector<ProfileId> v = [] { std::vector<ProfileId> r; for (const auto& p : table()) r.push_back(p.id); return r; }();
    return v;
}

const std::vector<ProfileId>& profileList(int stations) {
    static const std::vector<std::vector<ProfileId>> lists = [] {
        std::vector<std::vector<ProfileId>> l((size_t)kMaxVariantStations + 1);
        for (const auto& p : table()) if (p.variantProfile) l[(size_t)p.slots].push_back(p.id);
        return l;
    }();
    return lists[(size_t)std::min(std::max(stations, 1), kMaxVariantStations)];
}

void requireAvailable(const BroadcastProfile& p) {   // every profile of the table is available (no width cap)
    if (!p.available) throw std::invalid_argument(std::string("kaalm: profile not available: ") + p.unavailableReason);
}

ProfileId migrateProfileId(int oldId) {
    switch (oldId) {
        case 0: return widthProfileId(2, 2, SignalVariant::Weak);     // 2 x 24 layered -> 2 x 24 weak signal
        case 1: return widthProfileId(2, 2, SignalVariant::Strong);   // 2 x 22 clearer signal -> 2 x 24 strong signal
        case 2: return widthProfileId(1, 0, SignalVariant::Strong);   // stereo 54 -> 72 strong
        case 3: return widthProfileId(1, 2, SignalVariant::Weak);     // 1 x 22 at 10 kHz -> 24 weak
        case 4: return widthProfileId(1, 3, SignalVariant::Weak);     // 1 x 11 at 5 kHz -> 16 weak
        default: return (ProfileId)oldId;
    }
}

namespace {
// Carriers of the strong family's signals, {strong, weak} signal by number of stations: the fewest that carry the payload of the first family's row (control
// block, pictureRecordsPerSlot() pictures, audio of every station) with the same bits per cell and code rate. Part of the signal format.
constexpr int kStrongDx = 32;   // a pilot on every 32nd carrier of a symbol, moved by 8 from symbol to symbol: every 8th carrier has some, and both edges always
struct SparseRow { int kbps, carriers[2][kMaxVariantStations]; };
constexpr SparseRow kSparse[] = {
    {72, {{817, 1632, 2447, 3262, 4077}, {2447, 4892, 7337, 9782, 12227}}},
    {32, {{386, 769, 1153, 1537, 1920, 2304, 2687, 3071}, {742, 1483, 2222, 2963, 3702, 4443, 5182, 5923}}},
    {24, {{283, 564, 845, 1125, 1406, 1687, 1968, 2248}, {544, 1085, 1627, 2168, 2709, 3251, 3792, 4334}}},
    {16, {{197, 391, 585, 780, 974, 1168, 1363, 1557}, {440, 878, 1316, 1754, 2191, 2629, 3067, 3505}}},
    {8, {{98, 193, 289, 384, 480, 575, 671, 767}, {187, 371, 555, 740, 924, 1108, 1293, 1477}}},
    {4, {{47, 93, 137, 183, 228, 273, 318, 363}, {89, 176, 263, 350, 437, 524, 611, 698}}},
    {2, {{26, 50, 78, 103, 129, 154, 179, 205}, {48, 94, 140, 186, 232, 278, 324, 370}}},
    {1, {{16, 30, 45, 59, 77, 92, 107, 122}, {28, 54, 79, 105, 131, 156, 196, 223}}},
    {128, {{1421, 2839, 4257, 5675, 7093}, {2736, 5470, 8204, 10937, 13671}}},
    {192, {{2108, 4214, 6320, 8425}, {4068, 8134, 12200, 16266}}},
    {256, {{2796, 5589, 8382, 11175}, {5395, 10788, 16180, 21573}}}};
}  // namespace

BroadcastProfile profileWithFamily(ProfileId id, CodeFamily family) {
    BroadcastProfile p = profileById(id);
    if (!familyAvailable(p, family)) throw std::invalid_argument(std::string("kaalm: no strong code for the rates of ") + p.name);
    p.family = family;
    // The levels and the bit order are made for the code rate 18/24. At 16/24 (5 and more stations of 1 kbit/s) they gain nothing, and they cost the
    // first layer of the layered profiles 0.6 to 0.9 dB: those keep the square grid.
    p.shaped64 = family == CodeFamily::Strong && p.numLevels == 1 && p.levels[0].axisBits == 3 && p.levels[0].kb >= 17;
    if (family == CodeFamily::Strong && p.variantProfile)
        for (const SparseRow& r : kSparse) {
            if (r.kbps != p.netKbps) continue;
            const int k = r.carriers[(int)p.variant][p.slots - 1];
            p.firstCarrier += (p.numCarriers - k) / 2;
            p.numCarriers = k;   // the sample rate stays the first family's: a receiver looks for both in one input
            p.pilotDx = kStrongDx;
        }
    return p;
}

namespace {
constexpr uint32_t kLevelSeed = 0x4b414130u;   // "KAA0" + the level: pilots and outer preamble carriers of the new levels. Part of the signal format.
// Widths, codes, preamble words and the length of the core are part of the signal format. word -1: the strong family's own row. Empty rows: no such level.
struct LevelRow { ProtectionLevel level; const char* name; const char* text; LevelSpec code; int carriers, word; double cnDb; };
struct RateLevels { int kbps, core; LevelRow rows[6]; };
constexpr RateLevels kLevels[] = {
    {32, 177, {
        {ProtectionLevel::ExtraStrong, "extra strong", "32 kbit/s, extra strong signal", {3, 20}, 348, 1, 17.4},
        {ProtectionLevel::Strong, "strong", "", {3, 18}, 386, -1, 15.6},
        {ProtectionLevel::StrongRings, "strong, rings", "32 kbit/s, strong signal, rings", {3, 18}, 386, 7, 15.4},
        {ProtectionLevel::Medium, "medium", "32 kbit/s, medium signal", {2, 18}, 578, 2, 10.6},
        {ProtectionLevel::Weak, "weak", "", {2, 14}, 742, -1, 7.9}}},   // extra weak would be about 1600 carriers, 37.5 kHz: over kMaxChannelHz. Its word 3 stays reserved
    {16, 177, {
        {ProtectionLevel::ExtraStrong, "extra strong", "16 kbit/s, extra strong signal", {3, 20}, 177, 1, 17.4},
        {ProtectionLevel::Strong, "strong", "", {3, 18}, 197, -1, 15.5},
        {ProtectionLevel::StrongRings, "strong, rings", "16 kbit/s, strong signal, rings", {3, 18}, 197, 7, 15.4},
        {ProtectionLevel::Medium, "medium", "16 kbit/s, medium signal", {2, 18}, 294, 2, 10.5},
        {ProtectionLevel::Weak, "weak", "", {2, 12}, 440, -1, 6.6},
        {ProtectionLevel::ExtraWeak, "extra weak", "16 kbit/s, extra weak signal", {1, 13}, 811, 3, 1.7}}},
    {8, 81, {
        {ProtectionLevel::ExtraStrong, "extra strong", "8 kbit/s, extra strong signal", {3, 20}, 88, 1, 17.4},
        {ProtectionLevel::Strong, "strong", "", {3, 18}, 98, -1, 15.5},
        {ProtectionLevel::StrongRings, "strong, rings", "8 kbit/s, strong signal, rings", {3, 18}, 98, 7, 15.4},
        {ProtectionLevel::Medium, "medium", "8 kbit/s, medium signal", {2, 18}, 146, 2, 10.6},
        {ProtectionLevel::Weak, "weak", "", {2, 14}, 187, -1, 7.8},
        {ProtectionLevel::ExtraWeak, "extra weak", "8 kbit/s, extra weak signal", {1, 13}, 400, 3, 1.7}}},
    {4, 33, {
        {ProtectionLevel::ExtraStrong, "extra strong", "4 kbit/s, extra strong signal", {3, 20}, 43, 1, 17.5},
        {ProtectionLevel::Strong, "strong", "", {3, 18}, 47, -1, 15.7},
        {ProtectionLevel::StrongRings, "strong, rings", "4 kbit/s, strong signal, rings", {3, 18}, 47, 7, 15.5},
        {ProtectionLevel::Medium, "medium", "4 kbit/s, medium signal", {2, 18}, 70, 2, 10.6},
        {ProtectionLevel::Weak, "weak", "", {2, 14}, 89, -1, 7.9},
        {ProtectionLevel::ExtraWeak, "extra weak", "4 kbit/s, extra weak signal", {1, 13}, 189, 3, 1.7}}},
};
const RateLevels* levelsOf(const BroadcastProfile& p) {
    if (p.variantProfile && p.slots == 1) for (const RateLevels& r : kLevels) if (r.kbps == p.netKbps) return &r;
    return nullptr;
}
ProfileId rowId(int kbps, SignalVariant v) { return widthProfileId(1, (int)(std::find(std::begin(kWidthRates), std::end(kWidthRates), kbps) - std::begin(kWidthRates)), v); }   // one station
}  // namespace

std::vector<LevelInfo> protectionLevels(ProfileId id) {
    std::vector<LevelInfo> out;
    if (const RateLevels* rl = levelsOf(profileById(id)))
        for (const LevelRow& r : rl->rows) {
            if (r.level == ProtectionLevel::Standard) continue;
            const BroadcastProfile p = profileWithLevel(id, r.level);
            out.push_back({r.level, r.name, p.widthHz(), r.cnDb, p.sampleRate, p.sampleRate == 48000});
        }
    return out;
}

std::vector<LevelInfo> backupLevels(ProfileId id) {
    std::vector<LevelInfo> out;
    if (const RateLevels* rl = levelsOf(profileById(id)))
        for (const M2Profile& m : m2Profiles()) {
            if (m.kbps != rl->kbps) continue;
            const BroadcastProfile p = m2BroadcastProfile(m);
            out.push_back({m.level, m.level == ProtectionLevel::StrongBackup ? "strong" : m.level == ProtectionLevel::MediumBackup ? "medium" : "weak", p.widthHz(), m.fullNeedDb, p.sampleRate, p.sampleRate == 48000});
        }
    return out;
}

namespace {
constexpr int kPoolWord = 4;   // the pool's word in the preamble (its sequences are its own: the seed has the rate and the number of services)
bool poolRow(const BroadcastProfile& own) { return own.variantProfile && own.variant == SignalVariant::Strong && own.netKbps == 72 && own.slots >= 2 && own.slots <= kMaxHighRateStations; }
// The narrowest width (carriers) of the strong row's code whose shared audio space holds the pool and its sizes. Part of the signal format.
int poolCarriers(const BroadcastProfile& strong) {
    static std::mutex mu;
    static std::map<int, int> made;
    std::lock_guard<std::mutex> lk(mu);
    if (const auto it = made.find(strong.slots); it != made.end()) return it->second;
    const size_t packets = (size_t)strong.groupsPerSuperframe() * 1920  / 65280;   // KAVA packets (1.36 s)
    const size_t need = poolHeaderBytes(strong.slots, (int)packets) + packets * (size_t)(kPoolShare * strong.slots * 12240);
    int k = strong.numCarriers;
    for (int c = strong.numCarriers; c >= kMinCarriers; c--) {
        BroadcastProfile q = strong;
        q.numCarriers = c;
        size_t have = 0;
        for (const SlotBudget& b : computeBudget(q).slots) have += sharedAudioBytes(q, b);
        if (have < need) break;
        k = c;
    }
    return made[strong.slots] = k;
}
}  // namespace

BroadcastProfile profileWithLevel(ProfileId id, ProtectionLevel level) {
    if (level == ProtectionLevel::Standard) return profileWithFamily(id, CodeFamily::Strong);
    if (level == ProtectionLevel::StrongPool && poolRow(profileById(id))) {
        BroadcastProfile p = profileWithFamily(widthProfileId(profileById(id).slots, 0, SignalVariant::Strong), CodeFamily::Strong);
        const int k = poolCarriers(p);
        p.firstCarrier += (p.numCarriers - k) / 2;   // around the same centre
        p.numCarriers = k;
        p.level = level;
        p.preambleWord = kPoolWord;
        p.coreCarriers = 177;
        static std::deque<std::string> names;
        static std::mutex mu;
        std::lock_guard<std::mutex> lk(mu);
        names.push_back(std::to_string(p.slots) + " x 72 kbit/s, strong signal, shared");
        p.name = names.back().c_str();
        p.baseThresholdDb = p.fullThresholdDb = p.fadingDb = 0;
        return p;
    }
    const RateLevels* rl = levelsOf(profileById(id));
    if (rl && isBackupLevel(level))
        for (const M2Profile& m : m2Profiles()) if (m.kbps == rl->kbps && m.level == level) return m2BroadcastProfile(m);
    if (rl)
        for (const LevelRow& r : rl->rows) {
            if (r.level != level) continue;
            BroadcastProfile p = profileWithFamily(rowId(rl->kbps, level == ProtectionLevel::Weak ? SignalVariant::Weak : SignalVariant::Strong), CodeFamily::Strong);
            p.level = level;
            if (r.word < 0) return p;
            p.name = r.text;
            p.levels[0] = r.code;
            p.numCarriers = r.carriers;
            p.firstCarrier = 13;
            p.sampleRate = variantSampleRate(r.carriers);
            p.pilotDx = kStrongDx;
            p.rings64 = r.level == ProtectionLevel::StrongRings;
            p.shaped64 = r.code.axisBits == 3 && r.code.kb >= 17 && !p.rings64;
            p.preambleWord = r.word;
            p.coreCarriers = rl->core;
            p.baseThresholdDb = p.fullThresholdDb = p.fadingDb = 0;   // those of another row
            return p;
        }
    throw std::invalid_argument(std::string("kaalm: no such protection level for ") + profileById(id).name);
}


std::vector<LevelInfo> poolLevels(ProfileId id) {
    // a fixed answer for each id, and the width search asks again for every width it tries: worked out once
    static std::mutex mu;
    static std::map<ProfileId, std::vector<LevelInfo>> done;
    {
        std::lock_guard<std::mutex> lk(mu);
        const auto it = done.find(id);
        if (it != done.end()) return it->second;
    }
    std::vector<LevelInfo> r;
    const BroadcastProfile& own = profileById(id);
    if (poolRow(own)) {
        const BroadcastProfile p = profileWithLevel(id, ProtectionLevel::StrongPool);
        r = {{ProtectionLevel::StrongPool, "strong, shared", p.widthHz(), (double)profileWithFamily(widthProfileId(own.slots, 0, SignalVariant::Strong), CodeFamily::Strong).fullThresholdDb, p.sampleRate, p.sampleRate == 48000}};
    }
    std::lock_guard<std::mutex> lk(mu);
    return done.emplace(id, std::move(r)).first->second;
}

size_t poolBytes(const BroadcastProfile& p) { return p.level == ProtectionLevel::StrongPool ? (size_t)(kPoolShare * p.slots * 12240) : 0; }

bool familyAvailable(const BroadcastProfile& p, CodeFamily family) {
    if (family == CodeFamily::First) return true;
    for (int l = 0; l < p.numLevels; l++) if (p.levels[l].kb < kStrongMinKb || p.levels[l].kb > kStrongMaxKb) return false;
    return true;
}

OfdmConfig ofdmConfigFor(const BroadcastProfile& p) {
    OfdmConfig c;
    c.fs = p.sampleRate;
    c.fftSize = 2048 * (p.sampleRate / 48000);   // the rate is a power-of-two multiple of 48 kHz (2048 * 1.536 MHz would overflow an int)
    c.cpLen = p.cpLen * (p.sampleRate / 48000);
    c.numCarriers = p.numCarriers;
    if (p.family == CodeFamily::Strong) c.seed = kStrongSeed;   // the signal says its code family, and with it its width and pilot grid, by its pilots and preamble
    if (p.preambleWord >= 0) {
        c.seed = kLevelSeed + (uint32_t)p.level;
        c.preambleWord = p.preambleWord;
        c.coreCarriers = p.coreCarriers;
        if (p.netKbps != 16) {   // each bitrate has sequences of its own, so that a receiver of another one does not take its preamble for a newer format
            c.seed += (uint32_t)p.netKbps << 8;
            c.coreSeed += (uint32_t)p.netKbps << 8;
        }
        if (p.level == ProtectionLevel::StrongPool) {   // and each number of services
            c.seed += (uint32_t)p.slots << 16;
            c.coreSeed += (uint32_t)p.slots << 16;
        }
        if (isBackupLevel(p.level)) {
            const M2Profile& m = m2ProfileOf(p);
            c.seed = m.seed();
            c.robustCells = m.backupCells;
            c.robustBits = 2 * m.backup.axisBits;
        }
    }
    const double df = c.fs / c.fftSize;
    c.centerHz = (p.firstCarrier + 0.5 * p.numCarriers) * df;
    c.bitsPerCell = p.bitsPerCell();
    c.shaped64 = p.shaped64;
    c.rings64 = p.rings64;
    c.nSymbols = p.dataSymbols;
    c.pilotDx = p.pilotDx;
    c.pilotDy = p.pilotDy;
    c.contSpacing = 0;
    c.clipRatioDb = 6.5f;
    c.preambleBoost = 1.5f;   // +3.5 dB: the heartbeat line on a waterfall (more stops a wide signal locking beside a strong neighbour)
    c.stripes = false;   // 1.5: the two empty stripes of 1.2 to 1.4 now carry data, so the signal is a little narrower
    c.taperHead = c.cpLen * 3 / 16;   // 48 of the 64 samples before the receiver's window
    c.taperTail = c.cpLen * 5 / 8;    // 160 of the 192 samples after it
    // 1.9: data symbols join by an overlapped cross-fade across the start of each symbol, outside the receiver's window, and the outer constellation points
    // move outward to lower the peaks; QPSK and 16-QAM, which have the margin, are clipped 1 dB harder. The receiver needs no change.
    c.wolaLen = c.cpLen * 3 / 8;   // 96 of the 192 samples after the window (a longer one cost the 192 kbit/s service its clean-channel MER)
    c.wolaHead = c.cpLen / 8;      // 32 of the 64 before it
    c.aceIterations = 6;
    c.aceCap = 1.15f;   // a point moved far out along one axis crosses the decision border on a smaller turn: 2.0 cost phase noise tolerance for 0.1 dB of peak
    c.preambleAbsClip = true;
    if (c.bitsPerCell <= 4) { c.clipRatioDb = 5.5f; c.clipIterations = 4; }
    return c;
}

kaalm::Config codecConfigFor(const BroadcastProfile& p, int channels) {
    kaalm::Config c;
    c.profile = p.codec;
    c.channels = channels;
    c.internalRate = p.internalRate;
    c.ioRate = 48000;
    c.longBlocks = p.longBlocks;
    if (p.variantProfile) c.bandLimit = p.bandLimit;
    if (p.baseTotalBytes > 0) applyLayeredBase28(c, p.baseTotalBytes);
    if (p.layerCount > 0) {
        c.numLayersOverride = p.layerCount;
        for (int i = 0; i < p.layerCount; i++) { c.layerBytesOverride[i] = p.layerBytes[i]; c.layerHiBandOverride[i] = p.variantProfile && i < 3 ? p.layerHiBand[i] : 0; }
    }
    if (p.autoLayers) {
        // layer l sized to fill level l of the slot (layer 0 shares level 0 with the control block), whole bytes per 40 ms group
        const ProfileBudget b = computeBudget(p);
        const SlotBudget* sbp = &b.slots[0];   // many-station profiles: slots differ by a cell, the smallest sets the layer sizes
        for (const auto& s : b.slots) if (s.infoBytes < sbp->infoBytes) sbp = &s;
        const SlotBudget& sb = *sbp;
        c.channels = 1;
        c.bandLimit = p.bandLimit;
        c.numLayersOverride = p.audioLayers;
        for (int l = 0; l < p.audioLayers; l++) {
            const size_t cap = sb.levels[l].infoBytes - (l == 0 ? p.controlBytes() : 0);
            c.layerBytesOverride[l] = (int)(cap / (size_t)p.groupsPerSuperframe());
            c.layerHiBandOverride[l] = p.layerHiBand[l];
        }
    }
    return c;
}

std::vector<LevelPlan> levelPlans(const BroadcastProfile& p, size_t cells) {
    std::vector<LevelPlan> plans;
    int off = 0;
    for (int l = 0; l < p.numLevels; l++) {
        LevelPlan lp;
        lp.level = l;
        lp.axisBitOffset = off;
        lp.axisBits = p.levels[l].axisBits;
        lp.kb = p.levels[l].kb;
        off += lp.axisBits;
        lp.bitsAvail = cells * 2 * (size_t)lp.axisBits;
        const size_t most = (size_t)maxCodewordBits(p.family);
        lp.codewords = (int)((lp.bitsAvail + most - 1) / most);
        lp.Z = (int)(lp.bitsAvail / (24 * (size_t)lp.codewords));
        lp.n = 24 * lp.Z;
        lp.k = lp.kb * lp.Z;
        lp.fillerBits = lp.bitsAvail - (size_t)lp.codewords * lp.n;
        lp.infoBits = (size_t)lp.codewords * lp.k;
        lp.infoBytes = lp.infoBits / 8;
        plans.push_back(lp);
    }
    return plans;
}

ProfileBudget computeBudget(const BroadcastProfile& p) {
    const OfdmConfig oc = ofdmConfigFor(p);
    ProfileBudget b;
    b.dataCells = OfdmLayout::countDataCells(oc);   // what a layout built from oc counts, without building it (the width search asks for hundreds)
    b.pilotCells = (size_t)p.dataSymbols * p.numCarriers - b.dataCells;
    b.frameSamples = (size_t)(oc.nSymbols + 1) * (size_t)(oc.fftSize + oc.cpLen);
    const std::vector<uint8_t> so = slotOfCells(b.dataCells, p.slots);
    for (int s = 0; s < p.slots; s++) {
        SlotBudget sb;
        sb.slot = s;
        for (uint8_t v : so) sb.cells += (v == s);
        sb.levels = levelPlans(p, sb.cells);
        for (const LevelPlan& lp : sb.levels) sb.infoBytes += lp.infoBytes;
        sb.netKbps = sb.infoBytes * 8.0 / p.superframeSeconds() / 1000.0;
        b.slots.push_back(sb);
    }
    return b;
}

}  // namespace dect2::kaalm
