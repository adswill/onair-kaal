// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M broadcast profiles: channel width, OFDM grid, slot count, multilevel code layout and the exact bit budget.
//
// A superframe is 1 known preamble symbol + dataSymbols data symbols = 50 OFDM symbols = 2.4 s (exactly 60 codec groups of
// 40 ms), which is also the time interleaver depth (cells of a superframe are spread over all of its symbols). Every slot owns a
// fixed, balanced pseudo-random subset of the data cells. Inside a slot the bit levels of the QAM label (level 0 = sign bit of
// each axis, the most reliable) carry separate LDPC codeword sets ("multilevel coding"): a level covers `axisBits` consecutive
// bit levels of both axes (2 * axisBits bits per cell) and uses `kb` of the 24 information block columns (rate kb / 24).
// Codeword length per level is n = 24 Z with c codewords per superframe, chosen so n <= 3072 (12288 in the strong code family) and the level bits are filled
// up to fewer than 24 c bits of zero filler.
#pragma once
#include "dect2/kaalm/kava_codec.h"
#include "dect2/kaalm/ldpc_long.h"
#include "dect2/kaalm/ofdm.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dect2::kaalm {

enum class ProfileId : uint8_t {
    Layered2x24 = 0,   // default: two slots, three levels, 24 kbit/s audio per slot + pictures
    Strong2x32 = 1,    // two slots, 32 kbit/s audio per slot, strong signal only
    Stereo1x72 = 2,    // one slot, two levels, 54 kbit/s stereo
    Narrow1x32 = 3,    // one slot at 10 kHz, 32 kbit/s
    Narrow1x16 = 4,    // one slot at 5 kHz, 16 kbit/s
    Ssb1x6 = 5,        // 2.7 kHz SSB channel, 6.5 kbit/s of data (no KM1 audio fits)
    // Narrow mono audio ladder (speech-grade, low SNR friendly): three levels (QPSK, rates 1/2 .. 5/6 of the mother code), the
    // audio layer sizes follow the level capacities (audioLayers 3, base layer next to the control block in level 0), band limited.
    Audio1x12 = 6,     // 4 kHz channel
    Audio1x8 = 7,      // 2.7 kHz SSB voice channel
    Audio1x6 = 8,      // 2 kHz
    Audio1x4 = 9,      // 1.5 kHz
    Audio1x2 = 10,     // 1 kHz
};
constexpr int kNumProfiles = 11;
constexpr size_t kControlBytes = 86;          // control block of the music profiles
constexpr size_t kCompactControlBytes = 18;   // control block of the narrow audio ladder (framing.h)
constexpr int kMaxLevels = 3;
// A width variant has a 2.7 ms guard (cyclic prefix) instead of 5.3 ms: echoes on VHF are microseconds, and the shorter guard gives 6 % more data
// in the same width at the same SNR. The symbol counts make a superframe a whole number of 40 ms codec groups (30 x 2176 samples = 34 groups).
constexpr int kShortCp = 128;                 // cyclic prefix samples at 48 kHz
constexpr int kFastDataSymbols = 29;          // data symbols of a 1.36 s superframe
constexpr int kSlowDataSymbols = 59;          // data symbols of a 2.72 s superframe

