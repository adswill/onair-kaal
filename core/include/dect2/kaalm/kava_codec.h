// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The KAVA music codec for KAAL-M: C++ classes over the C interface of the prebuilt KAVA library (kava/include/kava.h,
// LICENSE-KAVA, KAAL-EXCEPTION.md), and the rational resampler the generator uses (core/src/kaalm/km_resampler.cpp).
#pragma once
#include "kava.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace dect2 {
namespace kaalm {

constexpr int kMaxLayers = KAVA_MUSIC_MAX_LAYERS;
enum class Profile : uint8_t { Std = KAVA_MUSIC_PROFILE_STD, Hi = KAVA_MUSIC_PROFILE_HI };

struct Config {
    Profile profile = Profile::Std;
    int channels = 2;          // 1 or 2
    int internalRate = 24000;  // 24000 or 32000; 8000 / 6000 for the narrowest layer tables
    int ioRate = 48000;
    // > 0: layer k is layerBytesOverride[k] bytes per 40 ms and codes bands below layerHiBandOverride[k] (0 = the profile's value)
    int numLayersOverride = 0;
    int layerBytesOverride[kMaxLayers] = {};
    int layerHiBandOverride[kMaxLayers] = {};
    int bandLimit = 0;         // > 0: only the first bandLimit bands exist
    bool voiceCore = false;
    bool longBlocks = false;
    int version = 0;       // 2: the 1.5 bit stream, 3: the 1.8 one (stereo layers share their bytes)
    int shareGroups = 0;   // version 2: this many groups share their bytes and decode together
};

inline kava_music_config toKava(const Config& c) {
    kava_music_config k;
    kava_music_config_init(&k);
    k.profile = (int32_t)c.profile;
    k.channels = c.channels;
    k.internal_rate = c.internalRate;
    k.io_rate = c.ioRate;
    k.num_layers_override = c.numLayersOverride;
    for (int i = 0; i < kMaxLayers; i++) { k.layer_bytes_override[i] = c.layerBytesOverride[i]; k.layer_hi_band_override[i] = c.layerHiBandOverride[i]; }
    k.band_limit = c.bandLimit;
    k.voice_core = c.voiceCore;
    k.long_blocks = c.longBlocks;
    k.version = c.version;
    k.share_groups = c.shareGroups;
    return k;
}
inline Config fromKava(const kava_music_config& k) {
    Config c;
    c.profile = (Profile)k.profile;
    c.channels = k.channels;
    c.internalRate = k.internal_rate;
    c.ioRate = k.io_rate;
    c.numLayersOverride = k.num_layers_override;
    for (int i = 0; i < kMaxLayers; i++) { c.layerBytesOverride[i] = k.layer_bytes_override[i]; c.layerHiBandOverride[i] = k.layer_hi_band_override[i]; }
    c.bandLimit = k.band_limit;
    c.voiceCore = k.voice_core != 0;
    c.longBlocks = k.long_blocks != 0;
    c.version = k.version;
    c.shareGroups = k.share_groups;
    return c;
}

// KAVA version 3 for a service of `kbps` (1.8): two-layer stereo from 128 kbit/s. M and S share the bytes of a superframe, and from 192 kbit/s the M layer
// codes the top bands too (to 20 kHz; at 128 kbit/s those bytes do more good below 16 kHz). Generator and receiver both go through here.
inline bool codec3Fits(const Config& c, int kbps) { return kbps >= 128 && c.channels == 2 && c.numLayersOverride == 2; }
inline void applyCodec3(Config& c, int kbps) {
    c.version = 3;
    if (kbps >= 192) c.layerHiBandOverride[0] = c.layerHiBandOverride[1];
}

// Layered table with a 28 B base layer and totalBytes per 40 ms in three layers.
inline void applyLayeredBase28(Config& c, int totalBytes = 120, int topBand = 40) {
    kava_music_config k = toKava(c);
    if (kava_music_layered_base28(&k, totalBytes, topBand) == KAVA_OK) c = fromKava(k);
}

// Fixed per profile: a group is 40 ms (two blocks), each layer packet has an exact byte size.
struct ProfileInfo {
    int numLayers = 0;
    int layerBytes[kMaxLayers] = {};
    int layerHiBand[kMaxLayers] = {};
    int numBands = 0;
    int blockN = 0;
    int shortN = 0;
    int groupBytes = 0;  // all layers; one byte per 40 ms = 0.2 kbit/s
};
inline bool configValid(const Config& c) {
    const kava_music_config k = toKava(c);
    return kava_music_config_valid(&k) == 1;
}
inline ProfileInfo profileInfo(const Config& c) {
    const kava_music_config k = toKava(c);
    kava_music_info i{};
    if (kava_music_get_info(&k, &i) != KAVA_OK) throw std::invalid_argument("KAVA: bad music codec configuration");
    ProfileInfo p;
    p.numLayers = i.num_layers;
    for (int l = 0; l < kMaxLayers; l++) { p.layerBytes[l] = i.layer_bytes[l]; p.layerHiBand[l] = i.layer_hi_band[l]; }
    p.numBands = i.num_bands;
    p.blockN = i.block_n;
    p.shortN = i.short_n;
    p.groupBytes = i.group_bytes;
    return p;
}

using Packet = std::vector<uint8_t>;

class Encoder {
public:
    explicit Encoder(const Config& c) : pi_(profileInfo(c)) {
        const kava_music_config k = toKava(c);
        e_.reset(kava_music_encoder_create(&k));
        if (!e_) throw std::invalid_argument("KAVA: cannot create the music encoder");
    }
    // pcm: interleaved ioRate samples in [-1,1]. Returns groups[g][layer] (each packet exactly layerBytes[layer] long).
    std::vector<std::vector<Packet>> encode(const std::vector<float>& pcm) {
        std::unique_ptr<kava_music_groups, void (*)(kava_music_groups*)> g(kava_music_encode(e_.get(), pcm.data(), pcm.size()), kava_music_groups_destroy);
        if (!g) throw std::runtime_error("KAVA: music encoding failed");
        std::vector<std::vector<Packet>> out(kava_music_groups_count(g.get()), std::vector<Packet>(pi_.numLayers));
        for (size_t i = 0; i < out.size(); i++)
            for (int l = 0; l < pi_.numLayers; l++) {
                size_t len = 0;
                const uint8_t* p = kava_music_groups_packet(g.get(), i, l, &len);
                if (p) out[i][l].assign(p, p + len);
            }
        return out;
    }
    const ProfileInfo& info() const { return pi_; }
private:
    struct Del { void operator()(kava_music_encoder* e) const { kava_music_encoder_destroy(e); } };
    ProfileInfo pi_;
    std::unique_ptr<kava_music_encoder, Del> e_;
};

class Decoder {
public:
    // numSamples: frames per channel at ioRate to emit in total (-1 = everything decoded).
    explicit Decoder(const Config& c, long long numSamples = -1) : pi_(profileInfo(c)) {
        const kava_music_config k = toKava(c);
        d_.reset(kava_music_decoder_create(&k, numSamples));
        if (!d_) throw std::invalid_argument("KAVA: cannot create the music decoder");
    }
    // layers[k] empty = packet missing. A group with no layer 0 is concealed from the previous one. Appends interleaved ioRate samples.
    void decodeGroup(const std::vector<Packet>& layers, std::vector<float>& out) {
        const uint8_t* data[kMaxLayers] = {};
        size_t size[kMaxLayers] = {};
        const int n = layers.size() < (size_t)kMaxLayers ? (int)layers.size() : kMaxLayers;
        for (int l = 0; l < n; l++) { size[l] = layers[l].size(); data[l] = size[l] ? layers[l].data() : nullptr; }
        kava_music_decode_group(d_.get(), data, size, n);
        drain(out);
    }
    void finish(std::vector<float>& out) {
        kava_music_decoder_finish(d_.get());
        drain(out);
    }
    const ProfileInfo& info() const { return pi_; }
private:
    void drain(std::vector<float>& out) {
        const size_t have = kava_music_decoder_available(d_.get()), at = out.size();
        if (!have) return;
        out.resize(at + have);
        out.resize(at + kava_music_decoder_read(d_.get(), out.data() + at, have));
    }
    struct Del { void operator()(kava_music_decoder* d) const { kava_music_decoder_destroy(d); } };
    ProfileInfo pi_;
    std::unique_ptr<kava_music_decoder, Del> d_;
};

// Rational resampler (windowed sinc, centred: no delay), streaming.
class Resampler {
public:
    Resampler(int inRate, int outRate);
    void process(const double* in, size_t n, std::vector<double>& out);
    void flush(std::vector<double>& out);
private:
    void run(std::vector<double>& out, bool final);
    int in_, out_, half_;
    double fc_;
    std::vector<double> table_;
    std::vector<double> hist_;
    long long base_ = 0, total_ = 0, m_ = 0;
};

}  // namespace kaalm
}  // namespace dect2
