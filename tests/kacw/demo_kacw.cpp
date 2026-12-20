// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KACW demo: a 48 kHz 16-bit stereo IQ .wav with plain Morse (-8 kHz), Ear (0) and Machine (+8 kHz), each sending the same text at the
// same WPM, in a little noise. Tune an upper-sideband receiver to each carrier.   kacw_demo out.wav [wpm]
#include "dect2/kacw/kacw.h"
#include "kacw_util.h"
#include <cstdio>
#include <cstdlib>
using namespace dect2::kacw;

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: kacw_demo out.wav [wpm]\n"); return 2; }
    const double wpm = argc > 2 ? atof(argv[2]) : 20;
    const std::string msg = "CQ CQ DE LY1KA";
    const double off[3] = {-8000, 0, 8000};
    std::vector<cf> sig[3] = {modulateMorse(msg, {{wpm, 0}, 700}), modulateEar(msg, {{wpm, 0}, 600, 800}), {}};
    MachineParams mp; mp.wpm = wpm; mp.baseHz = 900;
    sig[2] = modulateMachine("LY1KA", msg, mp);
    size_t n = 0;
    for (auto& s : sig) n = std::max(n, s.size());
    n += (size_t)(2 * 48000);
    std::vector<cf> mix(n, cf(0, 0));
    for (int k = 0; k < 3; k++) {
        std::complex<double> ph = 1, st = std::polar(1.0, 2 * 3.14159265358979 * off[k] / 48000);
        const size_t lead = 48000;
        for (size_t i = 0; i < n; i++, ph *= st) {
            if (i >= lead && i - lead < sig[k].size()) mix[i] += cf((float)(ph.real() * sig[k][i - lead].real() - ph.imag() * sig[k][i - lead].imag()), (float)(ph.real() * sig[k][i - lead].imag() + ph.imag() * sig[k][i - lead].real()));
        }
    }
    const auto y = kacwtest::awgn(mix, 12, 99, 0, 0);   // 12 dB in 2.5 kHz, per carrier
    FILE* f = fopen(argv[1], "wb");
    if (!f) return 1;
    const uint32_t bytes = (uint32_t)(y.size() * 4), rate = 48000;
    auto w32 = [&](uint32_t v) { fwrite(&v, 4, 1, f); };
    auto w16 = [&](uint16_t v) { fwrite(&v, 2, 1, f); };
    fwrite("RIFF", 1, 4, f); w32(36 + bytes); fwrite("WAVEfmt ", 1, 8, f); w32(16); w16(1); w16(2); w32(rate); w32(rate * 4); w16(4); w16(16);
    fwrite("data", 1, 4, f); w32(bytes);
    float pk = 0;
    for (auto& v : y) pk = std::max(pk, std::max(std::abs(v.real()), std::abs(v.imag())));
    const float g = 0.7f * 32767.f / pk;
    for (auto& v : y) { w16((uint16_t)(int16_t)std::lround(v.real() * g)); w16((uint16_t)(int16_t)std::lround(v.imag() * g)); }
    fclose(f);
    printf("wrote %s: %.1f s, Morse at %+.0f Hz (700 Hz tone), Ear at %+.0f Hz (600/800 Hz), Machine at %+.0f Hz (base 900 Hz)\n", argv[1], y.size() / 48000.0, off[0], off[1], off[2]);
    return 0;
}
