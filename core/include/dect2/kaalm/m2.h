// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M2 signal layer (format: docs/KAALM-M2.md; Generator and KaalmReceiver know it as ProtectionLevel::StrongBackup): one 16 kbit/s station whose audio is sent twice, in two parts of every frame.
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
#include <functional>
#include <vector>

namespace dect2::kaalm {

constexpr size_t kM2FullUsedBytes = 2984;   // of M2Format::fullBytes(): audio and pictures; the rest is zero
constexpr size_t kM2BackupAudioBytes = 340; // one packet of the backup audio: 2 kbit/s
constexpr size_t kM2BackupBytes = kControlBytes + kM2BackupAudioBytes;   // 426
constexpr uint32_t kM2Seed = 0x4b414d32u;   // "KAM2": pilots and outer preamble carriers. Part of the signal format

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

// C/N in the signal's own width from which each sound plays (docs/KAALM-M2.md)
constexpr double kM2FullNeedDb = 15.5, kM2BackupNeedDb = 7.0;

OfdmConfig m2OfdmConfig(const M2Profile& p);
// The signal as a row of the profile table: what profileWithLevel(16 kbit/s, ProtectionLevel::StrongBackup) gives.
BroadcastProfile m2BroadcastProfile(const M2Profile& p = {});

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

// The checksum of a backup on the air covers all of it, where a plain control block's covers the block alone: the code by itself lets neighbours of what was sent
// through near its limit, and nothing else protects the sound. seal: put it into a backup that starts with a packed control block. open: check it and put the
// control block's own one back; false: the piece is wrong. The zeros before a sender's first piece have none and are taken as they are. kM2BackupBytes each.
void sealM2Backup(uint8_t* backup);
bool openM2Backup(uint8_t* backup);
// The same for any piece of n bytes whose checksum lies at byte `at`: a whole superframe of a service (behind its control block), or the full part of M2, where it
// takes the first two of the spare bytes (kM2FullUsedBytes). open puts back the checksum of the bytes before it, which is what a control block has.
void sealPiece(uint8_t* d, size_t n, size_t at);
bool openPiece(uint8_t* d, size_t n, size_t at);

// Sender: the frame bits of frame 0, 1, 2 ...
class M2Sender {
public:
    explicit M2Sender(const M2Profile& p = {}) : f_(p) {}
    const M2Format& format() const { return f_; }
    // Hands in piece n (counted from 0) and gives the bits of frame n. Give a piece's backup together with its full part: the wait until frame
    // n + spread - 1 is made here. Shorter input is filled with zeros. The pieces before the first are all zeros.
    std::vector<uint8_t> next(const std::vector<uint8_t>& full, const std::vector<uint8_t>& backup);
    // The pieces that are still on their way: another sender of the same profile that gets them goes on without a join. Empty: at the start.
    using State = std::deque<std::vector<uint8_t>>;
    const State& state() const { return pieces_; }
    void setState(const State& s);   // std::invalid_argument when it is another profile's
private:
    M2Format f_;
    State pieces_;   // code bits of the last `spread` pieces, newest first
};

struct M2Piece {
    int64_t index = 0;       // the first frame given to the decoder would be the first of piece 0: the first ones out are negative
    int framesHeard = 0;     // of the `spread` frames its full part is spread over
    bool fullOk = false, backupOk = false;
    std::vector<uint8_t> full, backup;   // bytes; only right when ok, the backup as far as the code can tell: openM2Backup() says the rest
};

// Receiver: one call for every frame, in order. Each gives the piece that ends in this frame.
class M2Decoder {
public:
    explicit M2Decoder(const M2Profile& p = {}) : f_(p) {}
    const M2Format& format() const { return f_; }
    // What to do with a full part or a backup (second argument true) that failed: known.h.
    using Again = std::function<void(const MultilevelMapper&, bool backup, const std::vector<float>& levelLlr, MultilevelMapper::LevelDecode&)>;
    void setAgain(Again a) { again_ = std::move(a); }
    // frameLlr: OfdmFrame::llr. backup: what backupOf() gave for this frame, when it was asked before.
    M2Piece push(const std::vector<float>& frameLlr, const M2Piece* backup = nullptr);
    // Only the backup in this frame (backup, backupOk), without taking the frame: its control block says where the frame belongs.
    M2Piece backupOf(const std::vector<float>& frameLlr) const;
    M2Piece pushMissing() { return push({}); }          // a frame that was not received: its time still passes
    void reset() { heard_.clear(); frames_ = 0; }       // after a gap of unknown length, or another station
private:
    M2Format f_;
    std::deque<std::vector<float>> heard_;   // soft bits of the last `spread` frames, newest first; empty = missing
    int64_t frames_ = 0;
    Again again_;
    MultilevelMapper::LevelDecode decode(const MultilevelMapper& m, bool backup, const std::vector<float>& frameLlr) const;
};

// The codec of the backup audio, 2 kbit/s: the signal layer and the receiver take its packets as they are. Each function made by encoder() or decoder() is one
// run of sound and keeps its own state.
struct M2BackupCodec {
    // 65280 stereo frames (1.36 s, 48 kHz) in, one packet of kM2BackupAudioBytes out.
    using Encode = std::function<std::vector<uint8_t>(const float* stereo)>;
    // One call per packet, in order; nullptr = lost, or after the last one. Appends stereo sound at the level of the original, whose first frame is the first one
    // of the first packet. All but the last 40 ms of a packet's sound must be there once the next call returns.
    using Decode = std::function<void(const uint8_t* packet, std::vector<float>& stereo)>;
    std::function<Encode()> encoder;
    std::function<Decode()> decoder;
};

// What is heard of a piece.
enum class M2Sound : uint8_t { None, Full, Backup, Lost };

}  // namespace dect2::kaalm
