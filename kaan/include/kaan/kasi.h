// KASI (KA Still Image): OFDM still pictures for one SSB voice channel. Closed library: this header and the compiled libkasi.a only.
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
};
constexpr int kQualities = 3, kReaches = 3;
// The variant of a size: quality 1/2 sends 2x/4x the picture data in 2x/4x the time (more coefficients fit: better PSNR at the same SNR); reach 1/2 sends every
// picture value 2x/4x (spread over the transmission, combined by the receiver) in 2x/4x the time: about 3/6 dB or more lower SNR. (0,0) is the base mode.
Mode variantMode(const Mode& base, int quality, int reach);
double variantSeconds(const Mode& base, int quality, int reach);   // time on air (approx, before rounding to whole symbols)
extern const Mode kModes[3];                // 2k, 4k, 8k
const Mode* findMode(const std::string& name);
struct Image { int w = 0, h = 0; std::vector<uint8_t> rgb; };
Image fitImage(const Image& src, int pixels);   // area resample, multiples of 16, aspect kept
struct TxInfo { int w = 0, h = 0, symbols = 0; double seconds = 0, papr = 0; int chunks = 0, sent = 0; };
std::vector<float> encode(const Image& img, const Mode& m, const std::string& callsign, TxInfo* info = nullptr);
struct RxResult {
    bool ok = false; Image img; std::string callsign, mode;
    double snrDb = 0, cfoHz = 0, clockPpm = 0; int symbols = 0;
    int quality = 0, reach = 0;   // variant the receiver found in the signal
    int stage = 0;      // 0 nothing heard, 1 preamble found, 2 note failed its CRC, 3 picture decoded
};
// mode == nullptr: try 2k, 4k, 8k in every quality/reach variant (the variant is found from the signal; RxResult says which). A given mode decodes only that variant.
// fraction < 1 decodes only the first part of the transmission (progressive view).
RxResult decode(const std::vector<float>& audio, const Mode* mode = nullptr, double fraction = 1.0);
std::vector<cd> analytic(const std::vector<float>& x);
}  // namespace kasi
