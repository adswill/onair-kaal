// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: KAVA music sound (third_party/kava, version 4: 4, 8, 16 or 32 kbit/s stereo, 48 kHz, one packet of fixed size per 1.36 s).
// On the air the stream's audio config packet (kavl_av.h type 3) is "KAVA" 'M' 4 kbit instead of an OpusHead, and each audio packet is one
// KAVA packet with the pts of its first sample. The decoder gives a packet's sound once the next packet has come, so a receiver waits about
// three seconds (two packets and the sending) before it plays; video waits with it to stay in step.
#pragma once
#include "kavl/kavl_av.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct kava_music4_encoder;
struct kava_music4_decoder;

namespace kavasound {

constexpr double kPacketMs = 1360.0;   // KAVA_MUSIC4_PACKET_FRAMES at 48 kHz

std::vector<uint8_t> config(int kbit);
int configKbit(const std::vector<uint8_t>& cfg);   // 0: not a KAVA config (an OpusHead, empty)
bool available();                                  // the library is the one this build expects and can encode

// Sound being made: push 48 kHz stereo interleaved floats, take the finished audio packets (pts from the first sample pushed).
class Encoder {
public:
    explicit Encoder(int kbit);
    ~Encoder();
    bool ok() const { return e_ != nullptr; }
    void push(const float* pcm, size_t frames);
    void finish();
    std::vector<kavl::av::Packet> take();
private:
    ::kava_music4_encoder* e_ = nullptr;
    int kbit_;
    long long packets_ = 0;
};

// A whole file of 48 kHz stereo f32 (little endian) into packets; false with err set when it cannot.
bool encodeFile(const std::string& f32Path, int kbit, std::vector<kavl::av::Packet>& out, std::string& err);

// Sound being played: packets in order; each decode may give the sound of the packet before (pts, frames).
class Decoder {
public:
    explicit Decoder(int kbit);
    ~Decoder();
    bool ok() const { return d_ != nullptr; }
    struct Chunk {
        double ptsMs = 0;
        std::vector<float> pcm;   // interleaved stereo
    };
    // One received packet; a gap in the pts is covered for each missing packet. Returns the finished sound, if any.
    std::vector<Chunk> decode(const kavl::av::Packet& p);
    // The stream has ended (no more packets): gives the sound of the last packets, which otherwise stays inside the decoder. The next packet starts a new stream.
    std::vector<Chunk> finish();
private:
    ::kava_music4_decoder* d_ = nullptr;
    int kbit_;
    bool have_ = false;
    double lastPts_ = 0, pendingPts_ = 0;
};

}  // namespace kavasound
