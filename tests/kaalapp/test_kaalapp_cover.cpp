// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Cover pictures are found in MP3, FLAC and M4A tags, and broken files are safe.
#undef NDEBUG
#include "cover_art.h"
#include <cassert>
#include <cstdio>
#include <random>
#include <string>
using Bytes = std::vector<uint8_t>;

static void add(Bytes& b, const std::string& s) { b.insert(b.end(), s.begin(), s.end()); }
static void be32(Bytes& b, uint32_t v) { for (int i = 3; i >= 0; i--) b.push_back((uint8_t)(v >> (8 * i))); }
static Bytes box(const char* type, const Bytes& body) { Bytes b; be32(b, (uint32_t)body.size() + 8); add(b, type); b.insert(b.end(), body.begin(), body.end()); return b; }

int main() {
    const Bytes jpg = {0xFF, 0xD8, 0xFF, 0xE0, 1, 2, 3, 4, 5, 6, 7, 8, 0xFF, 0xD9};
    // ID3v2.3 with a title frame before the picture
    Bytes apic;
    apic.push_back(0); add(apic, std::string("image/jpeg") + '\0'); apic.push_back(3); apic.push_back(0);
    apic.insert(apic.end(), jpg.begin(), jpg.end());
    Bytes frames;
    add(frames, "TIT2"); be32(frames, 3); add(frames, std::string("\0\0\0Hi", 5));
    add(frames, "APIC"); be32(frames, (uint32_t)apic.size()); add(frames, std::string("\0\0", 2));
    frames.insert(frames.end(), apic.begin(), apic.end());
    Bytes mp3;
    add(mp3, std::string("ID3\3\0\0", 6));
    for (int i = 3; i >= 0; i--) mp3.push_back((uint8_t)((frames.size() >> (7 * i)) & 127));
    mp3.insert(mp3.end(), frames.begin(), frames.end());
    assert(kaalapp::embeddedCover(mp3) == jpg);
    // FLAC picture block
    Bytes flac;
    add(flac, "fLaC"); flac.push_back(0x86); flac.push_back(0); flac.push_back(0); flac.push_back((uint8_t)(32 + jpg.size()));
    flac.insert(flac.end(), 32, 0);
    flac.insert(flac.end(), jpg.begin(), jpg.end());
    assert(kaalapp::embeddedCover(flac) == jpg);
    // M4A
    Bytes data(8, 0);
    data.insert(data.end(), jpg.begin(), jpg.end());
    Bytes meta(4, 0);
    const Bytes ilst = box("ilst", box("covr", box("data", data)));
    meta.insert(meta.end(), ilst.begin(), ilst.end());
    Bytes m4a = box("ftyp", Bytes(8, 'M'));
    const Bytes moov = box("moov", box("udta", box("meta", meta)));
    m4a.insert(m4a.end(), moov.begin(), moov.end());
    assert(kaalapp::embeddedCover(m4a) == jpg);
    // no picture, cut off files and noise: nothing found, no crash
    assert(kaalapp::embeddedCover({}).empty());
    std::mt19937 rng(1);
    for (const Bytes* whole : {&mp3, &flac, &m4a})
        for (int t = 0; t < 3000; t++) {
            Bytes b(whole->begin(), whole->begin() + rng() % (whole->size() + 1));
            for (int k = 0; k < 3 && !b.empty(); k++) b[rng() % b.size()] = (uint8_t)rng();
            kaalapp::embeddedCover(b);
        }
    assert(kaalapp::coverFor("/nonexistent/song.mp3").empty());
    std::puts("OK");
}
