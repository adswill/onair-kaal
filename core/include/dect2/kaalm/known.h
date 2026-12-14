// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
//
// Known bits: a piece that does not decode is tried again with the bytes the receiver can tell beforehand set as known. Those are the control block (the last good
// one moved on) and the picture records (the ones received before; the carousel repeats them). They are worth most where MultilevelMapper puts them.
// A part is only guessed when the soft bits of the piece speak for it and no code block that did decode speaks against it, so a wrong guess hardly ever costs a
// decode; and a result only counts when every code block and the checksums inside agree.
#pragma once
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/multilevel.h"
#include <array>
#include <cstdint>
#include <map>
#include <vector>

namespace dect2::kaalm {

class KnownBits {
public:
    // What lies where in the bytes of a level.
    struct Places {
        bool control = false;             // a full control block at the start
        size_t bytes = 0;                 // of the piece, 0: the whole level. The code may hold a byte more, which is sent as zero
        size_t sealAt = 0;                // where the checksum of the whole piece lies (sealPiece), 0: it has none. Nobody can tell it beforehand
        bool zeros = false;               // a piece of nothing but zeros has no checksum and is right (M2)
        std::vector<size_t> pictures;     // picture records
        size_t zerosFrom = 0, zerosTo = 0;
    };
    static constexpr int kMaxGuesses = 2;   // decodes per piece, at most

    // superframeSeconds and lead: the clock in the control block of superframe n says floor((n + lead) * superframeSeconds) after the sender's start.
    explicit KnownBits(double superframeSeconds = 0, int lead = 0) : seconds_(superframeSeconds), lead_(lead) {}

    // What was received, checksum and all. at: superframes since any fixed moment, about.
    void control(int slot, const uint8_t* block, double at);
    void picture(const uint8_t* record);

    // Tries again what failed of d, whose soft bits are llr. False: d is as it was. at: as above, for this piece.
    bool decode(const MultilevelMapper& m, const std::vector<float>& llr, const Places& w, int slot, double at, MultilevelMapper::LevelDecode& d) const;

    // Is this decoded piece what was sent, as far as its checksum can tell? Puts back the bytes the checksum took (openPiece).
    static bool open(const Places& w, std::vector<uint8_t>& bytes);

    // The guess alone: value and mask (bits that are sure) of every byte of the level. everything: also what changes from one superframe to the next.
    struct Guess { std::vector<uint8_t> value, mask; };
    Guess guess(const MultilevelMapper& m, const std::vector<float>& llr, const Places& w, int slot, double at, const MultilevelMapper::LevelDecode& d, bool everything) const;

private:
    static constexpr size_t kChunk = 36, kMaxChunks = 256, kMaxRecords = 2048;   // metadata chunk with its header; what is kept of each
    using Chunk = std::array<uint8_t, kChunk>;
    using Record = std::array<uint8_t, kPictureRecordBytes>;
    struct Slot {
        std::array<uint8_t, kControlBytes> last{};
        double at = 0;
        std::vector<Chunk> chunks;
        size_t oldestChunk = 0;
    };
    double seconds_;
    int lead_;
    std::map<int, Slot> slots_;
    std::vector<Record> records_;
    size_t oldestRecord_ = 0;
};

}  // namespace dect2::kaalm
