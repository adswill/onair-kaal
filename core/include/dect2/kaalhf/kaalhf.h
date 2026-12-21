// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// KAAL-HF: an HF data mode in one USB voice channel ("static hornets" look: buzzing specks, crackles, a "V" start).
//
// Speeds (net = payload bit/s of a long burst; buzz = sawtooth rate and range, see below):
//   Very weak  MFSK, 3 sliding tones per 50 ms speck   LDPC  8/24 (Z  96)              buzz  45 Hz 0.15..1.85    71 bit/s
//   Weak       QPSK cells, half the cells on           LDPC  6/24 (Z  96)              buzz  70 Hz 0.70..1.30   364 bit/s
//   Normal     16-QAM cells, 75 % on                   LDPC 12/24 (Z 256)              buzz 110 Hz 0.70..1.30  2277 bit/s
//   Fast       16-QAM cells, 90 % on                   LDPC 16/24 (Z 256)              buzz 150 Hz 0.70..1.30  3654 bit/s
//
// Air signal: 48 kHz complex baseband, band +300 .. +3000 Hz. Inside, everything is made at 4.8 kHz complex centred on 1600 Hz
// (internal frequency = air frequency - 1600 Hz) and interpolated x10.
//
// Burst = V (864 internal samples, 0.18 s) then the body, a run of 12.5 ms slots (60 samples: 12 cyclic prefix + 48 useful).
//   V: down sweep 2900 -> 400 Hz (288 samples), up sweep 400 -> 2900 Hz (288), tone 1650 Hz (288); amplitude 2 x body RMS.
//   Crackle slot: 26 zeros, 10-sample chirp 400 -> 3000 Hz at 2.5 x body RMS, 24 zeros. Body slot 0 is a crackle, then each next
//     one 8 .. 18 slots later (crackleSchedule()). Every other slot is a data slot; data slots are counted on their own (index d).
//   Buzz: every data slot sample is multiplied by a sawtooth lo + (hi - lo) * frac(rate * t), t = seconds since the V start.
//   Carriers: 24 at 500 + 100 k Hz (k = 0 .. 23); in a data slot, sample n (0..59) = sum X_k exp(j 2 pi f_k (n - 12) / 4800).
//
// Very weak (MFSK): a speck = 4 data slots (50 ms). Three tones at once, one per group g (carriers k = 3 i + g, i = 0 .. 7),
//   each 1/sqrt(3) amplitude: 4 bits b0..b3 -> i = ((b0 b1 b2) + rot) mod 8, rot from specRot(); b3 = 0 slides -90 -> +90 Hz
//   across the speck, b3 = 1 slides +90 -> -90 Hz. Phase continuous inside a speck; time of the slide counts data samples only.
//   Codeword bits: speck s, group g carries interleaved bits 12 s + 4 g .. +3. One 2304-bit codeword = 192 specks.
// Weak / Normal / Fast (OFDM cells): per data slot d and carrier k a cell is a pilot, data, or off.
//   Pilot: k even and (d + pilotOffset(k)) % 4 == 0, value sqrt(2) * pilotSign(k, d).
//   Data/off: a fixed on/off pattern per carrier (runs of 2..5 on, cellOn()); pilots win over it.
//   Data cells are filled slot by slot, carrier ascending; each codeword starts on a fresh slot (unused data cells of its last slot
//   are sent as off). Data cells use dect2::kaalm::qamMap (Gray, unit power).
//
// Frame (one per codeword): info bytes = [frame index][flags: bit 7 = last frame][payload][CRC-16/CCITT-FALSE over the rest, MSB
//   first]. The last frame's payload is the data, one 0x80 byte, then zeros (so the true length is known); if the data fills
//   the last frame exactly, an extra frame carries only the 0x80. Info bits (MSB first) are XORed with whiten(), LDPC encoded
//   (dect2::kaalm::LdpcLong(kb, Z, 1)), then codeword bit j is sent at position perm[j] (interleaver(), per speed).
#pragma once
#include <complex>
#include <memory>
#include <cstdint>
#include <optional>
#include <vector>

