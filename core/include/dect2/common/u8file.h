// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// File names are UTF-8 everywhere in this program. The helpers here turn such a name into a path the platform
// accepts: Windows would otherwise read the bytes in the local code page and fail on any non-ASCII name.
#pragma once
#include "incognito.h"
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace dect2 {

namespace u8detail {

// Length of the well-formed UTF-8 sequence that starts at s[at], or 0 when the bytes there are not one.
// Follows the Unicode table: no overlong forms, no surrogates, nothing above U+10FFFF.
inline size_t seqLen(const std::string& s, size_t at) {
    const auto b = [&](size_t k) { return (unsigned char)s[at + k]; };
    const unsigned char lead = b(0);
    if (lead < 0x80) return 1;
    size_t len = 0;
    unsigned char lo = 0x80, hi = 0xBF;   // allowed range of the second byte
    if (lead >= 0xC2 && lead <= 0xDF) len = 2;
    else if (lead >= 0xE0 && lead <= 0xEF) {
        len = 3;
        if (lead == 0xE0) lo = 0xA0;
        if (lead == 0xED) hi = 0x9F;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        len = 4;
        if (lead == 0xF0) lo = 0x90;
        if (lead == 0xF4) hi = 0x8F;
    } else return 0;
    if (at + len > s.size()) return 0;
    if (b(1) < lo || b(1) > hi) return 0;
    for (size_t k = 2; k < len; k++)
        if ((b(k) & 0xC0) != 0x80) return 0;
    return len;
}

}  // namespace u8detail

// The same text with each byte that is not part of a well-formed sequence swapped for '_'. A service name taken from
// the air may be cut inside a character or use another character set, and std::filesystem aborts on such a path (Windows).
inline std::string u8valid(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t at = 0;
    while (at < s.size()) {
        const size_t len = u8detail::seqLen(s, at);
        if (len == 0) { out.push_back('_'); at++; continue; }
        out.append(s, at, len);
        at += len;
    }
    return out;
}

// A filesystem path made from a UTF-8 name.
inline std::filesystem::path u8file(const std::string& name) {
    const std::string clean = u8valid(name);
    const char8_t* first = reinterpret_cast<const char8_t*>(clean.data());
    return std::filesystem::path(std::u8string(first, first + clean.size()));
}

// std::fopen for a UTF-8 name. Gives nullptr when incognito mode forbids the write.
inline FILE* u8fopen(const std::string& name, const char* mode) {
    const std::filesystem::path path = u8file(name);
    if (incognito::writeMode(mode) && !incognito::mayWrite(path)) return nullptr;
#ifdef _WIN32
    const std::wstring wmode(mode, mode + std::strlen(mode));
    return ::_wfopen(path.c_str(), wmode.c_str());
#else
    return std::fopen(name.c_str(), mode);
#endif
}

}  // namespace dect2
