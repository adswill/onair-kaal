// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: where one KAAL-M slot's sound comes from.
#pragma once
#include <cstddef>

namespace kaalapp {

// read() always fills `frames` interleaved frames (a file loops at its end; a song list moves on to its next track).
class IAudioSource {
public:
    virtual ~IAudioSource() = default;
    virtual size_t read(float* interleaved, size_t frames) = 0;
    virtual int sampleRate() const = 0;
    virtual int channels() const = 0;
    // A live input delivers audio only as fast as it happens: the transmitter waits for it and works in short segments.
    virtual bool isLive() const { return false; }
    virtual double readySeconds() const { return 1e9; }   // audio that read() can deliver now
    virtual void beginLive() {}                           // a broadcast starts: forget what was buffered before it
    virtual void endLive() {}                             // it ended: nobody reads any more
    virtual void setLowLatency(bool) {}                   // push to talk: keep as little as possible in the input's buffer (the sender keeps pace itself)
};

}  // namespace kaalapp