// Width variants: every music rate in a STRONG signal (narrowest channel that works at kStrongTargetDb, full audio) and a WEAK signal
// OK (wider channel that works at kWeakTargetDb) variant, for 1..kMaxVariantStations stations sharing one channel. Net audio rates per
// station (kbit/s): 256 and 192 (up to 4 stations), 128 and 72 (up to 5 stations) 32 24 16 8 4 2 1. The single station width is derived by the planner from the target SNR
// (variantCarriers); N stations are N times as wide. There is no width cap: every row is available, the OFDM sample rate class
// (variantSampleRate) is the smallest of 48 / 96 / 192 / 384 / 768 / 1536 kHz (and doubling beyond) that holds the upper band edge.
// Ids: N = 1: 12 + rateIndex * 2 + variant (12..27); N >= 2: 28 + ((N - 2) * 7 + rateIndex - 1) * 2 + variant (28..125); 128 kbit/s: 126 + variant; 72 / 128 with 2..4 stations: 240..251, with 5 stations: 252..255; the ids 128..239
// are the runtime many-station profiles (multiSlotId).
enum class SignalVariant : uint8_t { Strong = 0, Weak = 1 };
constexpr int kNumWidthRates = 11;
constexpr int kWidthRates[kNumWidthRates] = {72, 32, 24, 16, 8, 4, 2, 1, 128, 192, 256};   // the index is part of the id: new rates go at the end
constexpr int kRate128 = 8;
constexpr int kRate192 = 9, kRate256 = 10;
constexpr bool isHighRate(int rateIndex) { return rateIndex == 0 || rateIndex >= kRate128; }
constexpr int kMaxTopRateStations = 4;      // 192 and 256 kbit/s signals carry up to this many services (ids 225..239 and 11)
constexpr int kMaxHighRateStations = 5;     // 72 and 128 kbit/s signals carry up to this many services (ids 240..255, see widthProfileId; no id is left for more)
constexpr int kMaxVariantStations = 8;
// The most services of one signal at this rate.
constexpr int maxStationsForRate(int rateIndex) { return rateIndex == kRate192 || rateIndex == kRate256 ? kMaxTopRateStations : isHighRate(rateIndex) ? kMaxHighRateStations : kMaxVariantStations; }
constexpr double kStrongTargetDb = 18.0;    // receiver-reported SNR a strong signal variant needs (full audio), as narrow as that allows
constexpr double kWeakTargetDb = 10.0;      // receiver-reported SNR a weak signal variant needs (wider)
constexpr ProfileId widthProfileId(int stations, int rateIndex, SignalVariant v) {
    if (rateIndex == kRate192 || rateIndex == kRate256) {   // the last sixteen free ids
        const int k = (rateIndex - kRate192) * 8 + (stations - 1) * 2 + (int)v;
        return (ProfileId)(k < 15 ? 225 + k : 11);
    }
    if (stations == 5 && (rateIndex == 0 || rateIndex == kRate128)) return (ProfileId)(252 + (rateIndex == kRate128 ? 2 : 0) + (int)v);
    if (stations > 1 && (rateIndex == 0 || rateIndex == kRate128))
        return (ProfileId)(240 + (rateIndex == kRate128 ? 6 : 0) + (stations - 2) * 2 + (int)v);
    return (ProfileId)(rateIndex == kRate128 ? 126 + (int)v : stations == 1 ? 12 + rateIndex * 2 + (int)v : 28 + ((stations - 2) * 7 + rateIndex - 1) * 2 + (int)v);
}
// Protection level of a strong family signal (docs/KAALM-LEVELS.md): how much signal it needs, from the narrowest (ExtraStrong) to the widest (ExtraWeak)
// with the same payload. A field next to the id, never part of it (every id value is taken): the signal says it by its preamble.
// Standard: what the id and the family say, as ever.
enum class ProtectionLevel : uint8_t { Standard = 0, ExtraStrong = 1, Strong = 2, Medium = 3, Weak = 4, ExtraWeak = 5,
    // KAAL-M2 (m2.h), one station: the same with a backup of the sound that needs 5 to 9 dB less. In backupLevels(), not in protectionLevels()
    StrongBackup = 6, MediumBackup = 7, WeakBackup = 8,
    // Strong with its 64 points on four rings (docs/KAALM-RINGS.md): the same width, a little less signal in plain noise
    StrongRings = 9,
    // 2 to 5 services of 72 kbit/s whose sound shares one pool of bytes, kPoolShare of their packets together (kava_music4_pool): split anew every
    // 1.36 s so that each gets what its music needs at the moment. The strong signal's code, narrower. Music version 4 only (poolLevels)
    StrongPool = 10 };
constexpr bool isBackupLevel(ProtectionLevel l) { return l >= ProtectionLevel::StrongBackup && l <= ProtectionLevel::WeakBackup; }
struct LevelSpec {
    int axisBits = 1;   // QAM label bit levels (per axis) carried by this level
    int kb = 12;        // information block columns of the 24-column LDPC (rate kb / 24)
};

// Planner: the SNR (receiver-reported, AWGN) the best single level code of rate index `rateIndex` needs at `stations` x `carriers`
// carriers (NAN when no code fits), and the carriers of a single station of the rate for a target SNR (smallest width that meets it).
double plannedThresholdDb(int rateIndex, SignalVariant v, int stations, int carriers, LevelSpec* picked = nullptr);
int variantCarriers(int rateIndex, SignalVariant v);
// OFDM sample rate class of a channel of `carriers` carriers (23.4375 Hz spacing, first carrier at 13): 48 kHz up to a 20 kHz upper band edge,
// 96 kHz up to 46 kHz, then 192 kHz, 384 kHz, 768 kHz, 1.536 MHz ... (doubling) while the upper edge stays below 0.48 of the rate.
int variantSampleRate(int carriers);

