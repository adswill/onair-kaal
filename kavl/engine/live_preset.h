// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: the SVT-AV1 real-time settings of a live programme, by picture size and rate (live_feed.cpp), and a pool of picture buffers (player.cpp).
#pragma once
#include <utility>
#include <vector>

struct LiveSvt {
    const char* preset;
    int lp;   // SVT-AV1 worker threads: the picture is identical for any value (measured), fewer threads spin and wait less, so the same picture costs less CPU
};

// Two steps faster than the sharpest real-time choice for the big pictures (the owner's call, 2026-11-24): 1440p30 measured 232 % -> 93 % of a core,
// VMAF about 79 -> 77.7. A small picture (360p, 480p) costs little to encode and has few bits: a slower, sharper preset there. 720p30 and below get
// one step more (measured 5x real time on a loaded Mac). 1080p30 (the 250 kbit/s profiles) gets preset 8: on a 10 s 1080p30 clip at 250 kbit/s under a
// Mac load of 22, preset 9 encoded at 1.9x real time (VMAF 41.5), preset 8 at 1.4x (46.8), preset 7 at 1.0x (48.1: no headroom). Two tile columns
// gave no speed and no faster decoding, so they are not used.
inline LiveSvt liveSvt(int width, int height, int fps) {
    const long px = static_cast<long>(width) * height * fps;
    // lp: 720p30 at preset 8 encodes 4x real time on one thread (CPU 5.4 s -> 3.5 s per 15 s clip against lp=6), 1080p30 1.7x on one and 3x on two threads
    if (px <= 854L * 480 * 30) return {"7", 1};
    if (px <= 1280L * 720 * 30) return {"8", 1};
    if (px <= 1920L * 1080 * 30) return {"8", 2};
    if (px <= 1920L * 1080 * 60) return {"9", 3};
    if (px <= 2560L * 1440 * 60) return {"10", 4};
    return {"11", 6};
}

// Picture buffers handed back instead of freed: a 1080p picture is 3 MB, and one was allocated and freed 30 times a second.
template <class T>
class BufferPool {
public:
    T get() {
        if (free_.empty()) return T();
        T t = std::move(free_.back());
        free_.pop_back();
        return t;
    }
    void put(T&& t) {
        if (free_.size() < 6) free_.push_back(std::move(t));
    }
private:
    std::vector<T> free_;
};
