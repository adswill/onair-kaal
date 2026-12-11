// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// onair-kaal: KAAL-FM, a standard FM stereo broadcast any FM receiver plays (a car radio, SDR++ WFM), with standard RDS.
// Complex baseband at 456 kHz, the carrier at 0 Hz; the multiplex (MPX) is built at 228 kHz (exactly 4 samples a 57 kHz cycle, 192 a RDS bit):
//   30 Hz .. 15 kHz    M = (L + R) / 2, pre-emphasised (50 us, or 75 us)
//   19 kHz             the pilot, 9 % of the deviation
//   23 .. 53 kHz       S = (L - R) / 2, double-sided around 38 kHz (twice the pilot's phase), no carrier
//   57 kHz +- 2.4 kHz  RDS (IEC 62106): 1187.5 bit/s, differential biphase, groups 0A (PS name), 2A (RadioText), 4A (clock), 3.5 % of the deviation
// Peak deviation 75 kHz: the broadcast processing (leveller, exciter, shelves, three-band compressor, as KAAL-AM) and a lookahead limiter on the
// pre-emphasised, band-limited left and right keep |L| and |R| within 1, so the audio part of the MPX stays within 87.5 %. The FM signal is then
// band-limited to +-100 kHz. KaalFmDemodulator is the KAAL app's receiver: discriminator, pilot PLL, stereo matrix, de-emphasis, RDS decoder.
//
// The KAAL tag (KaalFmModulator(us, true)): service B, a second station only the KAAL app plays, on ONE side of the FM signal, outside it:
//   +119.25 .. +137.25 kHz   a KAAL-M signal (kKaalFmTagProfile: 32 kbit/s stereo, the weak-signal variant, 18 kHz wide) centred at +128.25 kHz
//                            (9 cycles in 32 samples), 22 dB below the FM carrier, its spectrum in three stairs (0, -3, -6 dB going outwards)
//                            and the KAAL imprint letters written into it: on a waterfall, FM in the middle and one stepped, lettered block on
//                            the right. An FM receiver's channel filter (+-100 kHz) never passes it, so the MPX is the plain FM stereo + RDS.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dect2 { using cf32 = std::complex<float>; }

namespace kaalapp {

constexpr int kKaalFmRate = 456000;          // complex baseband
constexpr int kKaalFmMpxRate = 228000;       // the multiplex
constexpr int kKaalFmAudioRate = 48000;      // audio in and out
constexpr double kKaalFmDeviationHz = 75000; // MPX 1.0
constexpr double kKaalFmAudioHz = 15000;
constexpr double kKaalFmPilotHz = 19000, kKaalFmPilotLevel = 0.09;
constexpr double kKaalFmAudioLevel = 0.875;  // the most of the deviation L and R take
constexpr double kKaalFmRdsHz = 57000, kKaalFmRdsBaud = 1187.5, kKaalFmRdsLevel = 0.035;
constexpr double kKaalFmTagHz = 128250;          // the tag's centre, from the FM carrier
constexpr double kKaalFmTagWidthHz = 18023;       // its occupied band (the profile's width)
constexpr double kKaalFmTagDb = -22;              // its power to the FM carrier's
constexpr int kKaalFmTagProfile = 15;             // dect2::kaalm::ProfileId: 32 kbit/s stereo, weak signal (48 kHz baseband)
constexpr double kKaalFmEdgeHz = 100000;     // what the FM part occupies on each side of the carrier
constexpr double kKaalFmOutScale = 0.7;      // complex output level: the band-limited FM stays inside +-1

// The station text of a KAAL-FM broadcast (sent as RDS)
struct KaalFmText {
    std::string ps;          // programme service name, 8 characters (longer is cut, shorter padded with spaces)
    std::string radioText;   // up to 64 characters
    uint16_t pi = 0xC4A1;    // programme identification
    uint8_t pty = 10;        // programme type (10: pop music)
    uint32_t utc = 0;        // seconds since 1970, whole minutes on air (0: the clock goes out as it is when sent; else this fixed value, tests)
};

class KaalFmModulator {
public:
    // tag: the KAAL tag (service B) is sent; its KAAL-M baseband comes with each process() call
    explicit KaalFmModulator(double emphasisUs = 50, bool tag = false);
    ~KaalFmModulator();
    void reset();
    void setText(const KaalFmText& t);   // thread safe
    // stereo, 48 kHz, interleaved L R -> complex baseband at 456 kHz (appended: 9.5 samples a frame, the remainder carried over). Any block size.
    // b: service B, `frames` samples of KAAL-M complex baseband at 48 kHz (dect2::kaalm::Generator::renderBaseband of kKaalFmTagProfile, the
    // channel centre at 0 Hz, its usual level); null: the tag is silent
    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* b = nullptr);
    bool tag() const;
    // tests: the MPX of the last process() call at 228 kHz (one per two output samples), and its audio part M alone (both in deviation units, 1.0 =
    // 75 kHz), delayed so that sample j belongs to output sample 2 j
    const std::vector<float>& lastMpx() const;
    const std::vector<float>& lastMono() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The KAAL receiver's side: complex baseband at 456 kHz with the FM carrier near 0 Hz -> 48 kHz stereo audio and the RDS text.
class KaalFmDemodulator {
public:
    explicit KaalFmDemodulator(double emphasisUs = 50);
    ~KaalFmDemodulator();
    void reset();
    void process(const dect2::cf32* iq, size_t n, std::vector<float>& lrOut);   // interleaved L R at 48 kHz appended
    bool stereo() const;            // the pilot is held: L and R are decoded (else L = R = M)
    float pilotLevel() const;       // of the deviation (0.09 on air)
    double carrierOffsetHz() const; // the tuning offset seen by the discriminator
    KaalFmText text() const;        // the RDS text received so far (fields empty until complete; utc 0 until a 4A group)
    uint64_t rdsGroups() const;     // good RDS groups received
    // the KAAL tag: when on, its band (kKaalFmTagHz from the FM carrier) is brought down to complex baseband at 48 kHz at the level
    // Generator::renderBaseband makes, for a dect2::kaalm::KaalmReceiver of kKaalFmTagProfile (feedBaseband). Off by default.
    void setTag(bool on);
    void takeTag(std::vector<dect2::cf32>& out);   // appended, then cleared
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
