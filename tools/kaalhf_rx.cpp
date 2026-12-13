// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// kaalhf_rx <file.wav> [--out payload.bin] [--check veryweak|weak|normal|fast]: decodes a KAAL-HF recording (16-bit stereo I/Q
// WAV, 48 kHz) and prints the frames. --out writes the bursts' payloads; --check compares them with the kaalhf_demo data.
#include "dect2/kaalhf/kaalhf.h"
#include "kaalhf_demo_data.h"
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

using namespace dect2::kaalhf;

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: kaalhf_rx <file.wav> [--out payload.bin] [--check veryweak|weak|normal|fast]\n"); return 2; }
    const char* outPath = nullptr;
    int check = -1;
    const char* names[4] = {"veryweak", "weak", "normal", "fast"};
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--out")) outPath = argv[i + 1];
        else if (!std::strcmp(argv[i], "--check")) {
            for (int si = 0; si < 4; si++) if (!std::strcmp(argv[i + 1], names[si])) check = si;
            if (check < 0) { std::fprintf(stderr, "unknown speed %s\n", argv[i + 1]); return 2; }
        }
    }
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", argv[1]); return 1; }
    // RIFF chunks: fmt must be PCM 16-bit, 2 channels, 48 kHz
    char id[4];
    uint32_t len;
    auto rd32 = [&](uint32_t& v) { uint8_t b[4]; if (std::fread(b, 1, 4, f) != 4) return false; v = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24; return true; };
    if (std::fread(id, 1, 4, f) != 4 || std::memcmp(id, "RIFF", 4) || !rd32(len) || std::fread(id, 1, 4, f) != 4 || std::memcmp(id, "WAVE", 4)) {
        std::fprintf(stderr, "not a WAV file\n");
        return 1;
    }
    uint32_t dataLen = 0;
    for (;;) {
        if (std::fread(id, 1, 4, f) != 4 || !rd32(len)) { std::fprintf(stderr, "no data chunk\n"); return 1; }
        if (!std::memcmp(id, "fmt ", 4)) {
            std::vector<uint8_t> b(len);
            if (std::fread(b.data(), 1, len, f) != len || len < 16) return 1;
            const int fmt = b[0] | b[1] << 8, ch = b[2] | b[3] << 8, bits = b[14] | b[15] << 8;
            const uint32_t rate = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24;
            if (fmt != 1 || ch != 2 || bits != 16 || rate != 48000) {
                std::fprintf(stderr, "need 16-bit stereo I/Q at 48 kHz (got format %d, %d ch, %d bit, %u Hz)\n", fmt, ch, bits, rate);
                return 1;
            }
        } else if (!std::memcmp(id, "data", 4)) { dataLen = len; break; }
        else std::fseek(f, len + (len & 1), SEEK_CUR);
    }
    KaalHfReceiver rx;
    std::vector<RxFrame> frames;
    std::vector<int16_t> raw(4800 * 2);
    std::vector<cf> blk;
    for (uint32_t left = dataLen / 4; left > 0;) {
        const size_t m = std::fread(raw.data(), 4, std::min<uint32_t>(left, 4800), f);
        if (m == 0) break;
        left -= (uint32_t)m;
        blk.resize(m);
        for (size_t i = 0; i < m; i++) blk[i] = cf(raw[2 * i] / 32768.f, raw[2 * i + 1] / 32768.f);
        rx.push(blk.data(), m);
        for (auto& fr : rx.take()) frames.push_back(std::move(fr));
    }
    std::fclose(f);
    rx.flush();
    for (auto& fr : rx.take()) frames.push_back(std::move(fr));

    // payload per burst, frames in index order
    std::map<int, std::map<int, std::vector<uint8_t>>> bursts;
    int good = 0;
    for (const auto& fr : frames) {
        std::printf("burst %d %s frame %d %s%s snr %.1f dB\n", fr.burst, params(fr.speed).name, fr.index, fr.crcOk ? "ok" : "bad",
                    fr.last ? " last" : "", fr.snrDb);
        if (fr.crcOk) { bursts[fr.burst][fr.index] = fr.payload; good++; }
    }
    std::vector<uint8_t> all;
    for (const auto& [b, m] : bursts) for (const auto& [i, p] : m) all.insert(all.end(), p.begin(), p.end());
    std::printf("%zu frames, %d good, %zu payload bytes\n", frames.size(), good, all.size());
    if (outPath) {
        FILE* o = std::fopen(outPath, "wb");
        if (!o) { std::fprintf(stderr, "cannot write %s\n", outPath); return 1; }
        std::fwrite(all.data(), 1, all.size(), o);
        std::fclose(o);
    }
    if (check >= 0) {
        std::mt19937 rng(100 + check);
        std::vector<cf> air;
        int nf = 0;
        const auto want = demoData((Speed)check, rng, air, nf);
        const bool match = all == want;
        std::printf("check %s: %s (%zu of %zu bytes, %d frames sent)\n", names[check], match ? "payload matches" : "MISMATCH", all.size(),
                    want.size(), nf);
        return match ? 0 : 1;
    }
    return 0;
}
