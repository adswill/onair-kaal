// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-Lite voice demo: speech WAV (8 kHz mono) -> KAVA voice (Far K1_2 / Clear K2_4) -> lite::Modulator -> channel (AWGN or 2 ms / 1 Hz
// Watterson fading) at a given SNR in 2500 Hz -> lite::Receiver -> KAVA decoder (lost frames concealed) -> WAV.
// Usage: lite_voice_demo in.wav out.wav far|clear awgn|fade SNR_DB [seed]     prints: frames decoded N / M (P %)
#include "../tests/narrow/narrow_test_channel.h"
#include "dect2/narrow/lite.h"
#include "kava.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
using namespace dect2::narrow;

static bool readWav(const char* path, std::vector<int16_t>& pcm) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<char> b((std::istreambuf_iterator<char>(f)), {});
    if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4)) return false;
    size_t p = 12;
    while (p + 8 <= b.size()) {
        uint32_t n; std::memcpy(&n, &b[p + 4], 4);
        if (!std::memcmp(&b[p], "data", 4)) { n = std::min<size_t>(n, b.size() - p - 8); pcm.resize(n / 2); std::memcpy(pcm.data(), &b[p + 8], pcm.size() * 2); return true; }
        p += 8 + n + (n & 1);
    }
    return false;
}
static void writeWav(const char* path, const std::vector<int16_t>& pcm) {
    std::ofstream f(path, std::ios::binary);
    const uint32_t n = (uint32_t)pcm.size() * 2, riff = 36 + n, rate = 8000, brate = 16000, fmt = 16; const uint16_t one = 1, bps = 16, ba = 2;
    f.write("RIFF", 4); f.write((const char*)&riff, 4); f.write("WAVEfmt ", 8); f.write((const char*)&fmt, 4); f.write((const char*)&one, 2); f.write((const char*)&one, 2);
    f.write((const char*)&rate, 4); f.write((const char*)&brate, 4); f.write((const char*)&ba, 2); f.write((const char*)&bps, 2); f.write("data", 4); f.write((const char*)&n, 4);
    f.write((const char*)pcm.data(), n);
}

int main(int argc, char** argv) {
    if (argc < 6) { std::fprintf(stderr, "usage: %s in.wav out.wav far|clear awgn|fade snr_db [seed]\n", argv[0]); return 2; }
    const bool far = !std::strcmp(argv[3], "far"), fade = !std::strcmp(argv[4], "fade");
    const double snr = std::atof(argv[5]);
    std::mt19937 g(argc > 6 ? std::atoi(argv[6]) : 1);
    std::vector<int16_t> in;
    if (!readWav(argv[1], in)) { std::fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    if (kava_abi_version() != KAVA_ABI_VERSION) { std::fprintf(stderr, "KAVA ABI mismatch\n"); return 2; }
    kava_voice_config vc; kava_voice_config_init(&vc);
    vc.sample_rate = 8000; vc.frame_ms = 40; vc.profile = far ? KAVA_VOICE_K1_2 : KAVA_VOICE_K2_4; vc.dtx = 0;
    kava_voice_info vi; if (kava_voice_get_info(&vc, &vi) != KAVA_OK) { std::fprintf(stderr, "kava config rejected\n"); return 2; }
    const int fs = vi.frame_samples, fb = far ? 6 : lite::kVoiceBytes, perSuper = lite::kVoiceFrames, perBlock = perSuper * lite::kSupersPerBlock;
    if (vi.payload_bytes != fb) { std::fprintf(stderr, "payload %d bytes, expected %d\n", vi.payload_bytes, fb); return 2; }
    const size_t nFrames = (in.size() + fs - 1) / fs, nBlocks = (nFrames + perBlock - 1) / perBlock, total = nBlocks * perBlock;
    in.resize(total * fs, 0);
    kava_voice_encoder* enc = kava_voice_encoder_create(&vc);
    std::vector<std::vector<uint8_t>> frames(total);
    for (size_t i = 0; i < total; i++) {
        uint8_t out[64]; size_t len = 0;
        kava_voice_encode(enc, &in[i * fs], out, sizeof out, &len);
        frames[i].assign(out, out + std::min<size_t>(len, fb)); frames[i].resize(fb, 0);
    }
    kava_voice_encoder_destroy(enc);

    lite::Modulator mod;
    auto x = mod.start();
    for (size_t b = 0; b < nBlocks; b++) {
        std::vector<lite::Super> sv((size_t)lite::kSupersPerBlock);
        for (size_t k = 0; k < sv.size(); k++) {
            auto& sf = sv[k];
            sf.far = far; sf.seq = (uint8_t)(b * sv.size() + k); sf.end = b == nBlocks - 1 && k + 1 == sv.size();
            for (int f = 0; f < perSuper; f++) { const auto& fr = frames[(b * sv.size() + k) * perSuper + f]; sf.area.insert(sf.area.end(), fr.begin(), fr.end()); }
            sf.area.resize(far ? lite::kFarAreaBytes : lite::kAreaBytes);
        }
        const auto y = mod.block(sv); x.insert(x.end(), y.begin(), y.end());
    }
    const auto t = mod.finish(); x.insert(x.end(), t.begin(), t.end());
    double e = 0; for (auto& v : x) e += std::norm(v);
    const double pw = e / x.size();
    std::vector<cf> y = fade ? nt::watterson(x, 2, 1, g) : x;
    std::vector<cf> z(6000 + y.size() + 12000);
    for (size_t i = 0; i < y.size(); i++) z[6000 + i] = y[i];
    const double noise = pw * 48000.0 / 2500.0 / std::pow(10.0, snr / 10.0);
    std::normal_distribution<float> nd(0.f, (float)std::sqrt(noise / 2));
    for (auto& v : z) v += cf(nd(g), nd(g));

    lite::Receiver rx;
    for (size_t at = 0; at < z.size(); at += 4096) rx.push(&z[at], std::min<size_t>(4096, z.size() - at));
    std::vector<std::vector<uint8_t>> got(total); std::vector<char> have(total, 0);
    size_t superIdx = 0; int goodSupers = 0;
    for (const auto& ev : rx.take()) {
        if (ev.kind != lite::Event::Frame) continue;
        const size_t s0 = superIdx++;
        if (!ev.ok || s0 * perSuper >= total) continue;
        goodSupers++;
        const auto& a = ev.s.area;
        for (int f = 0; f < perSuper && (size_t)(f + 1) * fb <= a.size(); f++) { const size_t i = s0 * perSuper + f; got[i].assign(a.begin() + f * fb, a.begin() + (f + 1) * fb); have[i] = 1; }
    }
    kava_voice_decoder* dec = kava_voice_decoder_create(&vc);
    std::vector<int16_t> outPcm(total * fs);
    size_t ok = 0;
    for (size_t i = 0; i < total; i++) {
        if (have[i]) { kava_voice_decode(dec, KAVA_VOICE_SPEECH, got[i].data(), got[i].size(), &outPcm[i * fs], 0); ok++; }
        else kava_voice_decode(dec, KAVA_VOICE_SPEECH, nullptr, 0, &outPcm[i * fs], 0);   // lost: concealed
    }
    kava_voice_decoder_destroy(dec);
    writeWav(argv[2], outPcm);
    std::printf("%s %s %s %.1f dB: voice frames decoded %zu / %zu (%.0f %%), superframes ok %d / %zu\n", argv[2], far ? "far" : "clear", fade ? "fade" : "awgn", snr, ok, total, 100.0 * ok / total, goodSupers, total / perSuper);
    return 0;
}
