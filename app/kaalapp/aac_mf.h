// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Windows only: AAC through the system's own decoder (Media Foundation). The packages ship no AAC decoder of their own (it is a patented
// codec); FFmpeg reads the container (MP4/M4A, MPEG-TS, HLS) and hands the AAC packets here.
#pragma once
#ifdef _WIN32
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace kaalapp {

class SysAacDecoder {
public:
    SysAacDecoder();
    ~SysAacDecoder();
    // asc: the AudioSpecificConfig (MP4 extradata), may be empty for ADTS packets. adts: the packets carry ADTS headers.
    bool open(const uint8_t* asc, size_t ascLen, int rate, int channels, bool adts);
    // decodes one packet, appending interleaved float samples at rate() / channels(); false on a decoder error
    bool decode(const uint8_t* p, size_t n, std::vector<float>& out);
    int rate() const;
    int channels() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
#endif
