// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the native file panels. The formats are those AudioIn (FFmpeg) reads: wav, flac, mp3, ogg, opus, mka, aiff, and m4a and aac through the system's decoder.
#pragma once
#include <string>
#include <vector>

namespace kaalapp {

// Opens the system file panel; returns the chosen path, or "" when cancelled or when this platform has no panel (the typed path field stays).
std::string pickAudioFile();
// The same panel with several files selectable; empty when cancelled or without a panel.
std::vector<std::string> pickAudioFiles();
// Any document, to send along with the broadcast; "" when cancelled or without a panel.
std::string pickDocument();
std::string pickVideoFile();   // KAAN-TV: MP4, MOV, M4V, MKV, WebM, AVI
// A folder panel: the chosen folder, or "".
std::string pickFolder();
// A playlist file (.m3u8 / .m3u) to open, or to save (the name typed in the save panel); "" when cancelled.
std::string pickPlaylistToOpen();
std::string pickPlaylistToSave();

}  // namespace kaalapp
