// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-HF: messages and files over a one-way broadcast. An item (a text or a file) is cut into K symbols of 20 bytes and sent as an endless
// stream of symbols: first the K pieces themselves, then mixes (XOR) of a pseudo-random half of them. Any K + a few different symbols rebuild
// the item, whichever ones they are, so a listener may tune in at any moment, lose bursts, and hear parts at different speeds.
//
// Item bytes: [type 0 text, 1 file][callsign: length, bytes][station name: length, bytes][file name: length, bytes]
//             [data length, 4 bytes][data][CRC-32 of everything before], zero padded to K x 20. Numbers are big-endian.
// Packet (one per KAAL-HF frame, so a lost frame costs only itself): [0x10 = version 1][item id, 2][K, 2][first symbol, 2][symbols, 20 bytes
//   each, following numbers], zero padded to the frame's payload. The id is the CRC-32's low 16 bits. The last frame of a burst stays one
//   byte short of full, or the modem would add a frame for its end mark; every speed has that byte to spare.
// Symbol e < K is piece e. Symbol e >= K is the XOR of the pieces p whose bit is set in symbolMix().
#pragma once
#include "dect2/kaalhf/kaalhf.h"
#include <memory>
#include <string>

namespace dect2::kaalhf {

constexpr int kSymbolBytes = 20, kPacketHeader = 7;
constexpr size_t kMaxItemBytes = 64 * 1024;     // a receiver takes nothing larger

struct Item {
    enum class Type { Text = 0, File = 1 };
    Type type = Type::Text;
    std::string callsign, station, name;        // name: the file's
    std::vector<uint8_t> data;                  // text: UTF-8
    std::string text() const { return std::string(data.begin(), data.end()); }
};
uint32_t crc32(const uint8_t* p, size_t n);
std::vector<uint8_t> packItem(const Item& it);                       // padded to whole symbols; strings are cut to 255 bytes
bool unpackItem(const std::vector<uint8_t>& bytes, Item& out);       // false: damaged
void symbolMix(uint16_t id, int K, int e, std::vector<uint64_t>& bits);   // which pieces symbol e holds, bit p of word p / 64

int symbolsPerFrame(Speed s);
double frameSeconds(Speed s);                   // air time of one frame (about; crackles included)

// Sender: the endless packets of up to two items. A message goes out first and whole, then has a quarter of the frames beside a file.
class Carousel {
public:
    void set(const std::vector<Item>& items);   // replaces what is sent; an item that stays the same carries on where it was
    bool empty() const { return items_.empty(); }
    // The data of one burst of `frames` frames (for KaalHfModulator::modulate).
    std::vector<uint8_t> burst(Speed s, int frames);
    size_t symbols(size_t item) const { return item < items_.size() ? items_[item].K : 0; }
    uint64_t sent(size_t item) const { return item < items_.size() ? items_[item].next : 0; }   // symbols sent so far
private:
    struct One { std::vector<uint8_t> bytes; uint16_t id = 0; int K = 0; uint64_t next = 0; };
    std::vector<uint8_t> packet(One& o, Speed s);
    std::vector<One> items_;
    uint64_t frame_ = 0;
};
int burstFrames(Speed s);                       // frames per burst: 20 .. 40 s of air

// Receiver: frames' payloads in, items out.
class Collector {
public:
    Collector();
    ~Collector();
    struct Progress { uint16_t id = 0; int have = 0, need = 0; bool done = false; uint64_t lastSeen = 0; };
    // Returns true when the payload was a packet of ours. `done` gets the item when this packet completed it (once per item).
    bool add(const std::vector<uint8_t>& payload, std::shared_ptr<const Item>& done);
    std::vector<Progress> progress() const;     // newest first, at most kKeep
    void clear();
    static constexpr size_t kKeep = 6;
private:
    struct Work;
    std::vector<std::unique_ptr<Work>> work_;   // newest first
    uint64_t count_ = 0;
};

}  // namespace dect2::kaalhf
