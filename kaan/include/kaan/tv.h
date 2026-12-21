// KAAN-TV: analog television in 470 kHz, or narrower. 20 frames a second, colour or black and white, sound and a little data (station name,
// pictures). Six profiles, all with 250 Hz carriers and the same 0.2 s groups (so the receiver finds the profile by itself from the signal):
//   0: 470 kHz, 768 x 432, stereo sound 15 kHz, 64 data bytes per group      2: 117.5 kHz, 384 x 216, mono sound 7.7 kHz, 16 bytes
//   1: 235 kHz, 576 x 324, stereo sound 7.7 kHz, 32 bytes                    3: 58 kHz, 288 x 162, mono sound 3.8 kHz, 8 bytes
//   5: 440 kHz, 576 x 324, stereo sound 15 kHz, 16 bytes (the picture of the old 512 x 288 profile or better, 6% narrower)
//   4: 30 kHz, 192 x 108, mono sound 2.5 kHz, 4 bytes (shorter note)
// (landscape; portrait is width and height swapped). The picture and the sound are analog values; only a short note per 0.2 s (how
// strongly each part was sent) and the data are digital.
// Copyright (c) 2026 adswill. All rights reserved. See LICENSE-KAAN.
#pragma once
#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace kaan {

#ifndef KT5_HZ
#define KT5_HZ 440000
#endif
#ifndef KT5_DATA
#define KT5_DATA 16
#endif
#ifndef KT5_W
#define KT5_W 576
#endif
#ifndef KT5_H
#define KT5_H 324
#endif
#ifndef KT4_W
#define KT4_W 192
#endif
#ifndef KT4_H
#define KT4_H 108
#endif
#ifndef KT4_SND
#define KT4_SND 1024
#endif
#ifndef KT4_YC
#define KT4_YC 32
#endif
#ifndef KT4_CC
#define KT4_CC 32
#endif
#ifndef KT4_MEAN
#define KT4_MEAN 12
#endif
#ifndef KT4_CRC
#define KT4_CRC 16
#endif
constexpr int kTvProfiles = 6;
constexpr double kTvFs = 512000;          // the receiver's input sample rate, any profile (it narrows it itself); profile 0's signal rate
constexpr double kTvChannelHz = 470000;   // profile 0's occupied channel
constexpr int kTvFps = 20;
constexpr int kTvGroup = 4;               // frames sent together (0.2 s)
constexpr double kTvSoundFs = 30720;      // profile 0's sound sample rate, stereo
constexpr int kTvSoundPerGroup = 6144;    // profile 0's sound samples per channel per group
constexpr int kTvDataBytes = 64;          // most data bytes per group (profile 0: 320 bytes a second)
enum class TvShape : uint8_t { Landscape = 0, Portrait = 1 };
inline int tvClamp(int p) { return p < 0 ? 0 : p >= kTvProfiles ? kTvProfiles - 1 : p; }
// profile 5 (the width of the old 512 x 288 picture, one 470 kHz path with fewer carriers) runs at kTvFs like profile 0; 0..4 halve the rate each step
inline int tvShift(int p) { return tvClamp(p) < 5 ? tvClamp(p) : 0; }
inline double tvFs(int p) { return kTvFs / (double)(1 << tvShift(p)); }        // sample rate of the profile's own signal (what the sender makes)
inline double tvChannelHz(int p) { static const double c[kTvProfiles] = {470000, 235000, 117500, 58000, 30000, KT5_HZ}; return c[tvClamp(p)]; }
inline double tvSoundFs(int p) { static const double c[kTvProfiles] = {30720, 15360, 15360, 7680, KT4_SND / 0.2, 30720}; return c[tvClamp(p)]; }
inline int tvSoundPerGroup(int p) { return (int)(tvSoundFs(p) * 0.2 + 0.5); }   // stereo pairs per group, in and out (mono profiles: the same in both)
inline int tvSoundChannels(int p) { return tvClamp(p) < 2 || tvClamp(p) == 5 ? 2 : 1; }            // channels really sent
inline int tvDataBytes(int p) { return tvClamp(p) == 5 ? KT5_DATA : kTvDataBytes >> tvShift(p); }
#ifndef KT_W
#define KT_W {768, 576, 384, 288, KT4_W, KT5_W}
#define KT_H {432, 324, 216, 162, KT4_H, KT5_H}
#endif
inline int tvWidth(TvShape s, int p = 0) { static const int w[kTvProfiles] = KT_W, h[kTvProfiles] = KT_H; return s == TvShape::Landscape ? w[tvClamp(p)] : h[tvClamp(p)]; }
inline int tvHeight(TvShape s, int p = 0) { return tvWidth(s == TvShape::Landscape ? TvShape::Portrait : TvShape::Landscape, p); }
inline size_t tvFrameBytes(TvShape s, int p = 0) { return (size_t)tvWidth(s, p) * (size_t)tvHeight(s, p) * 3 / 2; }   // 8-bit YUV 4:2:0, the same size either way

class TvModulator {
public:
    TvModulator();
    ~TvModulator();
    void setProfile(int p);               // 0..5, before the first group (or between groups)
    int profile() const;
    void setShape(TvShape s);
    void setColour(bool on);
    // One group: kTvGroup frames (YUV 4:2:0 in the current profile and shape, back to back), tvSoundPerGroup(profile) stereo pairs in [-1, 1], up to
    // tvDataBytes(profile) of data. Appends 0.2 s of signal (samplesPerGroup(profile) samples) at tvFs(profile) to out, RMS 1.
    void group(const uint8_t* frames, const float* lr, const uint8_t* data, size_t dataLen, std::vector<std::complex<float>>& out);
    static size_t samplesPerGroup(int profile = 0);
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

struct TvStatus {
    bool locked = false;
    double offsetHz = 0;
    double snrDb = 0;
    int profile = 0;                       // found from the signal
    TvShape shape = TvShape::Landscape;
    bool colour = true;
    uint64_t groups = 0, lostGroups = 0;   // groups shown, and groups whose note did not arrive (the picture stays)
};

class TvDemodulator {
public:
    TvDemodulator();
    ~TvDemodulator();
    void reset();
    void process(const std::complex<float>* in, size_t n);   // at kTvFs, centred on the channel, whichever profile is sent
    // frames ready to show, oldest first, each tvFrameBytes(shape, profile); their profile and shape are the status's
    bool takeFrame(std::vector<uint8_t>& yuv, TvShape& shape);
    size_t soundReady() const;          // stereo pairs at tvSoundFs(profile)
    void takeSound(std::vector<float>& lr);
    bool takeData(std::vector<uint8_t>& data);   // one group's data bytes, as sent
    TvStatus status() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaan
