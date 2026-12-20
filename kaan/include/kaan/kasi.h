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
inline int xpreStart(int g, int S) { return g * S / (NGX + 1); }   // first data-symbol index of extra preamble group g (1..NGX)
inline bool xpre(int s, int S) { for (int g = 1; g <= NGX; g++) { const int a = xpreStart(g, S); if (s >= a && s < a + NX) return true; } return false; }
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
};
extern const Mode kModes[3];                // 2k, 4k, 8k
const Mode* findMode(const std::string& name);
struct Image { int w = 0, h = 0; std::vector<uint8_t> rgb; };
Image fitImage(const Image& src, int pixels);   // area resample, multiples of 16, aspect kept
struct TxInfo { int w = 0, h = 0, symbols = 0; double seconds = 0, papr = 0; int chunks = 0, sent = 0; };
std::vector<float> encode(const Image& img, const Mode& m, const std::string& callsign, TxInfo* info = nullptr);
struct RxResult {
    bool ok = false; Image img; std::string callsign, mode;
    double snrDb = 0, cfoHz = 0, clockPpm = 0; int symbols = 0;
    int stage = 0;      // 0 nothing heard, 1 preamble found, 2 note failed its CRC, 3 picture decoded
};
// mode == nullptr: try 2k, 4k, 8k. fraction < 1 decodes only the first part of the transmission (progressive view).
RxResult decode(const std::vector<float>& audio, const Mode* mode = nullptr, double fraction = 1.0);
std::vector<cd> analytic(const std::vector<float>& x);
}  // namespace kasi
