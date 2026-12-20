// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA-NARROW: the shared narrow-band modem of the KA family (KAMS first; see docs/KA-NARROW.md).
//
// One modem, three profiles, all at a 48 kHz complex air rate, centred on 0 Hz (the radio's dial sits at the middle of the signal):
//   Ultra     50 baud, 75 Hz wide, BPSK,  LDPC 1/3 (n 864),  a pilot in every 5th symbol, preamble 128 symbols   (about -20 dB in 2.5 kHz)
//   Balanced 300 baud, 450 Hz wide, BPSK, LDPC 1/3 (n 768),  a pilot in every 6th symbol, preamble 128 symbols   (about -10 dB)
//   Fast    2000 baud, 2.5 kHz wide, QPSK, LDPC 1/3 (n 2304), a pilot in every 8th symbol, preamble 256 symbols  (about 0 dB)
//
// Burst = lead (4 zero symbols) + preamble + frames + tail. Root-raised-cosine pulses (the alpha is in Params).
//   Preamble: BPSK m-sequence of the profile (two 127-chip sequences and one 255-chip, one symbol added to make 128 / 128 / 256).
//   Frame (one LDPC codeword): info bytes = [index (bit 7 = last frame)][payload][CRC-16/CCITT-FALSE over the rest, MSB first]; the last
//   frame's payload is the data, one 0x80 byte, then zeros. Info bits are XORed with whiten(), LDPC encoded (dect2::kaalm::LdpcLong(kb, Z, 1)),
//   permuted by interleaver(), mapped (BPSK 0 -> +1; QPSK Gray, (1-2 b0, 1-2 b1) / sqrt 2), and a BPSK pilot (+-1 from pilotSign()) goes first and after
//   every (pilotEvery - 1) data symbols, and last.
// Balanced and Fast (HF echoes): the single pilots are training blocks (Balanced 16 symbols every 64 data symbols, Fast 32 every 192, a fixed sequence
//   each); the receiver estimates the channel taps by least squares from each block, drops taps below the noise, interpolates between blocks,
//   follows the carrier from the blocks, and runs an MMSE equaliser per chunk of data symbols (Params train/run/pre/post/mb).
// Receiver: three decimators, a preamble search over timing and frequency offset (non-coherent over blocks), then frame by frame
//   with pilot-aided channel estimates, a frequency slope from the pilots per frame (so a slow Doppler drift is followed) and timing tracking.
#pragma once
#include <complex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dect2::narrow {

using cf = std::complex<float>;

enum class Profile { Ultra = 0, Balanced = 1, Fast = 2 };
constexpr int kProfiles = 3;
constexpr double kFsAir = 48000.0;
constexpr int kSps = 4;                 // samples per symbol inside the receiver

struct Params {
    const char* name;
    double rs;              // baud (divides 48000)
    double alpha;           // root-raised-cosine roll-off
    int bps;                // bits per symbol: 1 BPSK, 2 QPSK
    int pilotEvery;         // one pilot per this many symbols
    int preamble;           // symbols
    int block;              // symbols per coherent block of the preamble search
    int ldpcKb, ldpcZ;      // n = 24 Z, k = kb Z
    double searchHz;        // the receiver finds a carrier offset up to this far
    int smoothW;            // pilot estimates are averaged over +-W neighbours
    int train;              // 1: single pilots (above). More: training blocks of this many symbols, a data run of 'run' symbols between them,
                            // a channel estimate with 'pre' + 1 + 'post' taps from each block and an MMSE equaliser of 2 'mb' + 1 taps (echoes)
    int run, pre, post, mb;
};
const Params& params(Profile p);
double widthHz(Profile p);                  // occupied width: rs (1 + alpha)
// Frame length classes: a frame is one LDPC codeword of 24 Z bits (k = 8 Z). The classes of a profile are the Z values in classes(p), ascending;
// the last is the full class (Z = params.ldpcZ), which carries multi-frame messages. A message that fits a shorter class goes in one frame of it:
// [data, zero padded][CRC-16] (so a short message may not end in a zero byte; one that does uses the full class). The receiver tries the
// classes shortest first. Z = 0 below means the full class.
const std::vector<int>& classes(Profile p);
bool isShortClass(Profile p, int Z);
int classFor(Profile p, const std::vector<uint8_t>& data);   // the Z this message is sent with
int frameInfoBytes(Profile p, int Z = 0);   // k / 8
int framePayloadBytes(Profile p, int Z = 0);   // short class: k / 8 - 2, full: k / 8 - 3
int frameSymbols(Profile p, int Z = 0);     // symbols of one frame, pilots included
int framesFor(Profile p, const std::vector<uint8_t>& data);
double burstSeconds(Profile p, const std::vector<uint8_t>& data);   // air time including lead and tail

// shared pseudo-random structure
uint16_t crc16(const uint8_t* p, size_t n);
uint8_t whiten(int i);
float pilotSign(int j);
const std::vector<int>& interleaver(Profile p, int Z = 0);
std::vector<float> preambleSymbols(Profile p);

// root-raised-cosine impulse response at t symbols (unit energy per symbol)
double rrc(double t, double alpha);

// Transmitter: one burst, 48 kHz complex, mean power about 1 over the frames.
std::vector<cf> modulate(Profile p, const std::vector<uint8_t>& data);
// KAMS text path: the text packed (textpack.h) before it is modulated, so a short message fits a short frame
std::vector<cf> modulateText(Profile p, const std::string& text);
// the text of a received message: true when it was packed (text unpacked), false for plain bytes (text = the bytes as they came)
bool messageText(const std::vector<uint8_t>& data, std::string& text);
// the info blocks (each frameInfoBytes long) for these bytes
std::vector<std::vector<uint8_t>> frames(Profile p, const std::vector<uint8_t>& data);

struct RxMessage {
    Profile profile = Profile::Ultra;
    std::vector<uint8_t> data;
    int frames = 0;
    float esn0Db = 0;           // symbol energy over noise density, from the pilots
    float snrDb = 0;            // the same as signal over noise in 2500 Hz
    double offsetHz = 0;        // carrier offset taken out (received - sent)
    double startSec = 0;        // where the burst's first preamble symbol was, seconds since the receiver started
};

// Streams: push() any block size of 48 kHz complex samples, take() what was decoded. Only whole, CRC-checked messages come out.
class Receiver {
public:
    explicit Receiver(unsigned speedMask = 7);   // bit 0 Ultra, 1 Balanced, 2 Fast: only those speeds are listened for (less processor)
    ~Receiver();
    void push(const cf* x, size_t n);
    std::vector<RxMessage> take();
    int busyProfile() const;     // -1 searching, else the profile being received
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace dect2::narrow
