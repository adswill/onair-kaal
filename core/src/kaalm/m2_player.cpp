// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "m2_player.h"
#include <algorithm>
#include <cmath>

namespace dect2::kaalm {

void M2Player::Track::drop(int64_t before) {
    const int64_t n = std::clamp<int64_t>(before - at, 0, (int64_t)pcm.size() / 2);
    pcm.erase(pcm.begin(), pcm.begin() + (long)(2 * n));
    at += n;
}

void M2Player::reset() {
    fullDec_.reset();
    backDec_ = nullptr;
    full_ = back_ = Track();
    on_ = false;
    playing_ = M2Sound::None;
}

void M2Player::piece(int64_t n, const uint8_t* full, const uint8_t* backup, std::vector<float>& out) {
    if (on_ && n != cur_.n + 1) {
        if (n > cur_.n && n - cur_.n - 1 <= kMaxGap) while (cur_.n + 1 < n) add(cur_.n + 1, nullptr, nullptr, out);
        else finish(out);
    }
    add(n, full, backup, out);
}

void M2Player::add(int64_t n, const uint8_t* full, const uint8_t* backup, std::vector<float>& out) {
    if (!on_ && !full && !backup) return;
    // the full sound
    if (full && !fullDec_) {
        fullDec_ = std::make_unique<Music4Decoder>(kbps_);
        full_ = {{}, n * kPiece};
    }
    if (fullDec_) {
        if (!full) fullDec_->lost();
        else if (!fullDec_->packet(full, music4PacketBytes(kbps_))) full = nullptr;
        fullDec_->read(full_.pcm);
    }
    // the backup
    if (backup && !backDec_) {
        backDec_ = codec_.decoder();
        back_ = {{}, n * kPiece};
    }
    if (backDec_) backDec_(backup, back_.pcm);

    Part p{n, full != nullptr, full ? M2Sound::Full : backup ? M2Sound::Backup : M2Sound::Lost};
    if (p.sound == M2Sound::Lost) p.full = on_ ? cur_.full : fullDec_ != nullptr;   // what was playing covers the gap
    (full ? fullPieces : backup ? backupPieces : lostPieces)++;
    if (!on_) {
        on_ = true;
        pos_ = n * kPiece;
        prev_ = cur_ = p;
        return;
    }
    play(n * kPiece - kEdge, p.full, out);
    prev_ = cur_;
    cur_ = p;
}

void M2Player::finish(std::vector<float>& out) {
    if (on_) {
        if (fullDec_) { fullDec_->finish(); fullDec_->read(full_.pcm); }
        if (backDec_) backDec_(nullptr, back_.pcm);
        play((cur_.n + 1) * kPiece, cur_.full, out);
    }
    reset();
}

// The rest of prev_ and cur_ up to sample `to`. The fades lie in the piece that has the full sound, away from its edges.
void M2Player::play(int64_t to, bool nextFull, std::vector<float>& out) {
    const bool in = prev_.full && cur_.full, end = cur_.full && nextFull;
    const int64_t start = cur_.n * kPiece;
    auto fade = [](int64_t t) { return t <= 0 ? 0.f : t >= kFade ? 1.f : (float)(0.5 - 0.5 * std::cos(3.14159265358979323846 * (double)t / (double)kFade)); };
    out.reserve(out.size() + 2 * (size_t)std::max<int64_t>(0, to - pos_));
    for (; pos_ < to; pos_++) {
        const int64_t t = pos_ - start;
        float w = in ? 1.f : 0.f;
        if (cur_.full && !in) w = fade(t - kEdge);
        if (cur_.full && !end) w = std::min(w, 1.f - fade(t - (kPiece - kEdge - kFade)));
        for (int c = 0; c < 2; c++) {
            float v = 0;
            if (w > 0) v += w == 1.f ? full_.get(pos_, c) : w * full_.get(pos_, c);
            if (w < 1) v += w == 0.f ? back_.get(pos_, c) : (1 - w) * back_.get(pos_, c);
            out.push_back(v);
        }
    }
    full_.drop(pos_);
    back_.drop(pos_);
    playing_ = cur_.sound;
}

}  // namespace dect2::kaalm
