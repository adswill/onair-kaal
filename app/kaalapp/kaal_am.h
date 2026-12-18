// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// onair-kaal: KAAL-AM, an AM broadcast that any AM receiver plays (mono, 7.3 kHz of audio in a 15 kHz AM filter) and that carries more for those who
// look for it. Complex baseband at 48 kHz, the carrier at 0 Hz:
//   -7.3 .. +7.3 kHz   double-sided AM of M = (L + R) / 2, after broadcast processing (warm sound, multiband compression, asymmetric limiter
//                      +130 % / -96 %): the envelope is exactly 1 + M, so an envelope detector plays M, and a USB receiver plays M / 2
//   +7.7 .. +11.75 kHz the USB extension: M from 7.7 to 11.75 kHz, single-sided, so a USB receiver (12 kHz) plays M flat to 11.75 kHz
//   -8.4 kHz           a quiet pilot (-30 dB of the carrier): the stereo side's own carrier, so the KAAL receiver finds the side and its phase
//                      (past the end of a 15 kHz AM filter: 7.5 kHz plus its 0.375 kHz slope)
//   -14.4 .. -15.6 kHz the station text (like RDS): 600 baud DBPSK on a subcarrier at -15 kHz, -30 dB: station name, callsign, now playing, clock
//   -8.5 .. -14.2 kHz  the stereo side: S = (L - R) / 2 from 0.1 to 5.8 kHz as the lower sideband of that pilot (outside the AM filter, and on
//                      the side a USB receiver throws away)
// Nothing is carried in the carrier's phase, so the AM and USB sound stay clean. KaalAmDemodulator undoes it: carrier lock, envelope, extension, side.
//
// KAAL-AM 2.5 (KaalAmMode::Digital): the AM part (double-sided M to 7.3 kHz, no USB extension) and, like hybrid HD AM, a digital sideband on each
// side of the carrier, both halves of ONE KAAL-M station (kKaalAmBlockProfile: 32 kbit/s stereo, the strong-signal variant, 9.4 kHz wide):
//   -8.4 .. -13.4 kHz  the block's lower half (its baseband from -4.7 kHz to +0.24 kHz)
//   +8.4 .. +13.4 kHz  the block's upper half (-0.24 .. +4.7 kHz)
// The block is split by one filter (the lower half) and what is left (the upper half), so the halves add up to the block exactly; around 0 Hz
// (+-kKaalAmSplitHz) both carry part of it, which the receiver uses to find the phase between the two sides before it adds them back.
// Together kKaalAmBlockDb under the carrier: the programme in digital stereo, the station's name and text, pictures, the song guide. Outside a
// 15 kHz AM filter. The AM part goes out kKaalAmLeadSec later than the block carries the same sound, so a receiver that plays the block and falls
// back to AM when it is lost hears no jump. Without the block (plain AM) the signal is only the AM part.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace dect2 { using cf32 = std::complex<float>; }

