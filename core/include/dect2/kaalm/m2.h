// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M2 signal layer (lab only; format: docs/KAALM-M2.md): one 16 kbit/s station whose audio is sent twice, in two parts of every frame.
//  - full part: shaped 64 points, code 18/24. The coded bits of piece p are spread over the frames p .. p + spread - 1, so a lost frame costs every piece
//    a few bits instead of one piece all of them.
//  - backup part: 16 points, code 12/24, decodes about 9 dB lower. The backup of piece p goes out whole in frame p + spread - 1, the last frame of its
//    full part: both are there at the same moment, and a receiver that has just tuned in has the backup at once.
// A piece is what one frame brings in: 1.36 s of audio.
#pragma once
#include "dect2/kaalm/multilevel.h"
#include "dect2/kaalm/ofdm.h"
#include "dect2/kaalm/profile.h"
#include <cstdint>
#include <deque>
#include <vector>

namespace dect2::kaalm {

constexpr size_t kM2FullUsedBytes = 2984;   // of M2Format::fullBytes(): audio and pictures; the rest is zero
constexpr size_t kM2BackupBytes = 426;      // control block (kControlBytes) + 340 bytes of the backup audio

struct M2Profile {
    const char* name = "16 kbit/s, strong signal, with backup";
    int spread = 6;             // S: the frames a full piece is spread over (1 = not spread)
    int numCarriers = 261;
    int firstCarrier = 13;
    int preambleWord = 4;       // of the 16 kbit/s preamble core (docs/KAALM-LEVELS.md)
    int backupCells = 1704;
    LevelSpec full{3, 18}, backup{2, 12};
};
constexpr int kM2MaxSpread = 16;

OfdmConfig m2OfdmConfig(const M2Profile& p);

// What both ends share. Frame bits: the code bits of one frame as OfdmModulator::modulateFrame takes and OfdmFrame::llr gives them.
class M2Format {
public:
    explicit M2Format(const M2Profile& p = {});   // std::invalid_argument for a spread outside 1 .. kM2MaxSpread
    const M2Profile& profile() const { return p_; }
    const OfdmConfig& ofdm() const { return layout_.cfg(); }
    const OfdmLayout& layout() const { return layout_; }
    const MultilevelMapper& full() const { return full_; }
    const MultilevelMapper& backup() const { return backup_; }
    size_t fullBytes() const { return full_.levels()[0].infoBytes; }
    size_t backupBytes() const { return backup_.levels()[0].infoBytes; }
    // d of every frame bit: the bit at this place of piece p goes out in frame p + d, at the same place.
    const std::vector<uint8_t>& delays() const { return delay_; }
private:
    M2Profile p_;
    OfdmLayout layout_;
    MultilevelMapper full_, backup_;
    std::vector<uint8_t> delay_;
};

// Sender: the frame bits of frame 0, 1, 2 ...
class M2Sender {
public:
    explicit M2Sender(const M2Profile& p = {}) : f_(p) {}
    const M2Format& format() const { return f_; }
    // Hands in piece n (counted from 0) and gives the bits of frame n. Give a piece's backup together with its full part: the wait until frame
    // n + spread - 1 is made here. Shorter input is filled with zeros. The pieces before the first are all zeros.
    std::vector<uint8_t> next(const std::vector<uint8_t>& full, const std::vector<uint8_t>& backup);
private:
    M2Format f_;
    std::deque<std::vector<uint8_t>> pieces_;   // code bits of the last `spread` pieces, newest first
};

struct M2Piece {
    int64_t index = 0;       // the first frame given to the decoder would be the first of piece 0: the first ones out are negative
    int framesHeard = 0;     // of the `spread` frames its full part is spread over
    bool fullOk = false, backupOk = false;
    std::vector<uint8_t> full, backup;   // bytes; only right when ok
};

// Receiver: one call for every frame, in order. Each gives the piece that ends in this frame.
class M2Decoder {
public:
    explicit M2Decoder(const M2Profile& p = {}) : f_(p) {}
    const M2Format& format() const { return f_; }
    M2Piece push(const std::vector<float>& frameLlr);   // OfdmFrame::llr
    M2Piece pushMissing() { return push({}); }          // a frame that was not received: its time still passes
    void reset() { heard_.clear(); frames_ = 0; }       // after a gap of unknown length, or another station
private:
    M2Format f_;
    std::deque<std::vector<float>> heard_;   // soft bits of the last `spread` frames, newest first; empty = missing
    int64_t frames_ = 0;
};

}  // namespace dect2::kaalm
