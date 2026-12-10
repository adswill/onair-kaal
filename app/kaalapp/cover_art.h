// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The cover picture of a song: the one inside the file (MP3 ID3v2 tag, FLAC picture block, MP4/M4A "covr"), else an image beside it
// (same name as the song, or cover / folder .jpg .png). Empty when there is none.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kMaxCoverBytes = 16u << 20;

// The picture embedded in the bytes of an audio file (the file's own encoding: JPEG or PNG).
std::vector<uint8_t> embeddedCover(const std::vector<uint8_t>& file);
std::vector<uint8_t> coverFor(const std::string& songPath);

}  // namespace kaalapp
