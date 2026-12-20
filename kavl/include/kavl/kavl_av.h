// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL audio/video layer: codec units (AV1 temporal units, Opus packets) as packets in the byte stream the PHY code words carry. No codec lives here.
//
// Packet: type 1 | stream 1 (the service, 0 .. 7; 7 = the station itself) | flags 1 | pts (ms) 2 or 4 | length 1-4 (7 bits per byte, the high bit says more follow, low bits first) | data |
//         CRC-16 2 (over everything before it), big endian. Video and audio packets carry only the low 16 bits of the pts (flags bit 1 = 0): 9 bytes
//         of overhead for a video unit of 128..16383 bytes (the receiver puts the high bits back from the last full pts; the code words have their own
//         CRC-32). Every other type has the full 32-bit pts (flags bit 1 = 1) and the receiver holds the first video and audio packets until it has seen
//         one (the audio config comes first and every kConfigEveryMs).
// Types: 1 video (one AV1 temporal unit; the encoder repeats the sequence header in every key frame, so a receiver can join at any key frame),
//        2 audio (one Opus packet), 3 audio config (the OpusHead of the stream, sent at the start and every kConfigEveryMs), 4 clock (8 bytes: the
//        transmitter's wall clock in ms, Unix time, 6 bytes, at the moment the video unit with this pts came out of its encoder; every kClockEveryMs, live only;
//        a receiver on a clock that matches shows the delay from it). 5 station, 6 service, 7 guide, 8 image: the station's information (kavl_station.h; their pts is a revision, not a time). Type 0 = padding to the end of the code word. Flags: bit 0 = key frame, bit 1 = full pts.
// Code word payload: a 2-byte big-endian offset of the first packet that starts in it (0xFFFF = none), then stream bytes; packets run on from code word
// to code word. After a lost code word the receiver drops the packet in progress and resumes at the next offset.
// With erasure protection (kavl_fec.h, the header's fec field) each group of frames ends with parity frames; the receiver rebuilds up to that
// many lost frames (or the same number of lost code words) of each group before it reads the packets.
#pragma once
#include "kavl/kavl_rx.h"
#include <cstdint>
#include <deque>
#include <vector>

namespace kavl::av {

enum : uint8_t { kVideo = 1, kAudio = 2, kAudioConfig = 3, kClock = 4, kStation = 5, kService = 6, kGuide = 7, kImage = 8 };
constexpr uint8_t kFlagKey = 1, kFlagFullPts = 2;
constexpr uint8_t kMaxType = kImage;   // the highest packet type (a lower first byte than this is not a type: lost sync)
constexpr size_t kOverhead = 9;        // a video unit of 128..16383 bytes (3 + 2 pts + 2 length + CRC-16 2); 8 under 128 bytes
constexpr uint32_t kConfigEveryMs = 2000, kClockEveryMs = 1000;   // the audio config (a key frame comes every 2 s on the 10 dB and 16 dB profiles) and the clock
bool fullPts(uint8_t type);   // the types that carry the full 32-bit pts
constexpr uint8_t kStationService = 7;   // the stream value of packets about the station as a whole
constexpr size_t kMaxPacket = 4u << 20;

struct Packet {
    uint8_t type = 0, stream = 0;   // stream: the service, 0 .. 7
    bool key = false;
    uint32_t ptsMs = 0;
    std::vector<uint8_t> data;
};
std::vector<uint8_t> serialize(const Packet& p);
// A clock packet (type 4) for the pts and the wall clock (ms, Unix time); readClock is false for any other packet.
Packet clockPacket(uint32_t ptsMs, int64_t wallMs);
bool readClock(const Packet& p, int64_t& wallMs);

class Muxer {
public:
    // fecIdx: erasure protection profile (kavl_fec.h, 0 = none); the transmitter puts the same value in the frame header.
    explicit Muxer(const Modcod& m, int fecIdx = 0) : m_(m), fec_(fecIdx) {}
    void push(const Packet& p);
    // Bytes and code words waiting, and whether a whole frame of them is ready.
    size_t pending() const { return q_.size() + cwq_.size(); }
    bool frameReady();
    // The next frame payload (framePayloadBytes); padded data code words when not enough is waiting.
    std::vector<uint8_t> takeFrame(bool flush = false);
    int fec() const { return fec_; }
private:
    std::vector<uint8_t> dataCell(bool flush);
    void addData(std::vector<uint8_t> cw);
    void fill();
    const Modcod& m_;
    int fec_;
    std::deque<uint8_t> q_;
    std::deque<size_t> starts_;   // stream positions of packet starts
    size_t pos_ = 0;              // stream position of q_.front()
    std::deque<std::vector<uint8_t>> cwq_;      // code words ready to go out (data and parity)
    std::vector<std::vector<uint8_t>> group_;   // data code words of the open protection group
};

class Demuxer {
public:
    struct Stats { long codeWords = 0, lost = 0, recovered = 0, packets = 0, badPackets = 0, resyncs = 0; };
    void pushFrame(const RxFrame& f);
    void flush();   // the last protection group (end of a recording)
    std::vector<Packet> take();
    const Stats& stats() const { return st_; }
private:
    void codeWord(const uint8_t* d, size_t n);
    void parse();
    uint32_t extendPts(uint32_t low) const;
    void finishGroup(bool atEnd = false);
    long group_ = -1;
    int lastPos_ = -1;   // the last place of the open group that arrived
    int groupFec_ = 0, groupBlocks_ = 1;
    size_t cellSize_ = 0;
    std::vector<std::vector<uint8_t>> cells_;
    bool sync_ = false;
    int lastSeq_ = -1;
    std::vector<uint8_t> cur_;
    std::vector<Packet> out_, held_;   // held_: video and audio packets before the first full pts (their pts is still the short one)
    uint32_t ptsRef_ = 0;
    bool ptsKnown_ = false;
    Stats st_;
};

}  // namespace kavl::av
