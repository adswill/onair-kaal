// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-AM 1.8 (KaalAmMode::Digital): the AM part plus a KAAL-M block below the carrier (kaal_am.h).
//  1. The spectrum: nothing past the new edges (the 1.7 layout reached -15.7 kHz), and no pilot or text subcarrier.
//  2. The block through noise, brought down by the demodulator: a KAAL-M decoder of kKaalAmBlockProfile locks, reads the station's name and now
//     playing text, gets the picture, and plays stereo (left and right different, as sent).
//  3. The AM part still plays the programme (an envelope detector, as any AM radio).
//  4. The digital sound and the AM sound are in step (kKaalAmLeadSec), so falling back from one to the other is no jump.
#include "kaal_am.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/kaalm_decoder.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using namespace kaalapp;
using namespace dect2;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

// left: 440 Hz with a slow beat, right: 660 Hz; clicks at uneven times on both (for the timing), quiet noise for something to code
static std::vector<float> programme(double sec) {
    const size_t n = (size_t)(sec * 48000);
    std::vector<float> x(2 * n);
    std::mt19937 rng(5);
    std::normal_distribution<double> nd(0, 1);
    std::vector<double> at;   // clicks at uneven times (0.3 to 1.3 s apart), so only one lag lines them up
    std::uniform_real_distribution<double> gap(0.3, 1.3);
    for (double t = 0.2; t < sec; t += gap(rng)) at.push_back(t);
    size_t next = 0;
    for (size_t i = 0; i < n; i++) {
        const double t = i / 48000.0;
        while (next + 1 < at.size() && t > at[next] + 0.004) next++;
        const double click = t >= at[next] && t < at[next] + 0.004 ? 0.5 * std::sin(2 * M_PI * 2000 * t) : 0.0;
        x[2 * i] = (float)(0.3 * std::sin(2 * M_PI * 440 * t) * (0.7 + 0.3 * std::sin(2 * M_PI * 0.5 * t)) + click + 0.01 * nd(rng));
        x[2 * i + 1] = (float)(0.3 * std::sin(2 * M_PI * 660 * t) + click + 0.01 * nd(rng));
    }
    return x;
}

// the clicks' envelope: the mono sum's level at 2 kHz (the clicks' tone), averaged over 4 ms; the 440 and 660 Hz tones fall 25 dB under
static std::vector<double> envelope(const std::vector<float>& x) {
    const size_t n = x.size() / 2, L = 192;
    std::vector<std::complex<double>> d(n);
    for (size_t i = 0; i < n; i++) d[i] = ((double)x[2 * i] + x[2 * i + 1]) * std::polar(1.0, -2 * M_PI * 2000 * (double)i / 48000);
    std::vector<double> e(n, 0.0);
    std::complex<double> acc = 0;
    for (size_t i = 0; i < n; i++) { acc += d[i]; if (i >= L) acc -= d[i - L]; e[i] = std::abs(acc) / L; }
    return e;
}

// best lag (in samples, b later than a) of the click envelopes over +-maxLag: coarse in steps of 8, then fine
static long lagOf(const std::vector<float>& a, const std::vector<float>& b, size_t from, size_t len, long maxLag, double& corr) {
    const std::vector<double> ea = envelope(a), eb = envelope(b);
    auto score = [&](long lag) {
        double xy = 0, xx = 0, yy = 0, sx = 0, sy = 0;
        size_t k = 0;
        for (size_t i = from; i < from + len && i < ea.size(); i += 4) {
            const long j = (long)i + lag;
            if (j < 0 || (size_t)j >= eb.size()) continue;
            sx += ea[i]; sy += eb[(size_t)j]; xy += ea[i] * eb[(size_t)j]; xx += ea[i] * ea[i]; yy += eb[(size_t)j] * eb[(size_t)j]; k++;
        }
        if (k < 100) return -2.0;
        const double c = xy - sx * sy / k, vx = xx - sx * sx / k, vy = yy - sy * sy / k;
        return c / std::sqrt(vx * vy + 1e-30);
    };
    long best = 0;
    corr = -2;
    for (long lag = -maxLag; lag <= maxLag; lag += 8) { const double c = score(lag); if (c > corr) { corr = c; best = lag; } }
    const long c0 = best;
    for (long lag = c0 - 8; lag <= c0 + 8; lag++) { const double c = score(lag); if (c > corr) { corr = c; best = lag; } }
    return best;
}

