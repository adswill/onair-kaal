// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: is a newer release out? Asks GitHub once at the start (through the system's curl, on its own thread) and never downloads or
// installs anything by itself.
#pragma once
#include <string>

namespace kaalapp {

constexpr const char* kReleasesPage = "https://github.com/adswill/onair-kaal/releases/latest";

// "v1.2" is newer than "1.1"; numbers compare one by one; anything unreadable is not newer
bool isNewerVersion(const std::string& tag, const std::string& current);
// the "tag_name" of GitHub's latest-release answer, "" when there is none
std::string tagFromReleaseJson(const std::string& json);

void startUpdateCheck(const std::string& current);   // returns at once
std::string newerRelease();                          // "1.2" once found, else ""
void openInBrowser(const char* url);
// Runs a command and gives what it printed (at most 1 MB); "" when it cannot run. No console window on Windows.
std::string runCapture(const std::string& cmd);

}  // namespace kaalapp
