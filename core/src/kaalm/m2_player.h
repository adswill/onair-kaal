// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sound of KAAL-M2 (m2.h): every piece comes as a full packet (KAVA music version 4) and a backup packet. One sound out of both, whichever is there.
// Both decoders run beside each other on the same clock: sample n of either is sample n of the song. The full sound of a piece is only complete when the next
// piece is there, so everything is played that much later and a change between the two needs no jump.
#pragma once
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/music4.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace dect2::kaalm {

class M2Player {
public:
    explicit M2Player(const M2BackupCodec& codec, int kbps = 16) : codec_(codec), kbps_(kbps) {}   // kbps: of the full sound
    // Piece number n: its packets, nullptr for one that did not come (backup: nor one that nothing here can decode). Appends the sound that is ready, interleaved
    // stereo. Up to kMaxGap pieces in between count as lost; after another jump it starts anew. Nothing is played before the first piece with sound.
    void piece(int64_t n, const uint8_t* full, const uint8_t* backup, std::vector<float>& out);
    // The programme ends here: the rest of its sound.
    void finish(std::vector<float>& out);
    void reset();
    M2Sound playing() const { return playing_; }   // of the piece whose sound came out last
    uint64_t fullPieces = 0, backupPieces = 0, lostPieces = 0;
    static constexpr int kMaxGap = 10;
private:
    static constexpr int64_t kPiece = (int64_t)kMusic4Frames;
    // Next to a lost packet the full sound is wrong for up to 40 ms on both sides (the packets overlap there): the fade stays clear of it.
    static constexpr int64_t kEdge = 1920, kFade = 1920;
    struct Track {   // decoded sound from sample `at` of the song on
        std::vector<float> pcm;
        int64_t at = 0;
        float get(int64_t frame, int ch) const {
            const int64_t i = 2 * (frame - at) + ch;
            return i < 0 || i >= (int64_t)pcm.size() ? 0.f : pcm[(size_t)i];
        }
        void drop(int64_t before);
    };
    struct Part { int64_t n = 0; bool full = false; M2Sound sound = M2Sound::None; };
    M2BackupCodec codec_;
    int kbps_;
    std::unique_ptr<Music4Decoder> fullDec_;
    M2BackupCodec::Decode backDec_;
    Track full_, back_;
    Part prev_, cur_;      // cur_: the newest piece, its sound is not out yet
    bool on_ = false;
    int64_t pos_ = 0;      // the next sample to play
    M2Sound playing_ = M2Sound::None;
    void add(int64_t n, const uint8_t* full, const uint8_t* backup, std::vector<float>& out);
    void play(int64_t to, bool nextFull, std::vector<float>& out);
};

}  // namespace dect2::kaalm
