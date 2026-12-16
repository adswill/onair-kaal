// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAAL-AM (app/kaalapp/kaal_am.h): where every part of the signal sits, what a plain AM receiver (15 kHz filter, envelope) and a plain USB receiver
// (12 kHz) hear, that neither hears the stereo side, that the KAAL demodulator gives back left and right (also off tune), and the plain USB mode.
#include "kaal_am.h"
#include "kaalm_tx.h"
#include "auto_rx.h"
#include "dect2/dsp/fftutil.h"
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <thread>
#include <random>
#include <vector>

using namespace kaalapp;
using cd = std::complex<double>;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

constexpr double kFs = kKaalAmRate;
constexpr double kPi = 3.14159265358979323846;
constexpr size_t kN = 1 << 17;   // the analysed piece: 2.7 s

// zero-phase brick-wall band [lo, hi] Hz on a complex piece of kN samples
static std::vector<cd> brick(const std::vector<cd>& x, double lo, double hi) {
    std::vector<dect2::cf32> f(kN);
    for (size_t i = 0; i < kN; i++) f[i] = dect2::cf32((float)x[i].real(), (float)x[i].imag());
    dect2::Fft fft((int)kN);
    fft.forward(f.data());
    for (size_t k = 0; k < kN; k++) {
        const double hz = (k < kN / 2 ? (double)k : (double)k - (double)kN) * kFs / (double)kN;
        if (hz < lo || hz > hi) f[k] = 0;
    }
    fft.inverse(f.data());
    std::vector<cd> y(kN);
    for (size_t i = 0; i < kN; i++) y[i] = cd(f[i].real(), f[i].imag()) / (double)kN;
    return y;
}
static double power(const std::vector<cd>& x) { double p = 0; for (const cd& v : x) p += std::norm(v); return p / (double)x.size(); }
static std::vector<cd> realOf(const std::vector<double>& v) { std::vector<cd> o(v.size()); for (size_t i = 0; i < v.size(); i++) o[i] = v[i]; return o; }
// how well y follows the reference r (best gain, no lag): 10 log10(signal / rest), the first and last 0.2 s left out
static double matchDb(const std::vector<double>& y, const std::vector<double>& r) {
    const size_t a = 10000, b = y.size() - 10000;
    double my = 0, mr = 0;
    for (size_t i = a; i < b; i++) { my += y[i]; mr += r[i]; }
    my /= (double)(b - a); mr /= (double)(b - a);
    double yr = 0, rr = 0;
    for (size_t i = a; i < b; i++) { yr += (y[i] - my) * (r[i] - mr); rr += (r[i] - mr) * (r[i] - mr); }
    const double k = yr / rr;
    double e = 0, s = 0;
    for (size_t i = a; i < b; i++) { const double d = (y[i] - my) - k * (r[i] - mr); e += d * d; s += k * k * (r[i] - mr) * (r[i] - mr); }
    return 10 * std::log10(s / (e + 1e-30));
}
// the level of one tone in a real signal (Goertzel over the middle of it), dB of full scale
static double toneDb(const std::vector<float>& x, size_t from, size_t n, int stride, int ch, double hz) {
    cd acc = 0;
    for (size_t i = 0; i < n; i++) acc += (double)x[(from + i) * (size_t)stride + (size_t)ch] * std::polar(1.0, -2 * kPi * hz / kFs * (double)i);
    return 20 * std::log10(2 * std::abs(acc) / (double)n + 1e-15);
}

// music-like stereo: tones that belong to one side each, one in the middle, and a little noise on both
static std::vector<float> programme(double seconds) {
    const size_t n = (size_t)(seconds * kFs);
    std::vector<float> lr(2 * n);
    std::mt19937 rng(3);
    std::normal_distribution<float> nd(0.f, 0.02f);
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / kFs;
        const float mid = (float)(0.10 * std::sin(2 * kPi * 3000 * t) + 0.05 * std::sin(2 * kPi * 9500 * t));
        lr[2 * i] = (float)(0.25 * std::sin(2 * kPi * 400 * t)) + mid + nd(rng);     // left only: 400 Hz
        lr[2 * i + 1] = (float)(0.25 * std::sin(2 * kPi * 1000 * t)) + mid + nd(rng); // right only: 1 kHz
    }
    return lr;
}

// a steady stereo tone pair as the transmitter's audio source
class ToneSource : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) { const double t = (double)n_ / 48000; x[2 * i] = (float)(0.3 * std::sin(2 * kPi * 400 * t)); x[2 * i + 1] = (float)(0.3 * std::sin(2 * kPi * 1000 * t)); }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint64_t n_ = 0;
};

