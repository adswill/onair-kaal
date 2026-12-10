// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The two older KAAL voice codecs (16 kHz mono, 20 ms frames, one bit per byte), now part of the prebuilt KAVA library (kava.h):
// C++ classes over its C interface. Decoded output is delayed by kDelay samples; encode() adds one frame.
#pragma once
#include "kava.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <vector>

namespace dect2 {

// Version 1: 16 kbit/s, 320 bits per frame.
class KaalCodec {
public:
    static constexpr size_t kFrame = KAVA_LEGACY_FRAME;
    static constexpr size_t kDelay = KAVA_LEGACY_DELAY;
    static constexpr size_t kBits = KAVA_LEGACY_V1_BITS;

    // Returns (ceil(n / 320) + 1) * 320 bits.
    std::vector<uint8_t> encode(const int16_t* pcm, size_t n) const {
        std::vector<uint8_t> bits(kava_legacy_v1_encoded_bits(n));
        if (kava_legacy_v1_encode(pcm, n, bits.data(), bits.size()) < 0) bits.clear();
        return bits;
    }
    std::vector<uint8_t> encode(const std::vector<int16_t>& pcm) const { return encode(pcm.data(), pcm.size()); }

    class StreamDecoder {
    public:
        StreamDecoder() : d_(kava_legacy_v1_decoder_create()) { if (!d_) throw std::bad_alloc(); }
        void reset() { kava_legacy_v1_decoder_reset(d_.get()); }
        // bits: 320 bytes, or nullptr for a lost frame (concealed). pcm receives kFrame samples.
        void push(const uint8_t* bits, int16_t* pcm) { kava_legacy_v1_decoder_push(d_.get(), bits, pcm); }
    private:
        struct Del { void operator()(kava_legacy_v1_decoder* d) const { kava_legacy_v1_decoder_destroy(d); } };
        std::unique_ptr<kava_legacy_v1_decoder, Del> d_;
    };

    // bits: nFrames * 320 bytes. Returns nFrames * 320 samples.
    std::vector<int16_t> decode(const uint8_t* bits, size_t nFrames) const {
        std::vector<int16_t> pcm(nFrames * kFrame);
        StreamDecoder d;
        for (size_t f = 0; f < nFrames; f++) d.push(bits + f * kBits, pcm.data() + f * kFrame);
        return pcm;
    }
    // A flat bit stream; a trailing piece shorter than 320 bytes counts as one lost frame.
    std::vector<int16_t> decode(const std::vector<uint8_t>& bits) const {
        const size_t whole = bits.size() / kBits, n = whole + (bits.size() % kBits ? 1 : 0);
        std::vector<int16_t> pcm(n * kFrame);
        StreamDecoder d;
        for (size_t f = 0; f < n; f++) d.push(f < whole ? bits.data() + f * kBits : nullptr, pcm.data() + f * kFrame);
        return pcm;
    }
    // One vector per frame; a frame whose size is not 320 counts as lost.
    std::vector<int16_t> decode(const std::vector<std::vector<uint8_t>>& frames) const {
        std::vector<int16_t> pcm(frames.size() * kFrame);
        StreamDecoder d;
        for (size_t f = 0; f < frames.size(); f++) d.push(frames[f].size() == kBits ? frames[f].data() : nullptr, pcm.data() + f * kFrame);
        return pcm;
    }
};

// Version 3: 12, 16, 24 or 32 kbit/s.
class KaalCodec3 {
public:
    static constexpr size_t kFrame = KAVA_LEGACY_FRAME;
    static constexpr size_t kDelay = KAVA_LEGACY_DELAY;

    static bool validBitrate(int kbit) { return kava_legacy_v3_valid_bitrate(kbit) == 1; }
    static size_t frameBits(int kbit) { return kava_legacy_v3_frame_bits(kbit); }
    static int bitrateOfHeader(const uint8_t* bits) { return kava_legacy_v3_bitrate_of_header(bits); }

    explicit KaalCodec3(int kbit = 16) : kbit_(validBitrate(kbit) ? kbit : 16) {}
    int bitrate() const { return kbit_; }
    size_t frameBits() const { return frameBits(kbit_); }

    // Returns (ceil(n / 320) + 1) * frameBits() bits.
    std::vector<uint8_t> encode(const int16_t* pcm, size_t n) const {
        std::vector<uint8_t> bits(kava_legacy_v3_encoded_bits(kbit_, n));
        if (kava_legacy_v3_encode(kbit_, pcm, n, bits.data(), bits.size()) < 0) bits.clear();
        return bits;
    }
    std::vector<uint8_t> encode(const std::vector<int16_t>& pcm) const { return encode(pcm.data(), pcm.size()); }

    // kbit 0 accepts any profile; otherwise only that profile.
    class StreamDecoder {
    public:
        explicit StreamDecoder(int kbit = 0) : d_(kava_legacy_v3_decoder_create(kbit)) { if (!d_) throw std::bad_alloc(); }
        void reset() { kava_legacy_v3_decoder_reset(d_.get()); }
        // Returns the profile (kbit/s) of the frame when it was decoded, 0 when it was concealed.
        int push(const uint8_t* bits, size_t nbits, int16_t* pcm) {
            const int r = kava_legacy_v3_decoder_push(d_.get(), bits, nbits, pcm);
            return r > 0 ? r : 0;
        }
    private:
        struct Del { void operator()(kava_legacy_v3_decoder* d) const { kava_legacy_v3_decoder_destroy(d); } };
        std::unique_ptr<kava_legacy_v3_decoder, Del> d_;
    };

    std::vector<int16_t> decode(const uint8_t* bits, size_t nFrames) const {
        std::vector<int16_t> pcm(nFrames * kFrame);
        StreamDecoder d(kbit_);
        for (size_t f = 0; f < nFrames; f++) d.push(bits + f * frameBits(), frameBits(), pcm.data() + f * kFrame);
        return pcm;
    }
    // One vector per frame; a frame whose size is not frameBits() counts as lost.
    std::vector<int16_t> decode(const std::vector<std::vector<uint8_t>>& frames) const {
        std::vector<int16_t> pcm(frames.size() * kFrame);
        StreamDecoder d(kbit_);
        for (size_t f = 0; f < frames.size(); f++) d.push(frames[f].size() == frameBits() ? frames[f].data() : nullptr, frameBits(), pcm.data() + f * kFrame);
        return pcm;
    }

private:
    int kbit_;
};

}  // namespace dect2
