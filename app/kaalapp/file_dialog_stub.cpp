// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "file_dialog.h"

namespace kaalapp {

// no native panels on this platform: the typed path fields are used
std::string pickAudioFile() { return ""; }
std::vector<std::string> pickAudioFiles() { return {}; }
std::string pickDocument() { return ""; }
std::string pickVideoFile() { return ""; }
std::string pickFolder() { return ""; }
std::string pickPlaylistToOpen() { return ""; }
std::string pickPlaylistToSave() { return ""; }

}  // namespace kaalapp