struct BroadcastProfile {
    ProfileId id = ProfileId::Layered2x24;
    CodeFamily family = CodeFamily::First;   // a flag next to the id, never part of it: a signal says which by its pilots (ofdmConfigFor)
    ProtectionLevel level = ProtectionLevel::Standard;   // set by profileWithLevel only
    int preambleWord = -1;                   // the level's code word in the preamble (OfdmConfig::preambleWord), -1 = a preamble of its own seed
    int coreCarriers = 177;                  // OfdmConfig::coreCarriers of a signal with such a word
    bool shaped64 = false;                   // 64-QAM with uneven levels and its own bit order: the strong family's 64-QAM with one code of rate 17/24 up (profileWithFamily)
    bool rings64 = false;                    // the 64 points on four rings (ofdm.h: ringMap) with their own bit order; shaped64 is false then
    const char* name = "";
    int numCarriers = 800;      // K at 23.4375 Hz spacing: 800 -> 18.75 kHz, 400, 200, 96
    int slots = 2;
    int numLevels = 3;
    LevelSpec levels[kMaxLevels];
    int audioLayers = 3;        // KM1 codec layers carried per slot (0 = no audio)
    kaalm::Profile codec = kaalm::Profile::Std;
    int baseTotalBytes = 0;     // > 0: layered table with a 28 B base layer and this many bytes per 40 ms in all layers (applyLayeredBase28)
    int layerCount = 0;         // > 0: the profile's own audio layer table (layerBytes per 40 ms each) instead of the codec's Std / Hi table
    int layerBytes[kMaxLayers] = {};
    bool autoLayers = false;    // layer sizes derive from the level capacities (narrow audio ladder, mono only)
    int bandLimit = 0;          // codec band limit (bands of 24 kHz internal rate; 0 = all)
    int layerHiBand[3] = {};    // with autoLayers, or a width variant: top band of each audio layer (0 = the codec's own)
    bool longBlocks = false;    // codec long transform: better for steady sounds, part of the stream format
    int internalRate = 32000;   // codec internal rate (32 kHz for 30 kHz channels, 24 kHz below)
    // Measured receive thresholds (AWGN, 8-bit tuner, 30 ppm, 1.2 kHz offset) in the SNR the receiver reports (about 3.5 dB below the
    // input SNR): the lowest at which the base layer / every layer decodes. 0 = not measured. fadingDb: extra dB a fading channel needs (0 = not measured).
    int baseThresholdDb = 0;
    int fullThresholdDb = 0;
    int fadingDb = 0;
    int netKbps = 0;            // the audio rate of the name (kbit/s per slot), 0 = data only
    // Width variants (ids >= 16): 0 for the legacy profiles
    int sampleRate = 48000;     // OFDM sample rate: 48 kHz up to 20 kHz channels, 96 kHz .. 1.536 MHz (and more) for wider ones (same 23.4375 Hz spacing and 48 ms symbols)
    bool variantProfile = false;
    bool available = true;      // always true now (kept for callers; there is no width cap any more)
    const char* unavailableReason = "";   // always empty
    SignalVariant variant = SignalVariant::Strong;
    bool stereo = true;         // the audio of a slot is stereo (rates of 16 kbit/s and up)
    int dataSymbols = 49;       // per superframe (the preamble symbol comes on top)
    int cpLen = 256;            // cyclic prefix samples at 48 kHz
    int pilotDx = 8, pilotDy = 4;
    int firstCarrier = 13;      // in 23.4375 Hz steps (305 Hz); the narrower strong family rows start higher, so both families share one centre
    int bitsPerCell() const { int m = 0; for (int i = 0; i < numLevels; i++) m += levels[i].axisBits; return 2 * m; }
    size_t controlBytes() const { return autoLayers ? kCompactControlBytes : kControlBytes; }
    // The checksum of the control block covers the whole superframe of its service (sealPiece), so that wrong sound is never played.
    bool sealed() const { return family == CodeFamily::Strong && numLevels == 1; }
    // Picture records (264 bytes) every station's superframe has room for, on top of the audio: about 10% more channel at 16 and 32 kbit/s.
    // Stations send different pieces, so more stations deliver a picture sooner. Below 8 kbit/s there is no room worth taking.
    // (It must not depend on the number of stations: the width of a station is planned for one and multiplied.)
    int pictureRecordsPerSlot() const { return !variantProfile || netKbps < 8 ? 0 : netKbps >= 32 ? 2 : 1; }
    int groupsPerSuperframe() const { return (dataSymbols + 1) * (2048 + cpLen) / 1920; }   // a codec group is 1920 samples (40 ms)
    double channelHz() const { return numCarriers * 48000.0 / 2048; }
    double widthHz() const { return channelHz(); }
    double superframeSeconds() const { return (dataSymbols + 1) * (double)(2048 + cpLen) / 48000; }
};

