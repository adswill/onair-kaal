// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "cover_art.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace kaalapp {
namespace {
using Bytes = std::vector<uint8_t>;

uint32_t be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
uint32_t syncsafe(const uint8_t* p) { return (uint32_t)(p[0] & 127) << 21 | (uint32_t)(p[1] & 127) << 14 | (uint32_t)(p[2] & 127) << 7 | (p[3] & 127); }
bool isImage(const uint8_t* p, size_t n) { return n > 8 && ((p[0] == 0xFF && p[1] == 0xD8) || !std::memcmp(p, "\x89PNG", 4)); }

// The image starts somewhere after the frame's text fields (type, description): find its signature.
Bytes imageIn(const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n && i < 1024; i++)
        if (isImage(p + i, n - i)) return Bytes(p + i, p + n);
    return {};
}

Bytes fromId3(const Bytes& f) {
    if (f.size() < 20 || std::memcmp(f.data(), "ID3", 3)) return {};
    const int ver = f[3];
    if (ver < 2 || ver > 4) return {};
    const size_t end = std::min(f.size(), (size_t)syncsafe(&f[6]) + 10);
    const size_t head = ver == 2 ? 6 : 10;
    size_t o = 10;
    if ((f[5] & 0x40) && ver >= 3 && o + 4 <= end) o += ver == 4 ? syncsafe(&f[o]) : be32(&f[o]) + 4;   // extended header
    while (o + head <= end && f[o]) {
        const size_t len = ver == 2 ? (size_t)f[o + 3] << 16 | (size_t)f[o + 4] << 8 | f[o + 5] : ver == 4 ? syncsafe(&f[o + 4]) : be32(&f[o + 4]);
        if (len > end - o - head) break;
        if (!std::memcmp(&f[o], ver == 2 ? "PIC" : "APIC", ver == 2 ? 3 : 4)) return imageIn(&f[o + head], len);
        o += head + len;
    }
    return {};
}

Bytes fromFlac(const Bytes& f) {
    if (f.size() < 8 || std::memcmp(f.data(), "fLaC", 4)) return {};
    size_t o = 4;
    while (o + 4 <= f.size()) {
        const int type = f[o] & 127;
        const bool last = f[o] & 128;
        const size_t len = (size_t)f[o + 1] << 16 | (size_t)f[o + 2] << 8 | f[o + 3];
        if (len > f.size() - o - 4) break;
        if (type == 6) return imageIn(&f[o + 4], len);
        if (last) break;
        o += 4 + len;
    }
    return {};
}

// MP4: moov > udta > meta > ilst > covr > data
Bytes fromMp4(const uint8_t* p, size_t n, int depth) {
    size_t o = 0;
    while (o + 8 <= n && depth < 8) {
        size_t len = be32(p + o);
        if (len == 0) len = n - o;
        if (len < 8 || len > n - o) break;
        const char* t = (const char*)p + o + 4;
        const uint8_t* body = p + o + 8;
        const size_t blen = len - 8;
        if (!std::memcmp(t, "covr", 4)) return imageIn(body, blen);
        if (!std::memcmp(t, "moov", 4) || !std::memcmp(t, "udta", 4) || !std::memcmp(t, "ilst", 4)) {
            const Bytes r = fromMp4(body, blen, depth + 1);
            if (!r.empty()) return r;
        } else if (!std::memcmp(t, "meta", 4) && blen > 4) {
            const Bytes r = fromMp4(body + 4, blen - 4, depth + 1);
            if (!r.empty()) return r;
        }
        o += len;
    }
    return {};
}

Bytes readFile(const std::filesystem::path& p) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(p, ec);
    if (ec || size == 0 || size > (200u << 20)) return {};
    std::ifstream f(p, std::ios::binary);
    Bytes b((size_t)size);
    if (!f.read((char*)b.data(), (std::streamsize)b.size())) return {};
    return b;
}
}  // namespace

std::vector<uint8_t> embeddedCover(const std::vector<uint8_t>& f) {
    Bytes r = fromId3(f);
    if (r.empty()) r = fromFlac(f);
    if (r.empty() && f.size() > 12 && !std::memcmp(&f[4], "ftyp", 4)) r = fromMp4(f.data(), f.size(), 0);
    if (r.size() > kMaxCoverBytes) r.clear();
    return r;
}

std::vector<uint8_t> coverFor(const std::string& songPath) {
    const std::filesystem::path song(std::u8string(songPath.begin(), songPath.end()));
    Bytes r = embeddedCover(readFile(song));
    if (!r.empty()) return r;
    const std::filesystem::path dir = song.parent_path();
    for (const std::filesystem::path& base : {std::filesystem::path(song).replace_extension(), dir / "cover", dir / "folder"})
        for (const char* ext : {".jpg", ".jpeg", ".png"}) {
            std::filesystem::path p = base;
            p += ext;
            r = readFile(p);
            if (r.size() <= kMaxCoverBytes && isImage(r.data(), r.size())) return r;
        }
    return {};
}

}  // namespace kaalapp