int main(int argc, char** argv) {
    const double sec = argc > 1 ? std::atof(argv[1]) : 20;
    const auto pid = (kaalm::ProfileId)kKaalAmBlockProfile;
    const std::vector<float> pcm = programme(sec);

    // the block: one KAAL-M station of the same sound
    kaalm::Generator g;
    g.setProfile(pid);
    kaalm::SlotInput in;
    in.channels = 2; in.name = "Radio Amber"; in.callsign = "AMBR"; in.pcm = pcm;
    g.setSlot(0, in);
    kaalm::StationMetadata md;
    md.stationName = "Radio Amber"; md.callsign = "AMBR"; md.nowPlaying = "Test tones";
    g.setMetadata(md);
    g.setSlotMetadata(0, md);
    kaalm::Picture pic; pic.id = 7; pic.title = "cover";
    for (int i = 0; i < 900; i++) pic.data.push_back((uint8_t)(i * 13 + 5));
    g.setPictures({pic});
    std::vector<cf32> blk = g.renderBaseband();
    blk.resize(pcm.size() / 2, cf32(0, 0));

    KaalAmModulator mod(KaalAmMode::Digital);
    std::vector<cf32> iq;
    for (size_t o = 0; o < pcm.size() / 2; o += 4800) {
        const size_t n = std::min<size_t>(4800, pcm.size() / 2 - o);
        mod.process(pcm.data() + 2 * o, n, iq, blk.data() + o);
    }

    // 1. the spectrum, relative to the carrier: outside the edges nothing above -60 dB a bin
    {
        const int N = 4096;
        Fft f(N);
        std::vector<double> psd(N, 0.0);
        std::vector<cf32> buf(N);
        int frames = 0;
        for (size_t o = 48000; o + N < iq.size(); o += N) {
            for (int k = 0; k < N; k++) { const double w = 0.5 - 0.5 * std::cos(2 * M_PI * k / N); buf[(size_t)k] = iq[o + (size_t)k] * (float)w; }
            f.forward(buf.data());
            for (int k = 0; k < N; k++) psd[(size_t)k] += std::norm(buf[(size_t)k]);
            frames++;
        }
        const double bin = 48000.0 / N;
        auto at = [&](double hz) { const int k = (int)std::lround(hz / bin); return psd[(size_t)((k % N + N) % N)]; };
        const double car = at(0);
        double worst = -200, worstHz = 0, inBlock = -200;
        for (int k = -N / 2; k < N / 2; k++) {
            const double hz = k * bin;
            const double db = 10 * std::log10(at(hz) / car + 1e-30);
            if (std::fabs(hz) > kKaalAmSideShiftHz - kKaalAmBlockHalfHz + 300 && std::fabs(hz) < kKaalAmDigitalHighEdgeHz) inBlock = std::max(inBlock, db);
            if (std::fabs(hz) > kKaalAmDigitalHighEdgeHz + 600 && db > worst) { worst = db; worstHz = hz; }
        }
        const double pilot = 10 * std::log10(at(kKaalAmSideCarrierHz) / car + 1e-30), text = 10 * std::log10(at(kKaalAmDataHz) / car + 1e-30);
        printf("spectrum: width %.1f kHz (1.7: %.1f), block peak %.0f dB, worst outside %.0f dB at %.0f Hz, at the old pilot %.0f dB, old text %.0f dB\n",
               kKaalAmDigitalWidthHz / 1e3, kKaalAmWidthHz / 1e3, inBlock, worst, worstHz, pilot, text);
        CHECK(worst < -60, "something at %.0f Hz, %.0f dB", worstHz, worst);
        CHECK(text < -60, "the old text subcarrier is still there (%.0f dB)", text);
        CHECK(kKaalAmDigitalWidthHz < kKaalAmWidthHz, "wider than 1.7's layout");
    }

    // noise: the block at about 24 dB over the noise in its own band
    std::mt19937 rng(11);
    std::normal_distribution<double> nd(0, 1);
    double pw = 0;
    for (size_t i = 48000; i < iq.size(); i++) pw += std::norm(iq[i]);
    pw /= (double)(iq.size() - 48000);
    const double carrier = std::pow(0.33, 2);                                   // kKaalAmOutScale squared: the carrier's power
    const double blockPw = carrier * std::pow(10.0, kKaalAmBlockDb / 10);
    const double n0 = blockPw / std::pow(10.0, 24.0 / 10) / (2 * kKaalAmBlockHalfHz);   // per Hz
    const double sigma = std::sqrt(n0 * 48000 / 2);
    for (auto& v : iq) v += cf32((float)(sigma * nd(rng)), (float)(sigma * nd(rng)));
    printf("signal power %.4f, carrier %.4f, noise %.2e (CNR %.0f dB in 10 kHz)\n", pw, carrier, sigma * sigma * 2, 10 * std::log10(carrier / (n0 * 10000)));

    // 2. + 3. the demodulator: AM sound, and the block for a KAAL-M decoder
    KaalAmDemodulator dem;
    dem.setBlock(true);
    std::vector<float> am;
    std::vector<cf32> bb;
    for (size_t o = 0; o < iq.size(); o += 4800) {
        const size_t n = std::min<size_t>(4800, iq.size() - o);
        dem.process(iq.data() + o, n, am);
        dem.takeBlock(bb);
    }
    CHECK(dem.locked(), "carrier not held");
    CHECK(!dem.stereo(), "a pilot heard where there is none");
    CHECK(bb.size() == iq.size(), "block baseband %zu samples for %zu", bb.size(), iq.size());
    KaalmDecoder d(pid);
    d.configure(48000);
    std::vector<float> dig;
    for (size_t o = 0; o < bb.size(); o += 4000) {
        d.feed(bb.data() + o, std::min<size_t>(4000, bb.size() - o));
        const std::vector<float> a = d.takeAudio();
        dig.insert(dig.end(), a.begin(), a.end());
    }
    KaalDecoderStatus st;
    d.status(st);
    printf("block: %s, frames ok %llu, name '%s', now playing '%s', pictures %zu, audio %.1f s, %d channels\n", st.summary.c_str(),
           (unsigned long long)st.framesOk, d.stationName().c_str(), d.nowPlaying().c_str(), d.pictures().size(), dig.size() / 96000.0, d.audioChannels());
    CHECK(st.state == 2, "the block is not locked");
    CHECK(d.stationName() == "Radio Amber" && d.nowPlaying() == "Test tones", "text '%s' '%s'", d.stationName().c_str(), d.nowPlaying().c_str());
    CHECK(d.pictures().size() == 1 && d.pictures()[0].data == pic.data, "picture (%zu)", d.pictures().size());
    CHECK(d.audioChannels() == 2 && dig.size() > (size_t)(sec * 0.5 * 96000), "audio %zu", dig.size());

    // the stereo: left at 440 Hz, right at 660 Hz; each must carry mostly its own tone
    if (dig.size() > 96000 * 4) {
        auto tone = [&](const std::vector<float>& x, int ch, double hz) {
            std::complex<double> s = 0;
            const size_t n0 = x.size() / 2 - 96000, n1 = x.size() / 2 - 48000;
            for (size_t i = n0; i < n1; i++) s += (double)x[2 * i + ch] * std::polar(1.0, -2 * M_PI * hz * (double)i / 48000);
            return std::abs(s) / (double)(n1 - n0);
        };
        const double l440 = tone(dig, 0, 440), l660 = tone(dig, 0, 660), r440 = tone(dig, 1, 440), r660 = tone(dig, 1, 660);
        printf("digital stereo: left 440 %.3f / 660 %.3f, right 440 %.3f / 660 %.3f\n", l440, l660, r440, r660);
        CHECK(l440 > 5 * l660 && r660 > 5 * r440, "not stereo");
        const double a440 = tone(am, 0, 440), a660 = tone(am, 0, 660);
        printf("AM part: 440 %.3f, 660 %.3f (mono: both)\n", a440, a660);
        CHECK(a440 > 0.03 && a660 > 0.03, "the AM part does not carry the programme");
    }

    // 4. in step. Each output against the sound sent: the AM part comes out a fixed delay after its input; the digital sound starts at the lock,
    // so its delay is the input fed when its last piece came out minus where in the programme that piece ends.
    if (dig.size() > 96000 * 10) {
        double ca = 0, cd = 0;
        const long amDelay = lagOf(pcm, am, 48000 * 6, 48000 * 4, 48000 * 4, ca);     // am[i + amDelay] = pcm[i]
        const long digOff = -lagOf(pcm, dig, 48000 * 8, 48000 * 4, 48000 * 4, cd);     // dig[k] = pcm[k + digOff]
        const long digDelay = (long)(bb.size()) - ((long)(dig.size() / 2) + digOff);
        printf("delay from the sound sent: AM %.3f s (match %.2f), digital %.3f s (match %.2f): digital later by %.3f s; kKaalAmLeadSec %.3f\n",
               amDelay / 48000.0, ca, digDelay / 48000.0, cd, (digDelay - amDelay) / 48000.0, kKaalAmLeadSec);
        CHECK(ca > 0.8 && cd > 0.8, "no clear match");
        CHECK(std::labs(digDelay - amDelay) < 48000 / 4, "the digital and AM sound are %.3f s apart", (digDelay - amDelay) / 48000.0);
    }
    // 5. a receiver whose clock is 100 ppm off: the sidebands drift apart (+-0.86 Hz), which the join must follow (a windowed-sinc resampler, as an ADC on
    // another clock would give)
    {
        std::vector<cf32> r(iq.size(), cf32(0));
        const int H = 32;
        for (size_t i = 0; i < iq.size(); i++) {
            const double t = (double)i * (1 + 100e-6), f = t - std::floor(t);
            const long k = (long)t;
            std::complex<double> s = 0;
            for (int j = -H + 1; j <= H; j++) {
                const long m = k + j;
                if (m < 0 || m >= (long)iq.size()) continue;
                const double x = j - f, w = 0.5 + 0.5 * std::cos(M_PI * x / H), sn = std::fabs(x) < 1e-9 ? 1 : std::sin(M_PI * x) / (M_PI * x);
                s += std::complex<double>(iq[(size_t)m].real(), iq[(size_t)m].imag()) * (sn * w);
            }
            r[i] = cf32((float)s.real(), (float)s.imag());
        }
        KaalAmDemodulator d2;
        d2.setBlock(true);
        std::vector<float> am2;
        std::vector<cf32> bb2;
        for (size_t o = 0; o < r.size(); o += 4800) { d2.process(r.data() + o, std::min<size_t>(4800, r.size() - o), am2); d2.takeBlock(bb2); }
        KaalmDecoder k2(pid);
        k2.configure(48000);
        for (size_t o = 0; o < bb2.size(); o += 4000) { k2.feed(bb2.data() + o, std::min<size_t>(4000, bb2.size() - o)); k2.takeAudio(); }
        KaalDecoderStatus s2;
        k2.status(s2);
        printf("100 ppm off: %s, frames ok %llu, bad %llu\n", s2.summary.c_str(), (unsigned long long)s2.framesOk, (unsigned long long)s2.framesBad);
        CHECK(s2.state == 2 && s2.framesBad <= 1 && s2.framesOk >= st.framesOk - 1, "100 ppm off: %llu ok, %llu bad", (unsigned long long)s2.framesOk,
              (unsigned long long)s2.framesBad);
    }
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
