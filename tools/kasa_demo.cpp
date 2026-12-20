// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA demo: one Fast pass of a small satellite over a ground station. Telemetry and a 160 x 120 picture, a Doppler S-curve from +8 kHz to -8 kHz
// (at most 200 Hz/s), light noise. Writes a 48 kHz stereo 16-bit IQ wav (for SDR++ or the KAAL app), then decodes the file back and says what arrived.
// Usage: kasa_demo out.wav [sent.ppm received.ppm]
#include "dect2/kasa/kasa.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
using namespace dect2::kasa;
static void put32(FILE* f, uint32_t v) { for (int i = 0; i < 4; i++) fputc((int)((v >> (8 * i)) & 255), f); }
static void put16(FILE* f, uint16_t v) { fputc(v & 255, f); fputc(v >> 8, f); }
// a made-up view from orbit: sky, a curved horizon, clouds, fields, a sun glint
static std::vector<uint8_t> scene(int W, int H) {
    std::vector<uint8_t> p((size_t)W * H * 3);
    std::mt19937 g(5);
    std::vector<float> cl((size_t)W * H);
    for (int k = 0; k < 40; k++) {
        const float cx = (float)(g() % W), cy = (float)(g() % (H * 2 / 3)), r = 5.f + (float)(g() % 14);
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const float d = std::hypot((x - cx) / 1.8f, (float)(y - cy)) / r;
            if (d < 1) cl[(size_t)y * W + x] = std::min(1.f, cl[(size_t)y * W + x] + (1 - d) * 0.9f);
        }
    }
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        const float u = (float)x / W - 0.5f, hor = H * (0.62f + 0.55f * u * u);   // the curve of the Earth
        float r, gr, b;
        if (y < hor) {                                                              // space and thin air
            const float t = std::min(1.f, std::max(0.f, (hor - y) / (H * 0.12f)));
            r = 0.55f * (1 - t) + 0.02f * t; gr = 0.72f * (1 - t) + 0.03f * t; b = 0.95f * (1 - t) + 0.10f * t;
        } else {                                                                     // land and sea
            const float fx = (float)x, fy = (float)y - hor;
            const bool sea = std::sin(fx * 0.035f + 1.f) + std::sin(fy * 0.05f) * 0.6f > 0.9f;
            const int cell = ((int)(fx / 13 + fy / 9) * 7 + (int)(fy / 9) * 13) % 5;
            if (sea) { r = 0.05f; gr = 0.22f; b = 0.45f; }
            else { static const float cr[5] = {0.30f, 0.45f, 0.62f, 0.25f, 0.52f}, cg[5] = {0.50f, 0.55f, 0.52f, 0.42f, 0.40f}, cb[5] = {0.18f, 0.22f, 0.30f, 0.15f, 0.20f}; r = cr[cell]; gr = cg[cell]; b = cb[cell]; }
            const float sh = 1.f - 0.25f * std::min(1.f, fy / (H * 0.4f)) * 0.f;
            r *= sh; gr *= sh; b *= sh;
        }
        const float c = cl[(size_t)y * W + x] * 0.85f;
        r = r * (1 - c) + c; gr = gr * (1 - c) + c; b = b * (1 - c) + c;
        const float sd = std::hypot((float)x - W * 0.78f, (float)y - H * 0.18f);
        const float sun = std::exp(-sd * sd / 60.f); r += sun; gr += sun * 0.9f; b += sun * 0.6f;
        const float n = ((int)(g() % 100) - 50) / 1500.f;
        uint8_t* o = &p[((size_t)y * W + x) * 3];
        o[0] = (uint8_t)std::lround(std::clamp(r + n, 0.f, 1.f) * 255); o[1] = (uint8_t)std::lround(std::clamp(gr + n, 0.f, 1.f) * 255); o[2] = (uint8_t)std::lround(std::clamp(b + n, 0.f, 1.f) * 255);
    }
    return p;
}
static void ppm(const char* path, const uint8_t* rgb, int W, int H) {
    FILE* f = std::fopen(path, "wb"); if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", W, H); std::fwrite(rgb, 1, (size_t)W * H * 3, f); std::fclose(f);
}
int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: kasa_demo out.wav [sent.ppm received.ppm]\n"); return 2; }
    PictureParams pp; pp.w8 = 20; pp.h8 = 15; pp.quality = 3; pp.colour = true;
    const auto img = scene(pp.width(), pp.height());
    Sender tx(Profile::Fast);
    tx.setCallsign("LY1KA-1");
    const float tm[][2] = {{0, 3.92f}, {1, 5.10f}, {2, 182}, {3, 21.5f}, {4, -38.2f}, {5, 412000.f / 1000.f}, {13, 95}, {14, 2}};
    for (const auto& t : tm) tx.setChannel((int)t[0], t[1]);
    tx.setPicture(img.data(), pp);
    const double pass = tx.picturePassSeconds();
    const double A = 8000, maxRate = 200;
    const double T = std::max(pass + 6.0, A * 3.14159265358979 / maxRate + 2.0);   // long enough that the S-curve stays within 200 Hz/s
    std::printf("picture %dx%d: %zu chunks, %zu bytes, %d bytes per packet; one pass %.0f s; file %.0f s\n", pp.width(), pp.height(), tx.picture().chunks.size(), tx.picture().bytes(), tx.chunkBytes(), pass, T);
    const size_t total = (size_t)(T * 48000);
    std::vector<cf> y(total);
    const size_t lead = 24000;
    size_t at = lead;
    std::vector<size_t> passEnd;
    double sigE = 0; size_t sigN = 0;
    std::vector<cf> clean(total);
    while (at < total) {
        const auto b = tx.nextBurst();
        if (at + b.size() + 24000 > total) break;
        for (size_t i = 0; i < b.size(); i++) { clean[at + i] = b[i]; sigE += std::norm(b[i]); sigN++; }
        at += b.size() + 4800;   // 0.1 s of quiet between bursts
    }
    // Doppler: f(t) = A cos(pi t / T); phase is its integral; noise on top (8 dB in 2500 Hz)
    const double sigma = std::sqrt(sigE / sigN * 48000.0 / 2500.0 / std::pow(10.0, 0.8) / 2);
    std::mt19937 g(21); std::normal_distribution<float> nd(0.f, (float)sigma);
    double ph = 0, maxSlope = 0;
    for (size_t i = 0; i < total; i++) {
        const double t = (double)i / 48000.0, f = A * std::cos(3.14159265358979 * t / T);
        maxSlope = std::max(maxSlope, A * 3.14159265358979 / T * std::sin(3.14159265358979 * t / T));
        ph += 2 * 3.14159265358979 * f / 48000.0;
        y[i] = clean[i] * cf((float)std::cos(ph), (float)std::sin(ph)) + cf(nd(g), nd(g));
    }
    const float peak = [&] { float m = 0; for (auto& v : y) m = std::max({m, std::fabs(v.real()), std::fabs(v.imag())}); return m; }();
    const float gain = 0.8f / peak;
    FILE* f = std::fopen(argv[1], "wb");
    if (!f) { std::perror("open"); return 1; }
    const uint32_t bytes = (uint32_t)(total * 4);
    std::fwrite("RIFF", 1, 4, f); put32(f, 36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16); put16(f, 1); put16(f, 2); put32(f, 48000); put32(f, 48000 * 4); put16(f, 4); put16(f, 16);
    std::fwrite("data", 1, 4, f); put32(f, bytes);
    std::vector<cf> q(total);
    for (size_t i = 0; i < total; i++) {
        const int16_t a = (int16_t)std::lrint(y[i].real() * gain * 32767), b = (int16_t)std::lrint(y[i].imag() * gain * 32767);
        put16(f, (uint16_t)a); put16(f, (uint16_t)b);
        q[i] = cf(a / 32767.f, b / 32767.f);
    }
    std::fclose(f);
    // read the file back through the receiver, reporting as it goes
    Receiver rx;
    int nextReport = 1;
    for (size_t p = 0; p < total; p += 4096) {
        rx.push(&q[p], std::min<size_t>(4096, total - p));
        const double s = (double)(p + 4096) / 48000.0;
        if (s >= nextReport * 20.0 || p + 4096 >= total) {
            const View v = rx.view();
            std::printf("t=%5.0f s  offset %+6.0f Hz  packets %3d  picture chunks %d/%d\n", s, rx.locked() ? rx.offsetHz() : 0.0, v.packets, v.have, v.total);
            nextReport++;
        }
    }
    const View v = rx.view();
    std::printf("max Doppler slope %.0f Hz/s, noise 8 dB in 2500 Hz\n", maxSlope);
    std::printf("callsign %s, %d good packets, %s\n", v.callsign.c_str(), v.packets, v.profile == Profile::Fast ? "Fast" : "other");
    for (const auto& r : v.tm) std::printf("  %-13s %9.2f %s\n", r.name.c_str(), r.value, r.unit.c_str());
    double err = 0;
    if (v.rgb.size() == img.size()) { for (size_t i = 0; i < img.size(); i++) err += (double)(img[i] - v.rgb[i]) * (img[i] - v.rgb[i]); err = std::sqrt(err / img.size()); }
    std::printf("picture: %d of %d chunks, RMS error %.1f of 255\n", v.have, v.total, err);
    if (argc > 3) { ppm(argv[2], img.data(), pp.width(), pp.height()); if (v.rgb.size() == img.size()) ppm(argv[3], v.rgb.data(), pp.width(), pp.height()); }
    std::printf("wrote %s (%.0f s)\n", argv[1], T);
    return v.have == v.total && v.have > 0 && !v.tm.empty() ? 0 : 1;
}