namespace dect2::kaalhf {

using cf = std::complex<float>;

enum class Speed { VeryWeak = 0, Weak = 1, Normal = 2, Fast = 3 };

constexpr double kFsAir = 48000.0;          // air sample rate
constexpr double kFs = 4800.0;               // internal sample rate
constexpr int kDecim = 10;
constexpr double kCentreHz = 1600.0;         // air frequency of internal 0 Hz
constexpr int kSlot = 60, kCp = 12, kUseful = 48, kCarriers = 24;
constexpr int kVPart = 288, kVLen = 3 * kVPart;
constexpr double kSweepLoHz = 400, kSweepHiHz = 2900, kToneHz = 1650;
constexpr double kSweepRate = (kSweepHiHz - kSweepLoHz) / 0.060;   // 41667 Hz/s
constexpr int kCrackleLead = 26, kCrackleLen = 10;
constexpr double kCrackleLoHz = 400, kCrackleHiHz = 3000;
constexpr float kVAmp = 2.0f, kCrackleAmp = 2.5f;

inline double carrierHz(int k) { return 500.0 + 100.0 * k; }         // air frequency

struct SpeedParams {
    const char* name;
    double buzzHz;
    float buzzLo, buzzHi;
    int bitsPerCell;        // 0 = MFSK (Very weak)
    int ldpcKb, ldpcZ;      // LdpcLong(kb, Z, 1): n = 24 Z, k = kb Z
    double onFraction;      // share of non-pilot cells that are on (OFDM speeds)
    uint32_t seed;
};
const SpeedParams& params(Speed s);
int frameInfoBytes(Speed s);                 // k / 8
int framePayloadBytes(Speed s);              // k / 8 - 4

// ---- shared pseudo-random structure (both ends compute the same) ----
// Body slot indices of crackles, ascending, all < nSlots.
std::vector<int> crackleSchedule(Speed s, int nSlots);
bool isCrackleSlot(Speed s, int slot);       // slow helper for tests
int pilotOffset(Speed s, int k);
float pilotSign(Speed s, int k, int d);
bool isPilot(Speed s, int k, int d);
bool cellOn(Speed s, int k, int d);          // on/off pattern (ignores pilots)
int specRot(Speed s, int speck, int g);
const std::vector<int>& interleaver(Speed s);   // size n
uint8_t whiten(int bitIndex);                   // 0/1, same for every frame
uint16_t crc16(const uint8_t* p, size_t n);

// The time-domain templates (internal rate, unit amplitude).
std::vector<cf> vDownSweep();
std::vector<cf> vUpSweep();
std::vector<cf> vTone();
std::vector<cf> crackleChirp();
float buzzGain(Speed s, double tSec);

// ---- rate conversion between air (48 kHz, real band 300..3000) and internal (4.8 kHz centred on 1600 Hz) ----
std::vector<cf> interpolateToAir(const std::vector<cf>& x4k8);
std::vector<cf> decimateFromAir(const cf* x48k, size_t n);

// ---- transmitter ----
class KaalHfModulator {
public:
    explicit KaalHfModulator(Speed s) : s_(s) {}
    // Frame info blocks (each frameInfoBytes long) for these bytes.
    std::vector<std::vector<uint8_t>> frames(const std::vector<uint8_t>& data) const;
    // One burst at the internal rate (body RMS 1 before the buzz).
    std::vector<cf> modulateInternal(const std::vector<uint8_t>& data) const;
    // One burst on the air: 48 kHz complex, band 300..3000 Hz, body RMS ~1.
    std::vector<cf> modulate(const std::vector<uint8_t>& data) const { return interpolateToAir(modulateInternal(data)); }
    // Body slots the burst uses (crackles included) and the codeword bits that go in.
    struct Layout { int bodySlots = 0, dataSlots = 0, codewords = 0; };
    Layout lastLayout() const { return lay_; }
private:
    Speed s_;
    mutable Layout lay_;
};

// ---- receiver front: start, speed, crackle tracking ----
struct VDetect {
    double startSample = 0;   // internal-rate sample index of the V start (fractional)
    double offsetHz = 0;      // carrier offset (received - sent): sweeps, refined by the tone
    double sweepOffsetHz = 0; // the sweeps' estimate alone
    float scoreDown = 0, scoreUp = 0, scoreTone = 0;
    float score() const { return scoreDown + scoreUp + scoreTone; }
};

struct CrackleResult {
    int slot = 0;            // body slot
    bool found = false;
    double errorSamples = 0; // measured position - nominal (internal samples)
    float score = 0;         // matched-filter score (noise ~1)
    float noisePower = 0;    // mean |x|^2 in the silences
};

class KaalHfSync {
public:
    float minScore = 40.f, minPart = 6.f;
    // First V whose down-sweep starts at or after internal sample `from`. x is at the internal rate (decimateFromAir).
    std::optional<VDetect> findStart(const std::vector<cf>& x, size_t from = 0) const;
    // Speed from the buzz: correlation of the received power with each speed's sawtooth (phase known from the V) over the first
    // `seconds` of the body, crackles of that speed left out. When the best two are within 0.03, it looks 4x as long (if the burst
    // lasts). Scores (correlation coefficients) out, may be null.
    Speed identifySpeed(const std::vector<cf>& x, const VDetect& v, float* scores = nullptr, double seconds = 1.6) const;
    // A burst found from its crackles alone (V missed, or tuned in mid-burst): the positions of the chirps in x[from, to) against
    // every speed's schedule. startSample is where the V would be (may be far before x), aligned to the crackles seen.
    struct Join { Speed speed = Speed::Weak; double startSample = 0; float score = 0; };
    float minJoin = 11.f;                        // score needed, in standard deviations of the noise
    float minJoinLead = 2.f;                     // and its lead over the next best speed or place
    // cache (optional): per-sample scores kept between calls; base = absolute index of x[0] (it may only grow).
    struct CrackleCache { std::vector<float> z; double base = 0; };
    std::optional<Join> findCrackles(const std::vector<cf>& x, size_t from, size_t to, CrackleCache* cache = nullptr, double base = 0) const;
    // The same score for a known V and speed over the first `seconds` of the body; shift: best timing correction (samples).
    float crackleScore(const std::vector<cf>& x, const VDetect& v, Speed s, double seconds, int& shift) const;
private:
    Speed identifyOnce(const std::vector<cf>& x, const VDetect& v, float* scores, double seconds) const;
};

// Follows the crackles of one burst: timing errors to a straight line (forgetting), re-widens its search after misses.
class CrackleTracker {
public:
    CrackleTracker(Speed s, const VDetect& v, double forget = 0.97);
    // Measures every crackle whose slot fits inside x; call again with a longer x to go on.
    std::vector<CrackleResult> run(const std::vector<cf>& x);
    double offsetSamples() const { return a_; }    // timing correction at the V
    double driftPpm() const { return b_ * 1e6; }   // clock drift (+ = received slower)
    // Internal sample index of body slot `slot` start, corrected.
    double slotStart(int slot) const;
private:
    Speed s_;
    VDetect v_;
    double lambda_;
    std::vector<int> sched_;
    size_t next_ = 0;
    int misses_ = 0;
    double S0_ = 0, S1_ = 0, S2_ = 0, Sy_ = 0, Sxy_ = 0, a_ = 0, b_ = 0;
};


// ---- receiver: air IQ in (48 kHz complex), frames out ----
struct RxFrame {
    Speed speed = Speed::Weak;
    int burst = 0;               // counts bursts since the receiver started
    int index = 0;               // frame index from the frame header
    bool last = false;           // last frame of its burst
    bool crcOk = false;
    std::vector<uint8_t> payload;   // last frame: only the data (0x80 end mark and zeros taken off)
    float snrDb = 0;             // rough per-cell (Weak..Fast) or per-tone (Very weak) SNR
    double burstStart = 0;       // where the V of this burst starts (internal samples since the receiver started)
    double offsetHz = 0;         // carrier offset taken out
};

// Streams: push() air samples in any block size, take() the frames decoded so far, flush() at the end of the input.
// Per burst: V start (KaalHfSync), or the crackles when no V was seen; speed from the crackles and the buzz, clock from the crackles (one by one for Weak..Fast, in groups of 16
// for Very weak), then codeword by codeword until a good last frame or the signal is gone.
class KaalHfReceiver {
public:
    KaalHfReceiver();
    ~KaalHfReceiver();
    void push(const cf* air, size_t n);
    void flush();
    std::vector<RxFrame> take();
    // The data of one burst from its frames (in index order; false if a frame is missing or bad).
    static bool assemble(const std::vector<RxFrame>& frames, std::vector<uint8_t>& out);
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace dect2::kaalhf
