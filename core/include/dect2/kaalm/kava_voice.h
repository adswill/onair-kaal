// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The KAVA voice codec (KV4) for the KAAL voice slots: C++ classes over the C interface of the prebuilt KAVA library (kava.h).
#pragma once
#include "kava.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace dect2 {
namespace kaalvoice {

enum class Profile : uint8_t {
    K4_8 = KAVA_VOICE_K4_8, K6_0 = KAVA_VOICE_K6_0, K8_0 = KAVA_VOICE_K8_0,
    HQ12 = KAVA_VOICE_HQ12, HQ16 = KAVA_VOICE_HQ16, K3_2 = KAVA_VOICE_K3_2
};
enum class FrameType : uint8_t { Speech = KAVA_VOICE_SPEECH, Sid = KAVA_VOICE_SID, NoData = KAVA_VOICE_NO_DATA };

// Only the settings KAAL changes; everything else keeps the library's default.
struct Config {
    int sampleRate = 16000;         // 8000 or 16000
    int frameMs = 20;               // 20 or 40
    Profile profile = Profile::K6_0;
    bool dtx = true;                // voice activity detection + discontinuous transmission
    bool inBandType = false;        // fixed-size containers: the first bit tells speech from SID
};
struct Info {
    int frameSamples = 0;
    int payloadBits = 0, payloadBytes = 0;
    int sidBits = 0, sidBytes = 0;
};

inline kava_voice_config toKava(const Config& c) {
    kava_voice_config k;
    kava_voice_config_init(&k);
    k.sample_rate = c.sampleRate;
    k.frame_ms = c.frameMs;
    k.profile = (int32_t)c.profile;
    k.dtx = c.dtx;
    k.in_band_type = c.inBandType;
    return k;
}
inline Info info(const Config& c) {
    const kava_voice_config k = toKava(c);
    kava_voice_info i{};
    if (kava_voice_get_info(&k, &i) != KAVA_OK) throw std::invalid_argument("KAVA: bad voice codec configuration");
    return Info{i.frame_samples, i.payload_bits, i.payload_bytes, i.sid_bits, i.sid_bytes};
}

class Encoder {
public:
    explicit Encoder(const Config& c) : info_(kaalvoice::info(c)) {
        const kava_voice_config k = toKava(c);
        e_.reset(kava_voice_encoder_create(&k));
        if (!e_) throw std::invalid_argument("KAVA: cannot create the voice encoder");
    }
    const Info& info() const { return info_; }
    // pcm: info().frameSamples samples. out receives payloadBytes (Speech), sidBytes (Sid) or nothing (NoData).
    FrameType encode(const int16_t* pcm, std::vector<uint8_t>& out) {
        out.resize((size_t)(info_.payloadBytes > info_.sidBytes ? info_.payloadBytes : info_.sidBytes));
        size_t len = 0;
        const int t = kava_voice_encode(e_.get(), pcm, out.data(), out.size(), &len);
        out.resize(t < 0 ? 0 : len);
        return t < 0 ? FrameType::NoData : (FrameType)t;
    }
    void reset() { kava_voice_encoder_reset(e_.get()); }
private:
    struct Del { void operator()(kava_voice_encoder* e) const { kava_voice_encoder_destroy(e); } };
    Info info_;
    std::unique_ptr<kava_voice_encoder, Del> e_;
};

class Decoder {
public:
    explicit Decoder(const Config& c) : info_(kaalvoice::info(c)) {
        const kava_voice_config k = toKava(c);
        d_.reset(kava_voice_decoder_create(&k));
        if (!d_) throw std::invalid_argument("KAVA: cannot create the voice decoder");
    }
    const Info& info() const { return info_; }
    // data == nullptr is a lost frame (concealed). pcm receives info().frameSamples samples.
    void decode(FrameType t, const uint8_t* data, size_t nbytes, int16_t* pcm, uint32_t badClasses = 0) {
        kava_voice_decode(d_.get(), (int)t, data, nbytes, pcm, badClasses);
    }
    void erasure(int16_t* pcm) { decode(FrameType::Speech, nullptr, 0, pcm); }
    void reset() { kava_voice_decoder_reset(d_.get()); }
private:
    struct Del { void operator()(kava_voice_decoder* d) const { kava_voice_decoder_destroy(d); } };
    Info info_;
    std::unique_ptr<kava_voice_decoder, Del> d_;
};

}  // namespace kaalvoice
}  // namespace dect2