namespace kaalapp {

constexpr int kKaalAmRate = 48000;
constexpr double kKaalAmAudioHz = 7300;                  // M's double-sided part
constexpr double kKaalAmExtLoHz = 7700, kKaalAmExtHiHz = 11750;
constexpr double kKaalAmSideCarrierHz = -8400;           // S's subcarrier, sent as the pilot (S is its lower sideband)
constexpr double kKaalAmSideLoHz = 100, kKaalAmSideHiHz = 5800;
constexpr double kKaalAmPilotLevel = 0.0316;             // of the carrier: -30 dB
constexpr double kKaalAmDataHz = -15000, kKaalAmDataBaud = 600, kKaalAmDataLevel = 0.0316;
constexpr double kKaalAmLowEdgeHz = -15700, kKaalAmHighEdgeHz = 11800;   // what the signal occupies around its carrier
constexpr double kKaalAmWidthHz = kKaalAmHighEdgeHz - kKaalAmLowEdgeHz;
constexpr int kKaalAmBlockProfile = 14;                  // dect2::kaalm::ProfileId: 32 kbit/s stereo, strong signal, 48 kHz baseband, 9375 Hz wide
constexpr double kKaalAmBlockHalfHz = 4688;              // half the block's occupied width
constexpr double kKaalAmSplitHz = 240;                   // the halves share the block's middle, -240 .. +240 Hz (the split filter's slope)
constexpr double kKaalAmSideShiftHz = 8640;              // the lower half moves down by this, the upper half up: their inner edges at +-8.4 kHz
constexpr double kKaalAmBlockDb = -17.4;                 // the whole block's power to the carrier's (the 1.8 block's density: -20 dB in 5.1 kHz)
constexpr double kKaalAmLeadSec = 1.06;                  // the AM part's delay behind the block's sound (set from test_kaalapp_kaalam_block)
constexpr double kKaalAmDigitalHighEdgeHz = kKaalAmSideShiftHz + kKaalAmBlockHalfHz + 30;
constexpr double kKaalAmDigitalLowEdgeHz = -kKaalAmDigitalHighEdgeHz;
constexpr double kKaalAmDigitalWidthHz = 2 * kKaalAmDigitalHighEdgeHz;
constexpr double kKaalAmPlainWidthHz = 2 * (kKaalAmAudioHz + 400);   // plain AM (no sidebands): the AM part alone
constexpr float kKaalAmLoudnessDefault = 0.5f;           // the Loudness slider: 0 natural .. 1 loud and dense
constexpr double kKaalAmOutScale = 0.33;                 // complex output level: the loudest peaks stay inside +-1

// What the transmitter sends from the processed programme
enum class KaalAmMode {
    Stereo,   // KAAL-AM up to 1.7: the layout above with the analog side, the pilot and the text subcarrier (still received)
    Digital,  // KAAL-AM: the AM part and the KAAL-M block in two sidebands (process() takes the block's baseband; none: plain AM)
    Usb,      // plain upper sideband, no carrier, with its own processing: M from 45 Hz to 11.75 kHz (any USB receiver, 12 kHz filter)
};
constexpr double kKaalUsbLoHz = 45, kKaalUsbHiHz = 11750;   // 45 Hz: the filter slope stays above the carrier

// The station text of a KAAL-AM broadcast
struct KaalAmText {
    std::string stationName, callsign, nowPlaying;
    uint32_t utc = 0;   // seconds since 1970 when it was received (0: none yet)
    bool operator==(const KaalAmText& o) const { return stationName == o.stationName && callsign == o.callsign && nowPlaying == o.nowPlaying; }
};

class KaalAmModulator {
public:
    explicit KaalAmModulator(KaalAmMode mode = KaalAmMode::Stereo);
    ~KaalAmModulator();
    void reset();
    // the station text sent from now on (thread safe). utc 0: the clock goes out as it is when sent; else this fixed value (tests)
    void setText(const KaalAmText& t);
    void setLoudness(float loudness);   // 0 .. 1 (kKaalAmLoudnessDefault); any thread, takes effect at the next process()
    void setUsbClean(bool on);          // USB: the listeners have turned their receiver's automatic volume down (SDR++: AGC Attack and Decay at 1)
    // stereo, 48 kHz, interleaved L R -> complex baseband at 48 kHz (appended to out). Any block size; the state carries over.
    // Digital: block holds `frames` samples of the KAAL-M block's complex baseband at 48 kHz (dect2::kaalm::Generator::renderBaseband of
    // kKaalAmBlockProfile, its centre at 0 Hz, its usual level), made from the same sound as lr: the modulator delays the AM part by
    // kKaalAmLeadSec itself. Null: the block is silent.
    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out, const dect2::cf32* block = nullptr);
    // the processed programme of the last process() call, before modulation (tests): M and S per frame, delayed like the signal
    const std::vector<float>& lastM() const;
    const std::vector<float>& lastS() const;
    static int delaySamples();   // input to output, in samples
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

// The KAAL receiver's side: complex baseband at 48 kHz with the KAAL-AM carrier near 0 Hz -> 48 kHz stereo audio.
class KaalAmDemodulator {
public:
    KaalAmDemodulator();
    ~KaalAmDemodulator();
    void reset();
    void process(const dect2::cf32* iq, size_t n, std::vector<float>& lrOut);   // interleaved L R, n frames appended
    bool locked() const;        // the carrier is held
    bool stereo() const;        // the pilot is there: the side is decoded (else L = R = M)
    double carrierOffsetHz() const;
    float pilotDb() const;      // pilot to carrier, dB
    // false: only the carrier, the pilot and the text are followed, no sound comes out (cheap: for looking for a signal)
    void setListen(bool on);
    // the KAAL-M block: when on, each process() also brings the two sidebands back, lines up their phase and adds them into the block's complex baseband
    // at 48 kHz, at about the level Generator::renderBaseband makes, for a dect2::kaalm::KaalmReceiver of kKaalAmBlockProfile. Off by default (it costs filters).
    void setBlock(bool on);
    void takeBlock(std::vector<dect2::cf32>& out);   // appended, then cleared
    double sidePhase() const;   // the phase of the upper sideband against the lower one that the block's join takes out (radians; tests)
    KaalAmText text() const;    // the station text received so far (thread safe)
    uint64_t textFrames() const;   // good text frames received
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