// Ids with bit 7 set are runtime many-station profiles (multiSlotId): built on demand, thrown for when the combination does not fit.
const BroadcastProfile& profileById(ProfileId id);
// Whether a code family has a code for every level of the profile (the strong one has none for the very lowest rates).
bool familyAvailable(const BroadcastProfile& p, CodeFamily family);
// profileById with the code family set. The strong family's width variants have a pilot on every 32nd carrier of a symbol and so fewer carriers for the same payload,
// around the same centre and at the same sample rate; always take a strong profile from here. Throws std::invalid_argument when the family is not available for it.
BroadcastProfile profileWithFamily(ProfileId id, CodeFamily family);
// The protection levels a signal of this id's rate and number of stations can be sent with, strongest signal first (empty: none but the id's own).
// For one station: 4, 8 and 16 kbit/s have all five, 32 kbit/s all but extra weak (38.6 kHz, wider than a channel may be); after Strong comes StrongRings.
struct LevelInfo {
    ProtectionLevel level = ProtectionLevel::Standard;
    const char* name = "";      // plain words: "extra strong", "strong", "strong, rings", "medium", "weak", "extra weak"
    double widthHz = 0;
    double neededCnDb = 0;      // C/N in the signal's own width at which half the superframes decode, in noise
    int sampleRate = 48000;     // of the sender's output, and the least a receiver needs
    bool realAudio = true;      // it fits a 48 kHz sound card (upper edge under 20 kHz); if not, send it as baseband only
};
std::vector<LevelInfo> protectionLevels(ProfileId id);
// The strong family's profile at a protection level. Standard: profileWithFamily(id, Strong). Strong and Weak are the strong family's own strong and weak signal
// rows (the same signal, whichever of the two ids was given); the other three are named by the strong signal id in the control block.
// Their lower band edge is where every signal of one station has it (305 Hz), so a narrow one stays low in a transmitter's audio band.
// Throws std::invalid_argument when the rate has no such level (those with a backup: backupLevels).
BroadcastProfile profileWithLevel(ProfileId id, ProtectionLevel level);
// The levels with a backup of the sound, as protectionLevels(); neededCnDb is that of the full sound. 16 kbit/s: strong, medium, weak; 32 kbit/s: strong.
std::vector<LevelInfo> backupLevels(ProfileId id);
// The shared pool (ProtectionLevel::StrongPool) of an id of 2 to 5 services at 72 kbit/s, strong signal: one level, else none.
constexpr double kPoolShare = 0.85;   // of the services' packets together: measured to sound as good as a packet of its own each
std::vector<LevelInfo> poolLevels(ProfileId id);
// Bytes of the pool for each 1.36 s (all services' packets of that time together at most); 0 when p is no pool signal.
size_t poolBytes(const BroadcastProfile& p);
// The pool's space in a superframe starts with the size of every packet in it (2 bytes, little endian; packet time first, then service).
inline size_t poolHeaderBytes(int services, int packets) { return 2 * (size_t)services * (size_t)packets; }
// Throws std::invalid_argument with the reason when the profile is not available (never for the profiles of the table; kept for callers).
void requireAvailable(const BroadcastProfile& p);
const std::vector<ProfileId>& allProfiles();

