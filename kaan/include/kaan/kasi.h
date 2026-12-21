// KASI (KA Still Image): analog-value OFDM still-image mode for SSB voice channels. Private prototype.
#pragma once
#include <complex>
#include <cstdint>
#include <string>
#include <vector>
namespace kasi {
using cd = std::complex<double>;
constexpr int FS = 48000, NFFT = 1024, CP = 96, SYM = NFFT + CP, BACK = 24;
constexpr int NPRE = 6;   // identical known preamble symbols (coherent sync gain at low SNR); symbol 0 is the last of them
constexpr int NX = 4, NGX = 2;   // NGX extra preamble groups of NX symbols spread over the send (sync diversity against fades)
inline int xpreStart(int g, int S, int ng = NGX) { return g * S / (ng + 1); }   // first data-symbol index of extra preamble group g (1..NGX)
inline bool xpre(int s, int S, int ng = NGX) { for (int g = 1; g <= ng; g++) { const int a = xpreStart(g, S, ng); if (s >= a && s < a + NX) return true; } return false; }
constexpr double DF = (double)FS / NFFT;   // carrier spacing 46.875 Hz
struct Mode {
    const char* name;
    int kLo, nc;        // first FFT bin and number of carriers
    double seconds;     // transmission time (preamble + data symbols)
    int pixels;         // picture size target (width*height)
    int tx, ty;         // tile grid for the power note
    int noteReps;       // copies of the digital note (soft combined)
    double noteBoost;   // amplitude of note cells
    double clip;        // envelope clip level in x RMS (0 = off); lower PAPR for SSB transmitters
    // variant (see variantMode): picture quality 0..2 (Normal/High/Best), reach 0..2 (Normal/Far/Very far); rep = copies of every picture value, ng = extra preamble groups
    int quality = 0, reach = 0, rep = 1, ng = NGX;
    // sample-rate scale: 1 = 48 kHz audio, 2 = 96 kHz, 4 = 192 kHz. The carrier spacing (46.875 Hz) and symbol time are the same at every scale; FFT, guard and sample counts scale with it (wide sizes for SDR / SimTX)
    int scale = 1;
};
constexpr int kQualities = 3, kReaches = 3;
// The variant of a size: quality 1/2 sends 2x/4x the picture data in 2x/4x the time (more coefficients fit: better PSNR at the same SNR); reach 1/2 sends every
// picture value 2x/4x (spread over the transmission, combined by the receiver) in 2x/4x the time: about 3/6 dB or more lower SNR. (0,0) is the base mode.
Mode variantMode(const Mode& base, int quality, int reach);
double variantSeconds(const Mode& base, int quality, int reach);   // time on air (approx, before rounding to whole symbols)
constexpr int kSizes = 6;
extern const Mode kModes[kSizes];           // 2k, 4k, 8k, 16k (48 kHz audio), 32k (96 kHz audio), 48k (192 kHz audio)
inline int sampleRate(const Mode& m) { return FS * m.scale; }   // sample rate of the audio encode() makes and decode() reads for this mode
const Mode* findMode(const std::string& name);
struct Image { int w = 0, h = 0; std::vector<uint8_t> rgb; };
Image fitImage(const Image& src, int pixels);   // area resample, multiples of 16, aspect kept
struct TxInfo { int w = 0, h = 0, symbols = 0; double seconds = 0, papr = 0; int chunks = 0, sent = 0; int sampleRate = FS; };
std::vector<float> encode(const Image& img, const Mode& m, const std::string& callsign, TxInfo* info = nullptr);
struct RxResult {
    bool ok = false; Image img; std::string callsign, mode;
    double snrDb = 0, cfoHz = 0, clockPpm = 0; int symbols = 0;
    int quality = 0, reach = 0;   // variant the receiver found in the signal
    int stage = 0;      // 0 nothing heard, 1 preamble found, 2 note failed its CRC, 3 picture decoded
    double heard = 1;   // part of the transmission that was in the audio (a take cut short still gives a picture: low frequencies first)
    int takes = 1;      // transmissions combined into this picture (Combiner)
};
// mode == nullptr: try every size of the audio's sample rate (48 kHz: 2k, 4k, 8k, 16k; 96 kHz: 32k; 192 kHz: 48k) in every quality/reach variant (the variant is found from the signal; RxResult says which).
// A given mode decodes only that variant (its sample rate is the audio's; sampleRate is only used when mode == nullptr).
// fraction < 1 decodes only the first part of the transmission (progressive view). Audio that stops before the transmission ends (a take still arriving) is fine:
// the missing part counts as not heard and the picture is built from what is there (low frequencies come first on air, so a cut take is a blurrier whole picture).
RxResult decode(const std::vector<float>& audio, const Mode* mode = nullptr, double fraction = 1.0, int sampleRate = FS);
// "Send again and again": hears the repeats of one transmission and combines every one of them (least squares over the picture values and the digital note, each weighted by its own noise),
// so a weak station gets clearer with every repeat. Takes may be cut short or arrive weaker or stronger; takes that cannot be synchronised are ignored; a take of another picture replaces the older ones.
class Combiner {
public:
    explicit Combiner(const Mode* mode = nullptr, int sampleRate = FS);   // mode == nullptr: size and variant are found from the first take that syncs
    ~Combiner();
    RxResult add(const std::vector<float>& take);       // keeps the take; returns the picture from all kept takes (res.takes = how many contributed)
    RxResult preview(const std::vector<float>& take);   // same, with this take (still arriving) on top of the kept ones, without keeping it
    void reset();
    int takes() const;
private:
    struct Impl; Impl* p;
    Combiner(const Combiner&) = delete; Combiner& operator=(const Combiner&) = delete;
};
std::vector<cd> analytic(const std::vector<float>& x, int scale = 1);
}  // namespace kasi
