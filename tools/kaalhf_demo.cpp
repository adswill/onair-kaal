// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// kaalhf_demo <folder>: writes baseband_14100000Hz_<speed>.wav (20 s, 48 kHz, 16-bit stereo I/Q) per speed at +12 dB SNR (2500 Hz).
#include "dect2/kaalhf/kaalhf.h"
#include "../tests/kaalhf/hf_test_channel.h"
#include <algorithm>
#include <cstdio>
#include <random>
#include <string>

using namespace dect2::kaalhf;

static void wr32(FILE* f, uint32_t v) { for (int i = 0; i < 4; i++) std::fputc((v >> (8 * i)) & 255, f); }
static void wr16(FILE* f, uint16_t v) { std::fputc(v & 255, f); std::fputc(v >> 8, f); }

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: kaalhf_demo <folder>\n"); return 2; }
    const char* names[4] = {"veryweak", "weak", "normal", "fast"};
    const size_t total = 48000 * 20, lead = 24000;
    for (int si = 0; si < 4; si++) {
        const Speed s = (Speed)si;
        std::mt19937 rng(100 + si);
        // the most frames that fit in 19 s
        const int P = framePayloadBytes(s);
        int nf = 1, used = 0;
        std::vector<cf> air;
        for (;;) {
            std::vector<uint8_t> d((size_t)nf * P - 1);
            for (auto& b : d) b = (uint8_t)rng();
            auto a = KaalHfModulator(s).modulate(d);
            if (lead + a.size() > total - 24000 && !air.empty()) break;
            air = std::move(a);
            used = nf;
            if (lead + air.size() > total - 24000) break;
            nf++;
        }
        auto y = khf_test::channel(air, lead, total - lead - std::min(air.size(), total - lead), 0, 12, khf_test::bodyPower(air), rng);
        y.resize(total);
        const std::string path = std::string(argv[1]) + "/baseband_14100000Hz_" + names[si] + ".wav";
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) { std::fprintf(stderr, "cannot write %s\n", path.c_str()); return 1; }
        const uint32_t dataLen = (uint32_t)(total * 4);
        std::fwrite("RIFF", 1, 4, f); wr32(f, 36 + dataLen); std::fwrite("WAVEfmt ", 1, 8, f);
        wr32(f, 16); wr16(f, 1); wr16(f, 2); wr32(f, 48000); wr32(f, 48000 * 4); wr16(f, 4); wr16(f, 16);
        std::fwrite("data", 1, 4, f); wr32(f, dataLen);
        const float g = 0.08f;   // body RMS ~0.08: V and crackles stay clear of full scale
        int clips = 0;
        for (const cf& v : y) {
            for (float c : {v.real(), v.imag()}) {
                float q = c * g * 32767.f;
                if (std::fabs(q) > 32767.f) { clips++; q = std::clamp(q, -32767.f, 32767.f); }
                wr16(f, (uint16_t)(int16_t)std::lround(q));
            }
        }
        std::fclose(f);
        std::printf("%s: %d frames, %.2f s burst, %d clipped samples -> %s\n", names[si], used, air.size() / 48000.0, clips, path.c_str());
    }
    return 0;
}
