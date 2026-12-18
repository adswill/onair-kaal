// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kaan_data.h"
#include "picture_prep.h"
#include <algorithm>
#include <chrono>

namespace kaalapp {

std::vector<uint8_t> kaanPicture(const std::vector<uint8_t>& image) {
    if (image.empty()) return {};
    int w = 0, h = 0;
    uint8_t* px = decodeReceived(image.data(), image.size(), w, h);
    if (!px) return {};
    Bitmap src;
    src.w = w; src.h = h; src.px.assign(px, px + (size_t)w * (size_t)h * 4);
    freeDecoded(px);
    const Bitmap small = resample(src, cropRect(w, h, kKaanPicW, kKaanPicH), kKaanPicW, kKaanPicH);
    std::vector<uint8_t> j;
    for (int q = 70; q >= 10; q -= 5) {
        j = encodeJpeg(small, q);
        if (!j.empty() && j.size() <= (size_t)kKaanPicBytes) break;
    }
    if (j.size() > (size_t)kKaanPiece * 255) j.clear();
    return j;
}

void KaanDataSender::set(const std::string& name, const std::string& callsign, const std::string& song, uint64_t pictureKey, const std::vector<uint8_t>& jpeg) {
    name_ = name.substr(0, 120); callsign_ = callsign.substr(0, 16);
    if (song != song_) { song_ = song.substr(0, 250); songNew_ = true; }
    if (pictureKey != picKey_ || jpeg.empty() != jpeg_.empty()) {
        picKey_ = pictureKey;
        jpeg_ = jpeg.size() <= (size_t)kKaanPiece * 255 ? jpeg : std::vector<uint8_t>();
        if (!picId_) picId_ = (uint16_t)(std::chrono::system_clock::now().time_since_epoch() / std::chrono::seconds(1));
        picId_++;
        piece_ = 0;
    }
}

void KaanDataSender::setAlert(const Alert& want) {
    Alert a = want; a.text = alertText(a.text);
    if (a == alert_) return;
    if (!a.active() && !alert_.active()) { alert_ = a; return; }   // only the text of an alert not sent yet
    alert_ = a; alertNew_ = true; alertSent_ = true;
    if (!a.active()) alertEndAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(kAlertEndSeconds);
}

std::vector<uint8_t> KaanDataSender::next() {
    std::vector<uint8_t> p;
    const auto text = [&p](uint8_t kind, const std::string& s) { p.push_back(kind); p.insert(p.end(), s.begin(), s.end()); };
    const bool alertOn = alertSent_ && (alert_.active() || std::chrono::steady_clock::now() < alertEndAt_);
    if (alertNew_ || (alertOn && ++alertTurn_ % 3 == 0)) {
        alertNew_ = false;
        p = {kKaanPacketAlert, (uint8_t)alert_.kind};
        const std::string t = alert_.active() ? alert_.text : std::string();
        p.insert(p.end(), t.begin(), t.end());
        return p;
    }
    if (songNew_) { songNew_ = false; text(kKaanPacketSong, song_); return p; }
    const int pieces = (int)((jpeg_.size() + kKaanPiece - 1) / kKaanPiece);
    const int turn = turn_++ % 6;   // 0 the station, 1 the song, 2..5 the picture
    if (turn == 0 || (pieces == 0 && turn != 1)) { text(kKaanPacketStation, name_ + "\x1F" + callsign_); return p; }
    if (turn == 1) { text(kKaanPacketSong, song_); return p; }
    const int i = piece_++ % pieces;
    const size_t at = (size_t)i * kKaanPiece, n = std::min((size_t)kKaanPiece, jpeg_.size() - at);
    p = {kKaanPacketPicture, (uint8_t)(picId_ >> 8), (uint8_t)picId_, (uint8_t)pieces, (uint8_t)i};
    p.insert(p.end(), jpeg_.begin() + (long)at, jpeg_.begin() + (long)(at + n));
    return p;
}

void KaanDataReceiver::reset() { *this = KaanDataReceiver(); }

bool KaanDataReceiver::take(const std::vector<uint8_t>& p) {
    if (p.empty()) return false;
    const std::string s(p.begin() + 1, p.end());
    switch (p[0]) {
    case kKaanPacketStation: {
        const size_t cut = s.find('\x1F');
        name = s.substr(0, cut);
        callsign = cut == std::string::npos ? std::string() : s.substr(cut + 1);
        return true;
    }
    case kKaanPacketSong: song = s; return true;
    case kKaanPacketAlert: {
        if (p.size() < 2 || p[1] > (uint8_t)AlertKind::Announcement) return false;
        alert.kind = (AlertKind)p[1];
        alert.text = alert.active() ? alertText(std::string(p.begin() + 2, p.end())) : std::string();
        return true;
    }
    case kKaanPacketPicture: {
        if (p.size() < 6) return false;
        const uint16_t id = (uint16_t)(p[1] << 8 | p[2]);
        const int pieces = p[3], i = p[4];
        if (pieces == 0 || i >= pieces) return false;
        if (id == pictureId && !picture.empty()) return true;   // have it already
        if (id != building_ || (int)pieces_.size() != pieces) { building_ = id; pieces_.assign((size_t)pieces, {}); have_.assign((size_t)pieces, false); }
        pieces_[(size_t)i].assign(p.begin() + 5, p.end());
        have_[(size_t)i] = true;
        if (std::find(have_.begin(), have_.end(), false) != have_.end()) return true;
        picture.clear();
        for (const auto& x : pieces_) picture.insert(picture.end(), x.begin(), x.end());
        pictureId = id; pictureSeq++;
        pieces_.clear(); have_.clear(); building_ = 0;
        return true;
    }
    default: return false;
    }
}

}  // namespace kaalapp
