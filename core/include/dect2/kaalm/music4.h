// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAVA music version 4 for KAAL-M: C++ classes over the C interface of the prebuilt KAVA library (kava/include/kava.h, LICENSE-KAVA).
// Stereo at 48 kHz, 4, 8, 16, 32, 72 or 128 kbit/s; one packet of a fixed size for every 65280 frames (1.36 s). A superframe carries one or two.
#pragma once
#include "kava.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

#ifndef KAVA_HAS_MUSIC4
#define KAVA_HAS_MUSIC4 0   // cmake/kava.cmake sets it when the library has music version 4
#endif

namespace dect2::kaalm {

constexpr bool kHasMusic4 = KAVA_HAS_MUSIC4 != 0;
constexpr size_t kMusic4Frames = KAVA_MUSIC4_PACKET_FRAMES;   // of one packet
// Bytes of one packet; 0 for a bitrate without music version 4.
constexpr size_t music4PacketBytes(int kbps) { return kbps == 4 || kbps == 8 || kbps == 16 || kbps == 32 || kbps == 72 || kbps == 128 ? (size_t)kbps * 170 : 0; }

#if KAVA_HAS_MUSIC4
// Sender. Sound in, in pieces of any size, whole packets out. Making packets takes a while: a live sender uses a thread of its own.
class Music4Encoder {
public:
    explicit Music4Encoder(int kbps) : bytes_(kava_music4_packet_bytes(kbps))   // also the backup's 2 kbit/s (m2_kava.h)
       , e_(kava_music4_encoder_create(kbps)) {
        if (!e_) throw std::invalid_argument("KAVA: no music version 4 at this bitrate");
    }
    void push(const float* stereo, size_t frames) { check(kava_music4_encoder_push(e_.get(), stereo, frames)); }
    void finish() { check(kava_music4_encoder_finish(e_.get())); }
    size_t ready() const { return kava_music4_encoder_available(e_.get()); }
    // Appends the oldest ready packet; false when there is none.
    bool pull(std::vector<uint8_t>& out) {
        const size_t at = out.size();
        size_t len = 0;
        out.resize(at + bytes_);
        const int r = kava_music4_encoder_pull(e_.get(), out.data() + at, bytes_, &len);
        out.resize(at + (r == 1 ? len : 0));
        if (r < 0) check(r);
        return r == 1;
    }
private:
    static void check(int r) { if (r < 0) throw std::runtime_error("KAVA: music encoding failed"); }
    struct Del { void operator()(kava_music4_encoder* e) const { kava_music4_encoder_destroy(e); } };
    size_t bytes_;
    std::unique_ptr<kava_music4_encoder, Del> e_;
};

// Sender of a shared pool: the services' sound side by side, a set of packets out for every 1.36 s, one per service, together at most poolBytes.
class Music4Pool {
public:
    Music4Pool(int kbps, int services, size_t poolBytes) : n_(services), p_(kava_music4_pool_create(kbps, services, poolBytes)) {
        if (!p_) throw std::invalid_argument("KAVA: no shared pool for this bitrate and number of services");
    }
    // stereo[i]: service i's sound, frames frames each
    void push(const std::vector<const float*>& stereo, size_t frames) { check(kava_music4_pool_push(p_.get(), stereo.data(), frames)); }
    void finish() { check(kava_music4_pool_finish(p_.get())); }
    size_t ready() const { return kava_music4_pool_available(p_.get()); }
    // The oldest set: out[i] gets service i's packet (replaced). False when there is none.
    bool pull(std::vector<std::vector<uint8_t>>& out) {
        out.resize((size_t)n_);
        std::vector<uint8_t*> at;
        for (auto& v : out) { v.resize(KAVA_MUSIC4_POOL_MAX_BYTES); at.push_back(v.data()); }
        std::vector<size_t> len((size_t)n_, 0);
        const int r = kava_music4_pool_pull(p_.get(), at.data(), KAVA_MUSIC4_POOL_MAX_BYTES, len.data());
        for (int i = 0; i < n_; i++) out[(size_t)i].resize(r == 1 ? len[(size_t)i] : 0);
        if (r < 0) check(r);
        return r == 1;
    }
private:
    static void check(int r) { if (r < 0) throw std::runtime_error("KAVA: music encoding failed"); }
    struct Del { void operator()(kava_music4_pool* p) const { kava_music4_pool_destroy(p); } };
    int n_;
    std::unique_ptr<kava_music4_pool, Del> p_;
};

// Receiver. The sound of a packet comes with the next one, so it is always one packet (1.36 s) behind.
class Music4Decoder {
public:
    // shared: the packets of a shared pool (Music4Pool), each of its own size
    explicit Music4Decoder(int kbps, bool shared = false) : d_(shared ? kava_music4_decoder_create_shared(kbps) : kava_music4_decoder_create(kbps)) {
        if (!d_) throw std::invalid_argument("KAVA: no music version 4 at this bitrate");
    }
    // A packet that cannot be read counts as lost. False in that case.
    bool packet(const uint8_t* p, size_t n) {
        if (kava_music4_decode(d_.get(), p, n) >= 0) return true;
        lost();
        return false;
    }
    void lost() { kava_music4_decoder_lost(d_.get()); }       // nothing happens before the first good packet
    void finish() { kava_music4_decoder_finish(d_.get()); }   // the sound of the last packet
    // Appends all sound that is ready (interleaved stereo); returns the frames.
    size_t read(std::vector<float>& out) {
        const size_t n = kava_music4_decoder_available(d_.get()), at = out.size();
        out.resize(at + 2 * n);
        const size_t got = n ? kava_music4_decoder_read(d_.get(), out.data() + at, n) : 0;
        out.resize(at + 2 * got);
        return got;
    }
private:
    struct Del { void operator()(kava_music4_decoder* d) const { kava_music4_decoder_destroy(d); } };
    std::unique_ptr<kava_music4_decoder, Del> d_;
};
// How much later sound comes out of the decoder than it went into the encoder, at most, without the time to send it.
inline size_t music4DelayFrames(int kbps) { return kava_music4_delay_frames(kbps); }
#else
// The library has no music version 4: same classes, never made (kHasMusic4 is false).
class Music4Encoder {
public:
    explicit Music4Encoder(int) { throw std::invalid_argument("KAVA: this library has no music version 4"); }
    void push(const float*, size_t) {}
    void finish() {}
    size_t ready() const { return 0; }
    bool pull(std::vector<uint8_t>&) { return false; }
};
class Music4Decoder {
public:
    explicit Music4Decoder(int, bool = false) { throw std::invalid_argument("KAVA: this library has no music version 4"); }
    bool packet(const uint8_t*, size_t) { return false; }
    void lost() {}
    void finish() {}
    size_t read(std::vector<float>&) { return 0; }
};
class Music4Pool {
public:
    Music4Pool(int, int, size_t) { throw std::invalid_argument("KAVA: this library has no music version 4"); }
    void push(const std::vector<const float*>&, size_t) {}
    void finish() {}
    size_t ready() const { return 0; }
    bool pull(std::vector<std::vector<uint8_t>>&) { return false; }
};
inline size_t music4DelayFrames(int) { return 0; }
#endif

}  // namespace dect2::kaalm
