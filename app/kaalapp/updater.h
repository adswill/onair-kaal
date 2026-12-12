// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: updates itself when the user asks. "Update" downloads the release package for this system from GitHub (through the system's
// curl, on its own thread), checks it against the release's SHA256SUMS and unpacks it next to the download. "Restart to update" starts a
// small script and quits: once this program has ended, the script puts the new copy in place of the old one and starts it.
// Nothing is replaced while the program runs, and only where the program can write (not a build folder, not a folder it may not change).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace kaalapp::update {

// the release package for this system, e.g. "onair-kaal-1.8-macos-arm64.zip"
std::string assetName(const std::string& version);
// lowercase hex SHA-256
std::string sha256(const uint8_t* data, size_t n);
std::string sha256File(const std::string& path);   // "" when it cannot be read
// the checksum listed for name in a SHA256SUMS text ("<hex>  <name>" lines), "" when it is not listed
std::string sumFor(const std::string& sums, const std::string& name);
// the "size" of the asset called name in GitHub's release answer, -1 when it is not there
long long assetSize(const std::string& releaseJson, const std::string& name);

// What is replaced: the .app on macOS, the program's folder elsewhere. "" when this copy cannot update itself (a build folder, a copy outside
// an .app bundle, a folder it may not write).
std::string installTarget();

// The script that waits for process pid to end, puts newRoot in place of target and runs relaunch (a shell command, cmd.exe on Windows).
// POSIX: target is replaced whole and restored if the move fails. Windows: the new files are copied over the old ones.
std::string installScript(const std::string& target, const std::string& newRoot, long pid, const std::string& relaunch);

enum class State { Idle, Downloading, Verifying, Ready, Failed };
struct Status {
    State state = State::Idle;
    double progress = 0;   // 0..1 while downloading
    std::string message;   // why it failed
};
bool canUpdate();                              // installTarget() is not ""
void startDownload(const std::string& version);   // returns at once; does nothing while one runs or one is ready
Status status();
// Starts the install script (it waits for this program to end). true: quit now. false: status() says why.
bool startInstall();

}  // namespace kaalapp::update