// the transmitter sends KAAL-AM and USB to a WAV file: I and Q in two channels at 48 kHz, as long as asked
static void wavRun(TxKind kind) {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("kaalam_test_" + std::to_string((int)kind) + "_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string path = (dir / "out.wav").string();
    KaalmTxConfig c;
    c.kind = kind;
    c.slot[0].source = std::make_shared<ToneSource>();
    c.toWav = true;
    c.wavPath = path;
    c.seconds = 3.0;
    KaalmTxController tx;
    std::string err;
    CHECK(tx.start(c, err), "start: %s", err.c_str());
    for (int i = 0; i < 600 && tx.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tx.stop();
    std::ifstream f(path, std::ios::binary);
    std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    f.close();   // Windows cannot remove a folder with an open file in it
    uint16_t ch = 0; uint32_t rate = 0, data = 0;
    if (b.size() >= 44) { std::memcpy(&ch, &b[22], 2); std::memcpy(&rate, &b[24], 4); std::memcpy(&data, &b[40], 4); }
    std::printf("WAV (%s): %u channels, %u Hz, %.2f s, %s\n", kind == TxKind::Usb ? "USB" : "KAAL-AM", ch, rate, data / 4.0 / 48000, tx.lastError().c_str());
    CHECK(ch == 2 && rate == 48000, "WAV format %u ch %u Hz", ch, rate);
    CHECK(std::fabs(data / 4.0 / 48000 - 3.0) < 0.05 && b.size() == 44 + (size_t)data, "WAV length %.2f s", data / 4.0 / 48000);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

int main() {
    wavRun(TxKind::KaalAm);
    wavRun(TxKind::Usb);
    const std::vector<float> in = programme(6.0);
    const size_t frames = in.size() / 2;

    // the modulator, in uneven blocks (the state must carry over exactly)
    KaalAmText sent;
    sent.stationName = "Kaal Radio"; sent.callsign = "PA3NL"; sent.nowPlaying = "Jamiroquai - Virtual Insanity"; sent.utc = 1765440000;
    KaalAmModulator mod;
    mod.setText(sent);
    std::vector<dect2::cf32> z;
    std::vector<float> M, S;
    {
        std::mt19937 rng(5);
        size_t at = 0;
        while (at < frames) {
            const size_t b = std::min(frames - at, (size_t)(1 + rng() % 7000));
            mod.process(in.data() + 2 * at, b, z);
            M.insert(M.end(), mod.lastM().begin(), mod.lastM().end());
            S.insert(S.end(), mod.lastS().begin(), mod.lastS().end());
            at += b;
        }
        KaalAmModulator one;
        one.setText(sent);
        std::vector<dect2::cf32> z1;
        one.process(in.data(), frames, z1);
        double d = 0;
        for (size_t i = 0; i < frames; i++) d = std::max(d, (double)std::abs(z1[i] - z[i]));
        CHECK(z.size() == frames && d < 1e-6, "block sizes change the signal: %g", d);
    }
    float peak = 0;
    for (const auto& v : z) peak = std::max({peak, std::fabs(v.real()), std::fabs(v.imag())});
    CHECK(peak <= 1.0f, "the output leaves +-1: %.3f", (double)peak);

    // the analysed piece: after the levellers settled
    const size_t from = frames - kN - 4000;
    std::vector<cd> zz(kN);
    std::vector<double> m(kN), s(kN);
    for (size_t i = 0; i < kN; i++) { zz[i] = cd(z[from + i].real(), z[from + i].imag()); m[i] = M[from + i]; s[i] = S[from + i]; }
    std::vector<cd> ac = zz;
    { cd mean = 0; for (const cd& v : zz) mean += v; mean /= (double)kN; for (cd& v : ac) v -= mean; }   // the sidebands, without the carrier
    const double total = power(ac);

    // 1. nothing outside the occupied band
    {
        const double inside = power(brick(ac, kKaalAmLowEdgeHz - 50, kKaalAmHighEdgeHz + 50));
        const double out = 10 * std::log10(std::max(1e-30, total - inside) / total);
        std::printf("outside %.0f .. %.0f Hz: %.1f dB of the sidebands\n", kKaalAmLowEdgeHz, kKaalAmHighEdgeHz, out);
        CHECK(out < -50, "power outside the band: %.1f dB", out);
    }
    // 2. a 15 kHz AM receiver (+-7.5 kHz, envelope): plays M, nothing of S, nothing of the pilot
    {
        const std::vector<cd> am = brick(zz, -7500, 7500);
        std::vector<double> env(kN);
        for (size_t i = 0; i < kN; i++) env[i] = std::abs(am[i]);
        std::vector<double> ref(kN);
        const std::vector<cd> mb = brick(realOf(m), -kKaalAmAudioHz, kKaalAmAudioHz);
        for (size_t i = 0; i < kN; i++) ref[i] = mb[i].real();
        const double db = matchDb(env, ref);
        std::printf("AM receiver vs M: %.1f dB\n", db);
        CHECK(db > 30, "the AM receiver does not play M cleanly: %.1f dB", db);
        // the 400 Hz tone (left) and the 1 kHz tone (right) come out equally loud: the envelope is mono
        std::vector<float> e(kN);
        for (size_t i = 0; i < kN; i++) e[i] = (float)env[i];
        const double l = toneDb(e, 0, kN, 1, 0, 400), r = toneDb(e, 0, kN, 1, 0, 1000);
        std::printf("AM receiver: 400 Hz %.1f dB, 1 kHz %.1f dB\n", l, r);
        CHECK(std::fabs(l - r) < 1.5, "the AM envelope is not mono: %.1f vs %.1f dB", l, r);
    }
    // 3. a 12 kHz USB receiver: plays M flat to 11.75 kHz, nothing of S
    {
        const std::vector<cd> usb = brick(zz, 0, 12000);
        std::vector<double> y(kN), ref(kN);
        const std::vector<cd> mb = brick(realOf(m), -kKaalAmExtHiHz, kKaalAmExtHiHz);
        for (size_t i = 0; i < kN; i++) { y[i] = usb[i].real(); ref[i] = mb[i].real(); }
        const double db = matchDb(y, ref);
        std::printf("USB receiver vs M (to 11.75 kHz): %.1f dB\n", db);
        CHECK(db > 20, "the USB receiver does not play M: %.1f dB", db);
        const std::vector<cd> sb = brick(zz, -14300, -8450);
        const std::vector<cd> sInUsb = brick(sb, 0, 12000);
        CHECK(power(sInUsb) < 1e-6 * power(sb) + 1e-20, "the stereo side reaches the USB receiver");
    }
    // 4. the stereo side and the pilot are there, at the planned level
    {
        const double side = power(brick(zz, -14300, -8450)), pil = power(brick(zz, kKaalAmSideCarrierHz - 30, kKaalAmSideCarrierHz + 30));
        const double car = std::norm(zz[0] - ac[0]);
        const double pdb = 10 * std::log10(pil / car);
        std::printf("pilot %.1f dB of the carrier, side %.1f dB of the sidebands\n", pdb, 10 * std::log10(side / total));
        CHECK(std::fabs(pdb - 20 * std::log10(kKaalAmPilotLevel)) < 1.0, "pilot at %.1f dB", pdb);
        CHECK(side > 0.01 * total, "the stereo side is missing");
    }
    // 5. the KAAL demodulator: left and right back, also 150 Hz off tune and with noise 40 dB under the carrier
    for (const double off : {0.0, 150.0}) {
        std::vector<dect2::cf32> rx(z.size());
        std::mt19937 rng(9);
        std::normal_distribution<float> nd(0.f, 0.0025f);
        for (size_t i = 0; i < z.size(); i++) rx[i] = z[i] * std::polar(1.f, (float)(2 * kPi * off / kFs * (double)i)) + dect2::cf32(nd(rng), nd(rng));
        KaalAmDemodulator dem;
        std::vector<float> lr;
        for (size_t at = 0; at < rx.size(); at += 4800) dem.process(rx.data() + at, std::min<size_t>(4800, rx.size() - at), lr);
        const size_t a = frames - 96000, n = 72000;
        const double lL = toneDb(lr, a, n, 2, 0, 400), lR = toneDb(lr, a, n, 2, 0, 1000), rL = toneDb(lr, a, n, 2, 1, 400), rR = toneDb(lr, a, n, 2, 1, 1000);
        std::printf("off %.0f Hz: locked %d stereo %d offset %.1f Hz pilot %.1f dB | left: 400 Hz %.1f, 1 kHz %.1f | right: 400 Hz %.1f, 1 kHz %.1f dB\n",
                    off, dem.locked(), dem.stereo(), dem.carrierOffsetHz(), (double)dem.pilotDb(), lL, lR, rL, rR);
        CHECK(dem.locked() && dem.stereo(), "the demodulator did not lock or did not find the pilot (off %.0f Hz)", off);
        CHECK(std::fabs(dem.carrierOffsetHz() - off) < 2, "carrier offset %.1f Hz, expected %.0f", dem.carrierOffsetHz(), off);
        CHECK(lL - lR > 25 && rR - rL > 25, "stereo separation below 25 dB (off %.0f Hz)", off);
        const KaalAmText got = dem.text();
        std::printf("  text: %llu frames, '%s' '%s' '%s' utc %u\n", (unsigned long long)dem.textFrames(), got.stationName.c_str(), got.callsign.c_str(), got.nowPlaying.c_str(), got.utc);
        CHECK(got == sent && got.utc == sent.utc, "the station text did not arrive (off %.0f Hz)", off);
    }
    // 6. plain USB: one sideband from 45 Hz to 11.75 kHz, nothing below the carrier (measured through a Hann window: a bare cut leaks about -42 dB)
    {
        KaalAmModulator usb(KaalAmMode::Usb);
        std::vector<dect2::cf32> u;
        usb.process(in.data(), frames, u);
        std::vector<cd> uu(kN);
        for (size_t i = 0; i < kN; i++) uu[i] = cd(u[from + i].real(), u[from + i].imag()) * (0.5 - 0.5 * std::cos(2 * kPi * (double)i / (double)kN));
        const double all = power(uu), neg = power(brick(uu, -24000, 0)), up = power(brick(uu, 0, kKaalUsbHiHz + 50));
        std::printf("USB mode: below the carrier %.1f dB, inside 0 .. 11.8 kHz %.2f of it\n", 10 * std::log10(neg / all), up / all);
        CHECK(neg < 1e-5 * all, "USB mode sends below the carrier");
        CHECK(up > 0.999 * all, "USB mode sends outside its band");
        std::vector<float> re(kN);
        for (size_t i = 0; i < kN; i++) re[i] = (float)uu[i].real();
        CHECK(toneDb(re, 0, kN, 1, 0, 9500) > toneDb(re, 0, kN, 1, 0, 3000) - 12, "USB mode lost the top");
        // the bass is there (3 to 7 dB up: a receiver's filter takes that off again), and hard-driven sound never passes full scale yet comes near it
        KaalAmModulator bass(KaalAmMode::Usb);
        const size_t n = 6 * 48000;
        std::vector<float> s(2 * n);
        for (size_t i = 0; i < n; i++) s[2 * i] = s[2 * i + 1] = (float)(0.04 * (std::sin(2 * kPi * 80 * (double)i / 48000) + std::sin(2 * kPi * 1000 * (double)i / 48000)));
        u.clear();
        bass.process(s.data(), n, u);
        std::vector<float> b(kN);
        for (size_t i = 0; i < kN; i++) b[i] = u[n - kN + i].real();
        const double low = toneDb(b, 0, kN, 1, 0, 80) - toneDb(b, 0, kN, 1, 0, 1000);
        KaalAmModulator loud(KaalAmMode::Usb);
        loud.setLoudness(1);
        uint32_t r = 1;
        for (size_t i = 0; i < n; i++) { r = r * 1664525u + 1013904223u; s[2 * i] = s[2 * i + 1] = (i / 9000) % 3 ? ((r >> 31) ? 0.95f : -0.95f) : (float)std::sin(2 * kPi * 60 * (double)i / 48000); }
        u.clear();
        loud.process(s.data(), n, u);
        float peak = 0;
        for (const auto& q : u) peak = std::max(peak, std::abs(q));
        std::printf("USB mode: 80 Hz %.1f dB above 1 kHz, loudest peak %.2f\n", low, peak);
        CHECK(low > 2 && low < 8, "USB mode lost the bass");
        CHECK(peak > 0.7f && peak < 0.96f, "USB mode's peaks are not held");
        // Bass notes over a steady 1 kHz tone. Heard through SDR++'s volume control as it comes, the tone is pumped less than without the help; on a receiver that
        // leaves the volume alone, "clean" is the steadier one. A 12 Hz tone holds the level up when the music stops. The tone's level in 25 ms pieces, its spread in dB.
        auto spread = [&](int clean, double up, double down) {   // clean -1: the sound as it is, without any of it
            KaalAmModulator m(KaalAmMode::Usb);
            m.setUsbClean(clean == 1);
            for (size_t i = 0; i < n; i++) s[2 * i] = s[2 * i + 1] = (float)(0.06 * std::sin(2 * kPi * 1000 * (double)i / 48000) + ((i / 12000) % 2 ? 0.3 * std::sin(2 * kPi * 120 * (double)i / 48000) : 0.0));
            std::vector<dect2::cf32> q;
            m.process(s.data(), n, q);
            if (clean < 0) for (size_t i = 0; i < n; i++) q[i] = dect2::cf32(s[2 * i], 0);
            double level = 0.2, lo = 1e9, hi = -1e9;
            std::vector<float> piece(1200);
            for (size_t i = 0; i < n; i++) {
                const double v = q[i].real(), a = std::fabs(v);
                level += (a - level) * (a > level ? up : down) / 48000;
                piece[i % 1200] = (float)(v / level);
                if (i % 1200 == 1199 && i > 4 * 48000) { const double d = toneDb(piece, 0, 1200, 1, 0, 1000); lo = std::min(lo, d); hi = std::max(hi, d); }
            }
            return hi - lo;
        };
        const double helped = spread(0, 50, 5), bare = spread(-1, 50, 5), wrong = spread(0, 0, 0), clean = spread(1, 0, 0);
        std::printf("USB mode in SDR++: the tone moves %.1f dB (%.1f without the help); volume left alone: %.1f dB (%.1f with the help)\n", helped, bare, clean, wrong);
        CHECK(helped < 0.5 * bare, "SDR++'s volume control still pumps");
        CHECK(clean < 0.75 * wrong, "the clean USB sound still counters a volume control that is not there");
    }
    // 7. the app's receiver finds KAAL-AM by itself, says stereo, and plays it
    {
        AutoReceiver rx;
        rx.setSilent(true);
        rx.configure(kFs);
        size_t tapped = 0;
        rx.setAudioTap([&](const int16_t*, size_t n) { tapped += n; });
        for (size_t at = 0; at < z.size(); at += 4096) rx.feed(z.data() + at, std::min<size_t>(4096, z.size() - at));
        const AutoView v = rx.view();
        std::printf("auto receiver: kind %d, station '%s', %s, %zu samples played\n", (int)v.kind, v.stationName.c_str(), v.quality.c_str(), tapped);
        CHECK(v.kind == AutoKind::Music && v.stationName == sent.stationName && v.callsign == sent.callsign && v.nowPlaying == sent.nowPlaying && v.quality == "Stereo",
              "the auto receiver did not pick KAAL-AM with its text");
        CHECK(tapped > 48000, "KAAL-AM was not played");
    }
    // 8. no pumping: bass hits coming and going must not move a steady voice-band tone (the middle band once held the bass, and
    //    the hits reached the final limiter: the tone swung by about 10 dB), at the usual and the loudest setting
    for (float loud : {kKaalAmLoudnessDefault, 1.0f}) {
        KaalAmModulator m;
        m.setLoudness(loud);
        const size_t N = 48000 * 12;
        std::vector<float> lr(2 * N), M;
        for (size_t i = 0; i < N; i++) {
            const double t = (double)i / 48000;
            const float v = (float)(0.05 * std::sin(2 * M_PI * 1000 * t) + (std::fmod(t, 1.0) < 0.25 ? 0.5 * std::sin(2 * M_PI * 70 * t) : 0));
            lr[2 * i] = lr[2 * i + 1] = v;
        }
        std::vector<dect2::cf32> iq;
        for (size_t a = 0; a < N; a += 4800) { iq.clear(); m.process(lr.data() + 2 * a, 4800, iq); M.insert(M.end(), m.lastM().begin(), m.lastM().end()); }
        double lo = 1e9, hi = -1e9;
        for (size_t a = N / 2; a + 960 <= N; a += 960) {   // the tone's level in 20 ms Hann windows over the second half
            double c = 0, q = 0, ws = 0;
            for (size_t i = 0; i < 960; i++) { const double h = 0.5 - 0.5 * std::cos(2 * M_PI * (i + 0.5) / 960); ws += h; const double p = 2 * M_PI * 1000 * (double)(a + i) / 48000; c += h * M[a + i] * std::cos(p); q += h * M[a + i] * std::sin(p); }
            const double l = 20 * std::log10(2 * std::hypot(c, q) / ws + 1e-12);
            lo = std::min(lo, l); hi = std::max(hi, l);
        }
        std::printf("pumping at loudness %.0f %%: the tone moves %.1f dB\n", 100.0 * loud, hi - lo);
        CHECK(hi - lo < (loud > 0.9f ? 4.0 : 1.5), "bass hits pump the rest of the programme");
    }
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::puts("OK");
    return 0;
}
