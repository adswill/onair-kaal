// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Windows and Linux: AAC through a decoder that is not ours. The packages ship none (it is a patented codec); FFmpeg reads the container (MP4/M4A,
// MPEG-TS, HLS) and hands the AAC packets here. Windows has one (Media Foundation, aac_mf.cpp); on Linux it is a library the user has installed
// (aac_linux.cpp). macOS needs neither: FFmpeg uses Apple's.
#pragma once
#if defined(_WIN32) || defined(__linux__)
#define KAAL_SYS_AAC 1
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

class SysAacDecoder {
public:
    SysAacDecoder();
    ~SysAacDecoder();
    static std::string missing();   // "", or what to install
    // asc: the AudioSpecificConfig (MP4 extradata), may be empty for ADTS packets. adts: the packets carry ADTS headers.
    bool open(const uint8_t* asc, size_t ascLen, int rate, int channels, bool adts);
    // decodes one packet, appending interleaved float samples at rate() / channels(); false on a decoder error
    bool decode(const uint8_t* p, size_t n, std::vector<float>& out);
    int rate() const;       // of what came out last
    int channels() const;
private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};

}  // namespace kaalapp
#endif
