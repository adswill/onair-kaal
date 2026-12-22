// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAAN-AM stereo through the app: different sound left and right -> KaalmTxController (WAV file, I and Q at 48 kHz) -> AWGN at 30 dB in the channel ->
// KaanAmLane. At 9 and 16 kHz it must lock, say stereo and give each side back, more than 15 dB apart; an envelope detector (a plain AM radio) must
// hear left + right; the signal keeps to its channel. Noise alone must not lock and plain AM must not say stereo.
#include "kaalm_tx.h"
#include "kaanam_lane.h"
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <thread>
#include <vector>

using namespace kaalapp;
using cf = std::complex<float>;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
constexpr double kPi = 3.14159265358979323846;
struct Normal {   // the same numbers on every system
    std::mt19937 g{7};
    double operator()() { const double u = (g() + 1.0) / 4294967297.0, v = g() / 4294967296.0; return std::sqrt(-2 * std::log(u)) * std::cos(2 * kPi * v); }
};

// Programme-like sound, another one on each side: noise that falls above 1 kHz, swelling and fading as speech does. Not a few steady tones: the
// receiver's echo finder takes those for a radio echo.
static std::vector<double> gSide[2];
static void makeSides(size_t n) {
    Normal nd;
    for (int s = 0; s < 2; s++) {
        double lp = 0, hp = 0;
        gSide[s].resize(n);
        for (size_t i = 0; i < n; i++) {
            const double t = i / 48000.0;
            lp += 0.13 * (nd() - lp);
            hp += 0.013 * (lp - hp);   // nothing below about 100 Hz
            gSide[s][i] = std::max(-0.95, std::min(0.95, 0.9 * (lp - hp) * (0.6 + 0.4 * std::sin(2 * kPi * (s ? 1.1 : 0.7) * t))));
        }
    }
}
static float side(bool right, size_t i) { return i < gSide[right].size() ? (float)gSide[right][i] : 0.f; }
class TwoSides : public IAudioSource {
public:
    size_t read(float* x, size_t n) override { for (size_t i = 0; i < n; i++, n_++) { x[2 * i] = side(false, n_); x[2 * i + 1] = side(true, n_); } return n; }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

static std::vector<double> slow(const std::vector<double>& x) {   // to 6 kHz, the mean of 8
    std::vector<double> o(x.size() / 8);
    for (size_t i = 0; i < o.size(); i++) { for (size_t j = 0; j < 8; j++) o[i] += x[8 * i + j] / 8; }
    return o;
}
static double corrAt(const std::vector<double>& a, const std::vector<double>& b, size_t at, size_t lag) {
    const size_t n = 12000;
    double ab = 0, aa = 0, bb = 0, ma = 0, mb = 0;
    for (size_t i = 0; i < n; i++) { const double x = a[at + i], y = b[at + i - lag]; ab += x * y; aa += x * x; bb += y * y; ma += x; mb += y; }
    ab -= ma * mb / n; aa -= ma * ma / n; bb -= mb * mb / n;
    return ab / std::sqrt(aa * bb + 1e-30);
}
// the best correlation of 2 s of got (from second 'from') with what was sent up to 1.5 s earlier: first to 8 samples, then to one
static double match(const std::vector<double>& got48, const std::vector<double>& sent48, double from) {
    const std::vector<double> a = slow(got48), b = slow(sent48);
    const size_t at = (size_t)(from * 6000);
    if (a.size() < at + 12001 || b.size() < at + 12001) return 0;
    double best = 0;
    size_t where = 0;
    for (size_t lag = 0; lag < 9000 && lag <= at; lag++) if (const double c = corrAt(a, b, at, lag); c > best) { best = c; where = lag; }
    for (size_t sub = 1; sub < 8; sub++) {
        const std::vector<double> s = slow(std::vector<double>(got48.begin() + (long)sub, got48.end()));
        for (size_t lag = where ? where - 1 : 0; lag <= where + 1; lag++) best = std::max(best, corrAt(s, b, at, lag));
    }
    return best;
}
// how much louder the wanted side is than the other one in got (dB): got = a * wanted + b * other, at the delay where wanted fits best
static double apart(const std::vector<double>& got48, const std::vector<double>& wanted48, const std::vector<double>& other48, double from) {
    const std::vector<double> g = slow(got48), w = slow(wanted48), o = slow(other48);
    const size_t n = 12000, at = (size_t)(from * 6000);
    if (g.size() < at + n || w.size() < at + n) return 0;
    double best = 0, sep = 0;
    for (size_t lag = 0; lag < 9000 && lag <= at; lag++) {
        double gw = 0, go = 0, ww = 0, oo = 0, wo = 0;
        for (size_t i = 0; i < n; i++) { const double x = g[at + i], y = w[at + i - lag], z = o[at + i - lag]; gw += x * y; go += x * z; ww += y * y; oo += z * z; wo += y * z; }
        if (gw <= best) continue;
        best = gw;
        const double det = ww * oo - wo * wo;
        sep = 20 * std::log10(std::fabs((gw * oo - go * wo) / det) / (std::fabs((go * ww - gw * wo) / det) + 1e-12));
    }
    return sep;
}
static void run(KaanAmLane& lane, const std::vector<cf>& air, int width) {
    lane.configure(48000);
    lane.setWidth(width);
    lane.setPlay(1.f, true, true, nullptr);   // no sound card in a test
    lane.keepSound(true);
    for (size_t o = 0; o < air.size(); o += 4800) lane.feed(air.data() + o, std::min<size_t>(4800, air.size() - o));
}

static void oneWidth(int width) {
    const double sec = 10;
    const auto dir = std::filesystem::temp_directory_path() / ("kaanam_test_" + std::to_string((long long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    KaalmTxConfig c;
    c.kind = TxKind::KaanAm; c.kaanAmWidth = width; c.slot[0].source = std::make_shared<TwoSides>();
    c.toWav = true; c.wavPath = (dir / "out.wav").string(); c.seconds = sec;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 2000 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    CHECK(std::fabs(tx.occupiedHz() - 1000 * width) < 1, "occupied width %.0f Hz", tx.occupiedHz());
    std::ifstream f(c.wavPath, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (b.size() < 44 + 4 * (size_t)(48000 * (sec - 0.1))) { CHECK(false, "WAV of %zu bytes", b.size()); return; }
    std::vector<cf> air((b.size() - 44) / 4);
    double pw = 0, top = 0;
    for (size_t i = 0; i < air.size(); i++) { int16_t s[2]; std::memcpy(s, &b[44 + 4 * i], 4); air[i] = cf(s[0] / 32768.f, s[1] / 32768.f); pw += std::norm(air[i]) / air.size(); top = std::max(top, (double)std::abs(air[i])); }
    CHECK(top < 1, "the signal peaks at %.2f", top);
    double in = 0, out = 0;   // the channel, 10 Hz bins
    for (size_t o = 2 * 48000; o + 4800 <= air.size(); o += 48000)
        for (int k = 0; k < 4800; k += 4) {
            std::complex<double> s = 0, w = 1; const std::complex<double> st = std::polar(1.0, -2 * kPi * k / 4800);
            for (int i = 0; i < 4800; i++, w *= st) s += std::complex<double>(air[o + (size_t)i]) * (0.5 - 0.5 * std::cos(2 * kPi * i / 4800)) * w;
            (std::fabs((k < 2400 ? k : k - 4800) * 10.0) <= 500.0 * width + 400 ? in : out) += std::norm(s);
        }
    const double outDb = 10 * std::log10(out / in + 1e-30);
    CHECK(outDb < -40, "%.1f dB outside the channel", outDb);
    std::vector<double> env;   // what an envelope detector gets from the signal as sent: noise at 48 kHz would need the radio's own filter first
    for (const cf& x : air) env.push_back(std::abs(x));
    Normal nd;
    const double sigma = std::sqrt(pw / 1000 * 48.0 / width / 2);   // 30 dB in the channel
    for (cf& x : air) x = 0.2f * (x + cf((float)(sigma * nd()), (float)(sigma * nd())));   // and a weak input level
    KaanAmLane lane;
    run(lane, air, width);
    const KaanAmView v = lane.view();
    const std::vector<float> lr = lane.takeSound();
    CHECK(v.on, "%d kHz: no lock", width);
    CHECK(v.stereo, "%d kHz: no stereo", width);
    if (lr.size() / 2 < 48000 * 8) { CHECK(false, "%zu frames of sound", lr.size() / 2); return; }
    std::vector<double> gl, gr, sl, sr, sum;
    for (size_t i = 0; i < lr.size() / 2; i++) { gl.push_back(lr[2 * i]); gr.push_back(lr[2 * i + 1]); }
    for (size_t i = 0; i < air.size(); i++) { sl.push_back(side(false, i)); sr.push_back(side(true, i)); sum.push_back(sl.back() + sr.back()); }
    const double cl = match(gl, sl, 5), cr = match(gr, sr, 5), ce = match(env, sum, 5), xl = match(env, sl, 5);
    const double sepL = apart(gl, sl, sr, 5), sepR = apart(gr, sr, sl, 5);
    std::printf("%d kHz: signal %.1f dB, left %.3f, right %.3f, separation %.1f / %.1f dB, plain AM radio hears L+R %.3f (left alone %.3f), peak %.2f, outside %.1f dB\n", width, v.snrDb, cl, cr, sepL, sepR, ce, xl, top, outDb);
    CHECK(cl > 0.9 && cr > 0.9, "a side does not follow its own channel");
    CHECK(sepL > 15 && sepR > 15, "separation");
    CHECK(ce > 0.97, "the envelope is not L+R");
}

int main() {
    makeSides(48000 * 11);
    oneWidth(9);
    oneWidth(16);
    Normal nd;
    std::vector<cf> noise(48000 * 6), plain(48000 * 6);
    for (cf& x : noise) x = cf((float)(0.1 * nd()), (float)(0.1 * nd()));
    for (size_t i = 0; i < plain.size(); i++) plain[i] = cf((float)(0.3 * (1 + 0.8 * side(false, i)) + 0.002 * nd()), (float)(0.002 * nd()));
    KaanAmLane a, b;
    run(a, noise, 9);
    run(b, plain, 9);
    std::printf("noise alone: locked %d; plain AM: locked %d stereo %d, signal %.1f dB\n", a.view().on, b.view().on, b.view().stereo, b.view().snrDb);
    CHECK(!a.view().on, "noise alone locks");
    CHECK(b.view().on && !b.view().stereo, "plain AM");
    if (fails) { std::printf("%d FAILED\n", fails); return 1; }
    std::printf("kaanam ok\n");
    return 0;
}
