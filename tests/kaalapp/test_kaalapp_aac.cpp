// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// AAC through TrackDecoder: an .m4a song and an HLS stream (.m3u8 with MPEG-TS segments), both a 1 kHz tone at 44.1 kHz. Each must come
// out as that tone, at 48 kHz, for its whole length. The AAC decoder is the system's (aac_at on macOS, Media Foundation on Windows); a
// Linux FFmpeg without one may refuse it, and says so.
#include "playlist_source.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

struct Got { bool opened = false; std::string err; double seconds = 0; double hz = 0; float peak = 0; };

static Got decode(const std::string& path) {
    Got g;
    kaalapp::TrackDecoder d;
    g.opened = d.open(path, 48000, g.err);
    if (!g.opened) return g;
    std::vector<float> all, b(2 * 4800);
    int n;
    while ((n = d.read(b.data(), 4800)) > 0) all.insert(all.end(), b.begin(), b.begin() + 2 * n);
    const size_t frames = all.size() / 2;
    g.seconds = frames / 48000.0;
    size_t cross = 0, from = frames / 4, to = frames * 3 / 4;   // the middle half: no encoder delay or fade at the ends
    for (size_t i = from + 1; i < to; i++) if ((all[2 * (i - 1)] < 0) != (all[2 * i] < 0)) cross++;
    for (size_t i = from; i < to; i++) g.peak = std::max(g.peak, std::fabs(all[2 * i]));
    g.hz = to > from ? cross / 2.0 / ((to - from) / 48000.0) : 0;
    return g;
}

int main(int argc, char** argv) {
    int fails = 0;
    if (argc > 1) {   // by hand: test_kaalapp_aac URL decodes 10 s of a web stream (an HLS .m3u8 address, say) and reports
        kaalapp::TrackDecoder d;
        std::string err;
        if (!d.open(argv[1], 48000, err)) { std::printf("cannot open: %s\n", err.c_str()); return 1; }
        std::vector<float> b(2 * 4800);
        double got = 0; float peak = 0;
        while (got < 10) { const int n = d.read(b.data(), 4800); if (n <= 0) break; got += n / 48000.0; for (int i = 0; i < 2 * n; i++) peak = std::max(peak, std::fabs(b[(size_t)i])); }
        std::printf("%.1f s decoded, peak %.2f\n", got, peak);
        return got >= 9.9 && peak > 0.01f ? 0 : 1;
    }
    const std::string dir = KAAL_AAC_DATA;
    for (const auto& [file, want] : {std::pair<std::string, double>{"tone.m4a", 2.0}, {"tone.m3u8", 3.0}}) {
        const Got g = decode(dir + "/" + file);
#ifdef __linux__
        if (!g.opened && g.err.find("AAC cannot be decoded") != std::string::npos) { std::printf("%s: no AAC decoder in this FFmpeg, skipped\n", file.c_str()); continue; }
#endif
        if (!g.opened) std::fprintf(stderr, "%s: %s\n", file.c_str(), g.err.c_str());
        CHECK(g.opened);
        std::printf("%s: %.3f s, %.1f Hz, peak %.2f\n", file.c_str(), g.seconds, g.hz, g.peak);
        CHECK(std::fabs(g.seconds - want) < 0.15);
        CHECK(std::fabs(g.hz - 1000) < 5);
        CHECK(g.peak > 0.05f);
    }
    if (fails) { std::fprintf(stderr, "%d failures\n", fails); return 1; }
    std::printf("kaalapp aac: all passed\n");
    return 0;
}
