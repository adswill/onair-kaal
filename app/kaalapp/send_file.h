// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A small file sent along with the broadcast (a programme as PDF, say). The name arrives off the air, so it is cleaned before use.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace kaalapp {

constexpr size_t kMaxSendFileBytes = 48 * 1024;   // about two minutes of air at 32 kbit/s

struct KaalmFile { std::string name; std::vector<uint8_t> data; };

// Only the last part of a path, without characters any system treats specially, never hidden and never empty.
inline std::string safeFileName(const std::string& n) {
    const size_t cut = n.find_last_of("/\\");
    std::string out;
    for (unsigned char c : cut == std::string::npos ? n : n.substr(cut + 1))
        if (c >= 32 && c != 127 && std::string("<>:\"|?*").find((char)c) == std::string::npos) out += (char)c;
    while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(0, 1);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    if (out.size() > 60) {   // keep the ending, it says what the file is
        const size_t dot = out.find_last_of('.');
        const std::string ext = dot != std::string::npos && out.size() - dot <= 10 ? out.substr(dot) : std::string();
        out = out.substr(0, 60 - ext.size()) + ext;
    }
    return out.empty() ? "file" : out;
}

// Documents and pictures only: things that open in a viewer. A broadcast must not hand the listener a program.
inline bool documentFile(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string e = name.substr(dot + 1);
    for (char& c : e) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
    for (const char* ok : {"pdf", "txt", "md", "csv", "ics", "jpg", "jpeg", "png", "gif", "epub"}) if (e == ok) return true;
    return false;
}

// false with the reason in plain words
inline bool readSendFile(const std::string& path, KaalmFile& out, std::string& err) {
    out = KaalmFile();
    const std::string name = safeFileName(path);
    if (!documentFile(name)) { err = "Only documents and pictures can be sent (PDF, text, CSV, calendar, JPG, PNG)."; return false; }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { err = "The file cannot be opened."; return false; }
    std::vector<uint8_t> d(kMaxSendFileBytes + 1);
    d.resize(std::fread(d.data(), 1, d.size(), f));
    std::fclose(f);
    if (d.empty()) { err = "The file is empty."; return false; }
    if (d.size() > kMaxSendFileBytes) { err = "The file is too big: 48 KB at most."; return false; }
    out.name = name;
    out.data = std::move(d);
    return true;
}

}  // namespace kaalapp
