// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// ADTS (the AAC framing of MPEG-TS and HLS) to plain AAC frames: each 7 or 9 byte header gives the object type, sample rate and channels, and the
// frame's length. Windows' AAC decoder is then fed exactly as for an .m4a song (raw frames and an AudioSpecificConfig), the way that is known to
// work, and a stream whose container told FFmpeg nothing (no decoder to probe with) still gets its rate and channels.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace kaalapp {

struct AdtsInfo {
    int objectType = 0;   // 2 = AAC LC
    int rateIndex = -1;   // into kAdtsRates
    int rate = 0, channels = 0;
    uint8_t asc[2] = {0, 0};   // the AudioSpecificConfig the header stands for
};

inline constexpr int kAdtsRates[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

inline bool adtsHeader(const uint8_t* p, size_t n) { return n >= 7 && p[0] == 0xFF && (p[1] & 0xF6) == 0xF0; }

// Splits a packet of one or more ADTS frames into their payloads (appended to frames, as [offset, length] into p). False when the packet is not
// ADTS or a frame runs past its end. info comes from the first header.
inline bool adtsSplit(const uint8_t* p, size_t n, AdtsInfo& info, std::vector<std::pair<size_t, size_t>>& frames) {
    size_t at = 0;
    bool first = true;
    while (at < n) {
        if (!adtsHeader(p + at, n - at)) return false;
        const uint8_t* h = p + at;
        const size_t head = (h[1] & 1) ? 7 : 9;   // protection_absent: no CRC
        const size_t len = ((size_t)(h[3] & 3) << 11) | ((size_t)h[4] << 3) | (h[5] >> 5);
        if (len < head || at + len > n) return false;
        if (first) {
            info.objectType = (h[2] >> 6) + 1;
            info.rateIndex = (h[2] >> 2) & 0xF;
            info.channels = ((h[2] & 1) << 2) | (h[3] >> 6);
            info.rate = info.rateIndex < 13 ? kAdtsRates[info.rateIndex] : 0;
            info.asc[0] = (uint8_t)((info.objectType << 3) | (info.rateIndex >> 1));
            info.asc[1] = (uint8_t)(((info.rateIndex & 1) << 7) | (info.channels << 3));
            first = false;
        }
        frames.emplace_back(at + head, len - head);
        at += len;
    }
    return !first;
}

}  // namespace kaalapp
