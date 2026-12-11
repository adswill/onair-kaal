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
//   +12.3 .. +15.5 kHz a label for waterfalls, right of the extension: a left-pointing arrow and the words USB EXTENSION in solid 5 x 7 pixel
//                      letters, stacked top to bottom (newest waterfall row on top, as in SDR++); a lit pixel is a 640 Hz wide block of a
//                      dense multitone, 0.1 s tall, -32 dB of the carrier, with raised-cosine on and off edges; it loops every 12.6 s
// Nothing is carried in the carrier's phase, so the AM and USB sound stay clean. KaalAmDemodulator undoes it: carrier lock, envelope, extension, side.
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
constexpr double kKaalAmLabelLoHz = 12300, kKaalAmLabelHiHz = 15500;   // the waterfall label: 5 pixel columns of 640 Hz
constexpr double kKaalAmLabelRowSec = 0.25;             // one pixel row of the label: letters about as tall as wide on a usual waterfall
constexpr double kKaalAmLabelLevel = 0.0251;            // one lit pixel, of the carrier: -32 dB (about the station text's brightness)
constexpr double kKaalAmLowEdgeHz = -15700, kKaalAmHighEdgeHz = 15700;   // what the signal occupies around its carrier
constexpr double kKaalAmWidthHz = kKaalAmHighEdgeHz - kKaalAmLowEdgeHz;
constexpr double kKaalAmOutScale = 0.33;                 // complex output level: the loudest peaks stay inside +-1

// What the transmitter sends from the processed programme
enum class KaalAmMode {
    Stereo,   // KAAL-AM: the layout above
    Usb,      // plain upper sideband, no carrier: M from 300 Hz to 11.75 kHz (any USB receiver, 12 kHz filter)
};
constexpr double kKaalUsbLoHz = 300, kKaalUsbHiHz = 11750;   // 300 Hz: the filter slope (480 Hz) stays above the carrier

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
    // the waterfall label right of the extension (KAAL-AM only; on by default; thread safe, fades in and out)
    void setLabel(bool on);
    // the label as a waterfall with the newest row on top shows it, top row first: '#' lit, '.' dark, one string a pixel row (tests)
    static std::vector<std::string> labelPicture();
    // stereo, 48 kHz, interleaved L R -> complex baseband at 48 kHz (appended to out). Any block size; the state carries over.
    void process(const float* lr, size_t frames, std::vector<dect2::cf32>& out);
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
    KaalAmText text() const;    // the station text received so far (thread safe)
    uint64_t textFrames() const;   // good text frames received
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
