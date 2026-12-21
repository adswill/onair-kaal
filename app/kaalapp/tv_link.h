// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// onair-kaal: KAAN-TV's parts around its library (kaan/tv.h, LICENSE-KAAN): a video picture fitted into the TV picture, the station's
// packets (kaan_data.h) cut into the signal's data blocks and put back together, and the received pictures paced at 20 a second for the window.
#pragma once
#include <kaan/tv.h>
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <deque>
#include <mutex>
#include <vector>

namespace kaalapp {

// A BGRA picture (sw x sh, rows 'stride' bytes apart, top row first) turned clockwise by rot (0, 90, 180 or 270) to stand upright, fitted
// whole into w x h with black bars, as 8-bit YUV 4:2:0 (BT.709, full range): w*h bytes of Y, then U and V at half size.
void fitPicture(const uint8_t* bgra, int sw, int sh, long stride, int rot, int w, int h, uint8_t* yuv);
// For the window: YUV 4:2:0 -> NV12 (Y, then U and V side by side)
void yuvToNv12(const uint8_t* yuv, int w, int h, std::vector<uint8_t>& nv12);

// A block is a counter, a flag byte (1: the first block of a packet, 2: the last) and up to kTvDataBytes - 2 bytes of the packet.
class TvDataCutter {
public:
    void setRoom(int dataBytes) { room_ = (size_t)std::max(3, dataBytes) - 2; }   // the profile's data bytes per group (kaan::tvDataBytes)
    void add(const std::vector<uint8_t>& packet);
    size_t waiting() const { return blocks_.size(); }
    std::vector<uint8_t> next();   // empty: nothing to send
private:
    std::deque<std::vector<uint8_t>> blocks_;
    uint8_t count_ = 0;
    size_t room_ = (size_t)kaan::kTvDataBytes - 2;
};
class TvDataJoiner {
public:
    // true when the block ends a whole packet (then in packet); a block missing in between drops the packet it was part of
    bool take(const std::vector<uint8_t>& block, std::vector<uint8_t>& packet);
    void reset() { buf_.clear(); last_ = -1; open_ = false; }
private:
    std::vector<uint8_t> buf_;
    int last_ = -1;
    bool open_ = false;
};

// Received pictures arrive four at a time; the window shows them one by one, 50 ms apart, about 0.15 s after they came.
class TvFrames {
public:
    using Clock = std::chrono::steady_clock;
    void push(const std::vector<uint8_t>& yuv, kaan::TvShape s, Clock::time_point now = Clock::now(), int profile = 0);
    // the picture to show now; false: nothing newer than seq (seq is updated)
    bool current(std::vector<uint8_t>& yuv, kaan::TvShape& s, uint64_t& seq, Clock::time_point now = Clock::now());
    int profile() const { return shownProfile_; }   // of the picture current() gave last: its size is tvWidth(shape, profile())
    void clear();
private:
    struct F { std::vector<uint8_t> yuv; kaan::TvShape s; Clock::time_point due; int profile; };
    std::mutex mx_;
    std::deque<F> q_;
    Clock::time_point next_{};
    std::vector<uint8_t> shown_;
    kaan::TvShape shownShape_ = kaan::TvShape::Landscape;
    int shownProfile_ = 0;
    uint64_t seq_ = 0;
};

}  // namespace kaalapp