// ---- adjustable many-station profiles --------------------------------------------------------------------------------
// N stations (1..kMaxStations) share one channel, each at a net audio rate of 1, 2, 4, 8, 16, 32 or 54 kbit/s (the K72 entry, now 54 kbit/s: the stereo profile, N = 1 only).
// Every station is one slot (compact control block, mono audio sized by the level capacities; K72 is the 1x54 stereo profile). The
// occupied width is derived: the smallest numerology width in which every station's slot carries its rate plus the control block, at
// most kMaxChannelHz, so it grows with N and the rate. The profile byte of the control block is 0x80 | rate << 4 | (N - 1), so a
// receiver learns N and the rate from any slot's control block.
enum class StationRate : uint8_t { K1 = 0, K2 = 1, K4 = 2, K8 = 3, K16 = 4, K32 = 5, K72 = 6 };
constexpr int kMaxStations = 16;
constexpr double kMaxChannelHz = 30000.0;
constexpr int kNumStationRates = 7;
inline int stationRateKbps(StationRate r) { static const int v[7] = {1, 2, 4, 8, 16, 32, 54}; return v[(int)r % 7]; }
inline ProfileId multiSlotId(int stations, StationRate r) { return (ProfileId)(0x80 | ((int)r & 7) << 4 | ((stations - 1) & 15)); }
inline bool isMultiSlotId(ProfileId id) { return ((int)id & 0x80) != 0 && (int)id <= 224; }   // 225 up: width variants
inline int multiSlotStations(ProfileId id) { return ((int)id & 15) + 1; }
inline StationRate multiSlotRate(ProfileId id) { return (StationRate)(((int)id >> 4) & 7); }
// Audio engine of a rate. All of them are carried by the layered band-limited music codec today; KV4 (4 kbit/s) and the 1 / 2 kbit/s
// vocoder drop in here (generator and receiver ask codecEngineForRate only).
enum class CodecEngine : uint8_t { MusicTable, Kv4, Kv1 };
inline CodecEngine codecEngineForRate(StationRate r) { return r == StationRate::K4 ? CodecEngine::Kv4 : (r == StationRate::K1 || r == StationRate::K2) ? CodecEngine::Kv1 : CodecEngine::MusicTable; }
// Fills `out` and returns true; false (with the reason in *err) when N / the rate is out of range or the stations do not fit 30 kHz.
bool multiSlotProfile(int stations, StationRate r, BroadcastProfile& out, std::string* err = nullptr);
// Largest N that fits at a rate.
int multiSlotMaxStations(StationRate r);
// Profiles the user picks from (the width variants only), for 1..kMaxVariantStations stations: ordered by rate, strong signal before
// weak. Every row is available.
const std::vector<ProfileId>& profileList(int stations);
// Map an old (legacy) profile id to the nearest width variant (for saved settings); other ids come back unchanged.
ProfileId migrateProfileId(int oldId);
// OFDM grid of a profile: N = 2048 (23.4375 Hz), cyclic prefix 256, carriers 13.. (305 Hz first), pilots (8,4), band edges only
// as continual pilots, clip 6.5 dB. The code family sets the pilot and preamble seed: that is how a receiver tells the families apart.
OfdmConfig ofdmConfigFor(const BroadcastProfile& p);
// Codec configuration for one slot (channels 1 or 2).
kaalm::Config codecConfigFor(const BroadcastProfile& p, int channels);

// ---- exact bit budget ----------------------------------------------------------------------------------------------
struct LevelPlan {
    int level = 0;
    int axisBitOffset = 0;   // first label bit level (per axis)
    int axisBits = 1;
    int kb = 12;
    int Z = 0, n = 0, k = 0;
    int codewords = 0;
    size_t bitsAvail = 0;    // cells * 2 * axisBits
    size_t fillerBits = 0;   // bitsAvail - codewords * n
    size_t infoBits = 0;     // codewords * k
    size_t infoBytes = 0;    // infoBits / 8: the byte capacity the framing layer fills
};
struct SlotBudget {
    int slot = 0;
    size_t cells = 0;                // data cells owned by this slot per superframe
    std::vector<LevelPlan> levels;
    size_t infoBytes = 0;            // sum over levels
    double netKbps = 0;              // infoBytes * 8 / superframe seconds
};
struct ProfileBudget {
    size_t dataCells = 0;            // data cells per superframe (all slots)
    size_t pilotCells = 0;           // pilot cells in the data symbols
    size_t frameSamples = 0;         // samples per superframe at 48 kHz
    std::vector<SlotBudget> slots;
};
// How the levels of p (codes, constellation, family) fill this many cells.
std::vector<LevelPlan> levelPlans(const BroadcastProfile& p, size_t cells);
ProfileBudget computeBudget(const BroadcastProfile& p);

}  // namespace dect2::kaalm
