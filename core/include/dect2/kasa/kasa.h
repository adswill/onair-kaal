// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KASA (KA Satellite): telemetry and progressive pictures for small satellites and high-altitude balloons, on the KA-NARROW modem (Balanced or Fast).
// See docs/KASA.md. Four parts:
//   packets    callsign (8 characters in 6 bits each), telemetry values (named channels, 16 bits each), a channel label, one picture chunk;
//   picture    a progressive picture: 8x8 DCT blocks sent in layers (a coarse thumbnail first, then more detail), every chunk decodable on its own,
//              in any order; a chunk that never arrives leaves that part of the picture coarser (later passes fill it in);
//   link       one burst = a carrier tone + a KA-NARROW burst. The tone lets the receiver follow a Doppler offset up to +-10 kHz and a drift up to
//              +-200 Hz/s (it finds the tone, follows its phase, and turns the whole signal back to the middle);
//   Sender / Receiver  the carousel that makes packets and the stream receiver that collects everything.
#pragma once
#include "dect2/narrow/narrow.h"
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dect2::kasa {

using narrow::cf;
using narrow::Profile;

// ---- text in 6 bits: A-Z 0-9 space - / . + % * # ( ) _ ? ! : = @ , (anything else becomes a space; lower case becomes upper case)
constexpr int kCallChars = 8, kLabelChars = 8;
std::string cleanText(const std::string& s, size_t maxChars);   // upper case, only the 6-bit characters, trailing spaces cut
void packText(const std::string& s, int chars, uint8_t* out);   // chars * 6 / 8 bytes
std::string unpackText(const uint8_t* in, int chars);

// ---- telemetry: id 0..15 are standard, 16..31 are user channels (named by a label packet), the rest are free. value = raw * scale, raw is 16 bits.
struct ChannelInfo { std::string name, unit; float scale; };
ChannelInfo channelInfo(int id);
struct Channel { uint8_t id = 0; float value = 0; };
struct Label { uint8_t id = 0; std::string name; };   // a name for a channel, up to 8 characters ("BATT V")

// ---- picture
constexpr int kMaxChunks = 255;
constexpr int kMaxBlocks8 = 32;                          // up to 256 x 256 pixels
struct PictureParams {
    int w8 = 12, h8 = 9;                                 // size in 8-pixel blocks: 96 x 72 pixels by default
    int quality = 3;                                     // 0 (smallest) .. 7 (best)
    bool colour = true;                                  // false: grey
    int width() const { return w8 * 8; }
    int height() const { return h8 * 8; }
    bool operator==(const PictureParams& o) const { return w8 == o.w8 && h8 == o.h8 && quality == o.quality && colour == o.colour; }
};
struct Chunk {
    uint8_t pid = 0;                                     // picture number (4 bits, wraps)
    uint8_t idx = 0, total = 1;                          // this chunk, and how many make the picture
    PictureParams pp;
    uint8_t layer = 0;                                   // 0 grey thumbnail, 1..3 more grey detail, 4 colour thumbnail, 5 colour detail
    uint16_t start = 0;                                  // first block of the layer in this chunk
    uint8_t count = 0;                                   // blocks in this chunk
    std::vector<uint8_t> data;                           // the coded blocks
};
struct EncodedPicture {
    PictureParams pp;
    uint8_t pid = 0;
    std::vector<Chunk> chunks;                           // in sending order: thumbnail first
    size_t bytes() const;
    bool empty() const { return chunks.empty(); }
};
// rgb: pp.width() x pp.height(), 3 bytes per pixel. chunkBytes: the coded bytes in each chunk (at least 24). Fewer than kMaxChunks chunks are made:
// the quality is lowered until the picture fits.
EncodedPicture encodePicture(const uint8_t* rgb, PictureParams pp, int chunkBytes, uint8_t pid);

class PictureAssembler {
public:
    void reset();
    bool add(const Chunk& c);                            // true when it brought something new
    bool any() const { return total_ > 0; }
    int pid() const { return pid_; }
    int have() const { return have_; }
    int total() const { return total_; }
    const std::vector<uint8_t>& map() const { return map_; }   // 1 per chunk that arrived
    PictureParams params() const { return pp_; }
    std::vector<uint8_t> render() const;                 // RGB, params().width() x height(); empty before the first chunk
private:
    int pid_ = -1, total_ = 0, have_ = 0;
    PictureParams pp_;
    std::vector<uint8_t> map_;
    struct Plane { int bw = 0, bh = 0; std::vector<int16_t> q; std::vector<uint8_t> has; };   // quantised coefficients: 64 per block; has: bit0 DC, bit1.. layers
    Plane pl_[3];
    friend struct PicAccess;
};

// ---- packets
struct Packet {
    std::string callsign;
    uint8_t seq = 0;                                     // 4 bits, counts up
    std::vector<Channel> tm;
    std::vector<Label> labels;                           // at most one
    bool hasChunk = false;
    Chunk chunk;
};
std::vector<uint8_t> pack(const Packet& p);
bool unpack(const uint8_t* d, size_t n, Packet& p);       // false: not a KASA packet

// ---- link: one burst (48 kHz complex, signal about 1 W mean over the frames including the tone)
constexpr double kToneHz = 6000.0;                       // the tone sits this far above the middle of the signal
constexpr double kToneShare = 2.0;                       // tone power / signal power
constexpr double kToneLeadSec = 0.6, kToneTailSec = 0.35;
std::vector<cf> burst(Profile p, const std::vector<uint8_t>& packet);
int packetBytes(Profile p, int frames);                   // the largest packet that fits in this many narrow frames

// ---- sending: the carousel
class Sender {
public:
    explicit Sender(Profile p, int frames = 0);          // frames 0: Balanced 2, Fast 1
    Profile profile() const { return p_; }
    int frames() const { return frames_; }
    void setCallsign(const std::string& c) { call_ = cleanText(c, kCallChars); }
    void setChannel(int id, float value);                // adds or updates a telemetry value
    void setLabel(int id, const std::string& name) { labels_[id] = cleanText(name, kLabelChars); }
    void clearChannels() { tm_.clear(); }
    // quality 0..7; the picture is cut into chunks that fill a packet. false: nothing to send (empty picture)
    bool setPicture(const uint8_t* rgb, PictureParams pp);
    void clearPicture() { pic_ = EncodedPicture(); cursor_ = 0; }
    int tmEvery = 3;                                      // a telemetry packet after this many picture packets
    std::vector<uint8_t> nextPacket();
    std::vector<cf> nextBurst() { return burst(p_, nextPacket()); }
    const EncodedPicture& picture() const { return pic_; }
    int chunkBytes() const { return chunkBytes_; }
    double burstSeconds() const;                         // air time of one burst, tone and gaps included
    double picturePassSeconds() const;                   // one whole round of the picture chunks, telemetry packets included
private:
    Profile p_;
    int frames_;
    std::string call_ = "N0CALL";
    std::vector<Channel> tm_;
    std::map<int, std::string> labels_;
    EncodedPicture pic_;
    int chunkBytes_ = 0;
    uint8_t pid_ = 0, seq_ = 0;
    size_t cursor_ = 0, tmCursor_ = 0, labelCursor_ = 0;
    int sinceTm_ = 1000;
};

// ---- receiving
struct TmRow { uint8_t id = 0; std::string name, unit; float value = 0; double ageSec = 0; };
struct View {
    bool on = false;                                     // something was decoded
    bool locked = false;                                 // a tone is being followed now
    std::string callsign;
    std::vector<TmRow> tm;                               // by id
    int packets = 0;                                     // good packets
    Profile profile = Profile::Balanced;
    float snrDb = 0;
    double offsetHz = 0, driftHzPerSec = 0;              // of the last burst, from the tone
    PictureParams pp;
    int pid = -1, have = 0, total = 0;
    std::vector<uint8_t> chunkMap;
    std::vector<uint8_t> rgb;                            // the picture so far
    int pictureRev = 0;                                  // changes when the picture does
};

class Receiver {
public:
    Receiver();
    ~Receiver();
    void push(const cf* x, size_t n);                    // 48 kHz complex, any block size
    void clear();                                        // forgets everything received
    View view() const;
    int pictureRev() const;
    int packets() const;                                 // good packets so far (cheap: no picture is rendered)
    // the tracker alone, for tests and tools: the Doppler of the tone now
    bool locked() const;
    double offsetHz() const;
    double driftHzPerSec() const;
    struct Impl;
private:
    std::unique_ptr<Impl> p_;
};

}  // namespace dect2::kasa
