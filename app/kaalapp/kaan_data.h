// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// onair-kaal: what KAAN stereo carries next to the sound: the station's name, the song playing and a small picture. The KAAN library sends
// packets of up to 255 bytes at about 48 bytes a second (kaan::StereoModulator::sendPacket); this decides what goes in them and puts them
// back together.
//
// A packet starts with its kind: 1 the station (name, 0x1F, callsign), 2 the song, 3 a piece of the picture (id high, id low, pieces,
// this piece, up to kKaanPiece bytes of JPEG), 4 the station's alert (alert.h: its kind, then the text; kind 0 ends it). An alert goes
// out at once and then as every third packet while it lasts; its end goes out the same way for kAlertEndSeconds. The name and the song go out after every four pieces of the picture, so a receiver
// that tunes in has them within about 12 s; a new song goes out at once. The picture is cut down to 160 x 120 and about 2.4 kB: a minute.
#pragma once
#include "alert.h"
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace kaalapp {

constexpr int kKaanPicW = 160, kKaanPicH = 120, kKaanPicBytes = 2400, kKaanPiece = 120;
enum : uint8_t { kKaanPacketStation = 1, kKaanPacketSong = 2, kKaanPacketPicture = 3, kKaanPacketAlert = 4 };

// A picture (JPEG, PNG, ...) made small enough for KAAN; empty when it cannot be read.
std::vector<uint8_t> kaanPicture(const std::vector<uint8_t>& image);

class KaanDataSender {
public:
    // pictureKey: anything that changes when the picture does (it is not compared byte by byte); jpeg already made by kaanPicture
    void set(const std::string& name, const std::string& callsign, const std::string& song, uint64_t pictureKey, const std::vector<uint8_t>& jpeg);
    void setAlert(const Alert& a);
    std::vector<uint8_t> next();   // the next packet to send
private:
    Alert alert_;
    bool alertNew_ = false, alertSent_ = false;
    std::chrono::steady_clock::time_point alertEndAt_{};
    int alertTurn_ = 0;
    std::string name_, callsign_, song_;
    std::vector<uint8_t> jpeg_;
    uint64_t picKey_ = 0;
    uint16_t picId_ = 0;
    int piece_ = 0, turn_ = 0;
    bool songNew_ = false;
};

class KaanDataReceiver {
public:
    // false: a packet of no known kind, or broken
    bool take(const std::vector<uint8_t>& packet);
    void reset();
    std::string name, callsign, song;
    Alert alert;                    // the station's alert; kind None: none
    std::vector<uint8_t> picture;   // the last whole picture
    uint16_t pictureId = 0;
    uint64_t pictureSeq = 0;        // goes up with every new whole picture
private:
    uint16_t building_ = 0;
    std::vector<std::vector<uint8_t>> pieces_;
    std::vector<bool> have_;
};

}  // namespace kaalapp
