// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).
#include "kava_sound.h"
#include "kava.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace kavasound {

std::vector<uint8_t> config(int kbit) { return {'K', 'A', 'V', 'A', 'M', 4, static_cast<uint8_t>(kbit)}; }

int configKbit(const std::vector<uint8_t>& c) {
    if (c.size() < 7 || std::memcmp(c.data(), "KAVAM", 5) || c[5] != 4) return 0;
    return kava_music4_packet_bytes(c[6]) ? c[6] : 0;
}

bool available() {
    kava_music4_encoder* e = kava_music4_encoder_create(16);
    kava_music4_encoder_destroy(e);
    return e != nullptr;
}

Encoder::Encoder(int kbit) : kbit_(kbit) {
    e_ = kava_music4_encoder_create(kbit);
}
Encoder::~Encoder() { kava_music4_encoder_destroy(e_); }

void Encoder::push(const float* pcm, size_t frames) {
    if (e_ && frames) kava_music4_encoder_push(e_, pcm, frames);
}
void Encoder::finish() {
    if (e_) kava_music4_encoder_finish(e_);
}

std::vector<kavl::av::Packet> Encoder::take() {
    std::vector<kavl::av::Packet> out;
    if (!e_) return out;
    std::vector<uint8_t> buf(KAVA_MUSIC4_MAX_PACKET_BYTES);
    size_t len = 0;
    while (kava_music4_encoder_pull(e_, buf.data(), buf.size(), &len) == 1) {
        kavl::av::Packet p;
        p.type = kavl::av::kAudio;
        p.ptsMs = static_cast<uint32_t>(std::llround(static_cast<double>(packets_++) * kPacketMs));
        p.data.assign(buf.begin(), buf.begin() + static_cast<long>(len));
        out.push_back(std::move(p));
    }
    return out;
}

bool encodeFile(const std::string& path, int kbit, std::vector<kavl::av::Packet>& out, std::string& err) {
    Encoder e(kbit);
    if (!e.ok()) {
        err = "the KAVA library could not start its encoder";
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        err = "no sound file";
        return false;
    }
    std::vector<float> buf(48000 * 2);
    size_t n;
    while ((n = std::fread(buf.data(), sizeof(float) * 2, buf.size() / 2, f)) > 0) e.push(buf.data(), n);
    std::fclose(f);
    e.finish();
    out = e.take();
    return true;
}

Decoder::Decoder(int kbit) : kbit_(kbit) {
    d_ = kava_music4_decoder_create(kbit);
}
Decoder::~Decoder() { kava_music4_decoder_destroy(d_); }

std::vector<Decoder::Chunk> Decoder::decode(const kavl::av::Packet& p) {
    std::vector<Chunk> out;
    if (!d_) return out;
    auto drain = [&](double pts) {
        Chunk c;
        c.ptsMs = pts;
        const size_t n = kava_music4_decoder_available(d_);
        c.pcm.resize(n * 2);
        c.pcm.resize(kava_music4_decoder_read(d_, c.pcm.data(), n) * 2);
        if (!c.pcm.empty()) out.push_back(std::move(c));
    };
    if (have_) {
        if (p.ptsMs + kPacketMs / 2 < lastPts_) {   // the time line went back: a new stream
            kava_music4_decoder_destroy(d_);
            d_ = kava_music4_decoder_create(kbit_);
            have_ = false;
        } else {
            for (double t = lastPts_ + kPacketMs; t + kPacketMs / 2 < p.ptsMs; t += kPacketMs) {   // lost packets: the gap is covered
                kava_music4_decoder_lost(d_);
                drain(pendingPts_);
                pendingPts_ = t;
            }
        }
    }
    if (kava_music4_decode(d_, p.data.data(), p.data.size()) < 0) kava_music4_decoder_lost(d_);
    if (have_) drain(pendingPts_);
    have_ = true;
    lastPts_ = p.ptsMs;
    pendingPts_ = p.ptsMs;
    return out;
}

std::vector<Decoder::Chunk> Decoder::finish() {
    std::vector<Chunk> out;
    if (!d_ || !have_) return out;
    kava_music4_decoder_finish(d_);
    Chunk c;
    c.ptsMs = pendingPts_;
    const size_t n = kava_music4_decoder_available(d_);
    c.pcm.resize(n * 2);
    c.pcm.resize(kava_music4_decoder_read(d_, c.pcm.data(), n) * 2);
    if (!c.pcm.empty()) out.push_back(std::move(c));
    have_ = false;
    return out;
}

}  // namespace kavasound
