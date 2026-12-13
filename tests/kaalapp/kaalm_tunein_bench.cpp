// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Developer tool: how long a KAAL-M listener waits after tuning in at a random moment, and where that time goes.
//   kaalm_tunein_bench [trials=24] [apptrials=6] [pics=1] [ids=0,12,233,7,15,18]
// core: KaalmReceiver fed the profile-rate baseband (noise in the signal's own width), cut at a random point of the first four superframes:
//   sync    = first preamble lock (OfdmStream acquire)
//   frame   = first superframe with a CRC-good control block (the whole interleaved superframe has arrived and decoded)
//   audio   = first decoded audio out of the receiver
//   svc     = service name (control block slot name / compact metadata), name = metadata station name, pic = first complete picture (5000-byte cover)
//   decode  = wall ms of the feed() call that decoded the first superframe on this machine
// app: AutoReceiver (the app's receiver) at the rtl_tcp rate with a 1.2 kHz carrier offset and 30 ppm: detector verdict (width variants only),
//   picked (view says Music), first audible audio at its tap, name shown in the view. The sound card start (AudioOut, 4800 frames = 0.1 s) comes on top.
// Each cell is run at a strong SNR (need + 15 dB) and at the profile's threshold (need + 1 dB); median and worst over the trials.
#include "auto_rx.h"
#include "dect2/kaalm/receiver.h"
#include "kaalm_testsig.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace dect2;
using namespace dect2::kaalm;
using namespace kaalsig;
using Clock = std::chrono::steady_clock;

namespace {
struct Sig { ProfileId id; double rate = 0; std::vector<cf32> bb; double pw = 0; };

Sig makeSignal(ProfileId id, int sf, bool pics) {
    const BroadcastProfile& p = profileById(id);
    Generator g;
    g.setProfile(id);
    const double sec = sf * p.superframeSeconds();
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1;
        in.pcm.resize((size_t)(sec * 48000) * (size_t)in.channels);
        SineSrc src(440.0 * (1 + s), in.channels);
        src.read(in.pcm.data(), in.pcm.size() / (size_t)in.channels);
        in.name = slotName(s); in.callsign = std::string("CALL") + (char)('A' + s);
        g.setSlot(s, in);
    }
    StationMetadata md;
    md.broadcastName = "Tune-in Test Radio"; md.stationName = "TuneIn One"; md.callsign = "CALLA"; md.nowPlaying = "Artist - A song title of some length";
    md.bio = "A station that plays test tones all day long, with a short description of the programme."; md.country = "LT"; md.language = "en";
    g.setMetadata(md);
    if (pics) {
        Picture pic; pic.id = 1; pic.title = "Cover"; pic.data.resize(5000);
        std::mt19937 r(5);
        for (auto& b : pic.data) b = (uint8_t)r();
        g.setPictures({pic});
    }
    Sig s; s.id = id; s.rate = p.sampleRate; s.bb = g.renderBaseband();
    for (const auto& v : s.bb) s.pw += std::norm(v);
    s.pw /= (double)s.bb.size();
    return s;
}

struct Core { double sync = -1, frame = -1, audio = -1, svc = -1, name = -1, pic = -1, decodeMs = -1; };

Core coreTrial(const Sig& s, double startSec, double snrDb, unsigned seed, double limitSec, bool wantPic) {
    const BroadcastProfile& p = profileById(s.id);
    KaalmReceiver rx(s.id);
    const size_t from = (size_t)(startSec * s.rate), chunk = (size_t)(0.02 * s.rate);
    const double nPow = s.pw / std::pow(10.0, snrDb / 10.0) * (s.rate / p.widthHz());
    std::mt19937 rng(seed);
    std::normal_distribution<float> nd(0.f, (float)std::sqrt(nPow / 2));
    std::vector<cf32> buf;
    Core c;
    for (size_t o = from; o < s.bb.size(); o += chunk) {
        const size_t n = std::min(chunk, s.bb.size() - o);
        buf.assign(s.bb.begin() + (long)o, s.bb.begin() + (long)(o + n));
        for (auto& v : buf) v += cf32(nd(rng), nd(rng));
        const double t = (double)(o + n - from) / s.rate;
        const auto w0 = Clock::now();
        rx.feedBaseband(buf.data(), n);
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - w0).count();
        const KaalmStatus& st = rx.status();
        if (c.sync < 0 && st.locked) c.sync = t;
        if (c.frame < 0 && !st.slots.empty() && st.slots[0].controlOk) { c.frame = t; c.decodeMs = ms; }
        if (c.audio < 0 && !rx.takeAudio().empty()) c.audio = t;
        if (c.svc < 0 && !st.slots.empty() && !st.slots[0].name.empty()) c.svc = t;
        if (c.name < 0 && !rx.metadata(0).stationName.empty()) c.name = t;
        if (c.svc < 0 && c.name >= 0) c.svc = c.name;   // the compact ladder sends the slot name as metadata
        if (wantPic && c.pic < 0 && rx.pictureCount() > 0) c.pic = t;
        const bool done = c.audio >= 0 && c.svc >= 0 && c.name >= 0 && (!wantPic || c.pic >= 0);
        if (done || t > limitSec) break;
    }
    return c;
}

struct App { double det = -1, pick = -1, audible = -1, name = -1; };

App appTrial(const Sig& s, double startSec, double snrDb, double limitSec) {
    const BroadcastProfile& p = profileById(s.id);
    const size_t from = (size_t)(startSec * s.rate), to = std::min(s.bb.size(), from + (size_t)((limitSec + 1) * s.rate));
    std::vector<cf32> cut(s.bb.begin() + (long)from, s.bb.begin() + (long)to);
    const double rate = p.widthHz() > 200e3 ? 4 * kRtl : kRtl;   // a wide row needs a wider tuner rate
    std::vector<cf32> q;
    {
        RationalResampler rs;
        rs.configure(s.rate, rate * (1.0 + 30e-6));
        rs.process(cut.data(), cut.size(), q);
        double pw = 0;
        for (auto& v : q) pw += std::norm(v);
        pw /= (double)q.size();
        const double nPow = pw / std::pow(10.0, snrDb / 10.0) * (rate / p.widthHz());
        std::mt19937 rng(7);
        std::normal_distribution<double> nd(0, std::sqrt(nPow / 2));
        const double gain = 0.25 / std::sqrt(pw + nPow);
        double ph = 0;
        auto quant = [](double v) { const double x = std::max(-1.0, std::min(1.0, v)); return (float)((std::lround(127.5 + 127.5 * x) - 127.5) / 127.5); };
        for (auto& v : q) {
            const cf32 z = v * cf32((float)std::cos(ph), (float)std::sin(ph));
            ph += 2 * M_PI * 1200.0 / rate;
            v = cf32(quant(gain * (z.real() + nd(rng))), quant(gain * (z.imag() + nd(rng))));
        }
    }
    kaalapp::AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(rate);
    App a;
    double now = 0;
    rx.setAudioTap([&](const int16_t* x, size_t n) {
        int pk = 0;
        for (size_t i = 0; i < n; i++) pk = std::max(pk, std::abs((int)x[i]));
        if (a.audible < 0 && pk > 655) a.audible = now;
    });
    const size_t chunk = 16384;
    for (size_t o = 0; o < q.size(); o += chunk) {
        const size_t n = std::min(chunk, q.size() - o);
        now = (double)(o + n) / rate;
        rx.feed(q.data() + o, n);
        if (a.det < 0 && !rx.detectorCandidates().empty()) a.det = now;
        const auto v = rx.viewShared();
        if (a.pick < 0 && v && v->kind == kaalapp::AutoKind::Music) a.pick = now;
        if (a.name < 0 && v && v->kind == kaalapp::AutoKind::Music && (!v->stationName.empty() || (!v->stations.empty() && !v->stations[0].name.empty()))) a.name = now;
        if (a.audible >= 0 && a.name >= 0) break;
    }
    return a;
}

struct Stat { double med = -1, worst = -1; int miss = 0; };
Stat stat(std::vector<double> v) {
    Stat s;
    std::vector<double> ok;
    for (double x : v) { if (x < 0) s.miss++; else ok.push_back(x); }
    if (ok.empty()) return s;
    std::sort(ok.begin(), ok.end());
    s.med = ok[ok.size() / 2]; s.worst = ok.back();
    return s;
}
std::string fmt(const Stat& s) {
    char b[64];
    if (s.med < 0) std::snprintf(b, sizeof b, "   --   ");
    else if (s.miss) std::snprintf(b, sizeof b, "%4.1f/%4.1f!%d", s.med, s.worst, s.miss);
    else std::snprintf(b, sizeof b, "%4.1f/%4.1f", s.med, s.worst);
    return b;
}
}  // namespace

int main(int argc, char** argv) {
    int trials = 24, appTrials = 6;
    bool pics = true;
    std::vector<int> ids = {0, 12, 233, 7, 15, 18};
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!std::strncmp(a, "trials=", 7)) trials = std::atoi(a + 7);
        else if (!std::strncmp(a, "apptrials=", 10)) appTrials = std::atoi(a + 10);
        else if (!std::strncmp(a, "pics=", 5)) pics = std::atoi(a + 5) != 0;
        else if (!std::strncmp(a, "ids=", 4)) { ids.clear(); for (const char* c = a + 4; *c;) { ids.push_back(std::atoi(c)); while (*c && *c != ',') c++; if (*c) c++; } }
    }
    std::printf("med/worst seconds from tune-in (!n = n trials never got there)\n");
    for (int idv : ids) {
        const ProfileId id = (ProfileId)idv;
        const BroadcastProfile& p = profileById(id);
        const double F = p.superframeSeconds();
        const int recs = p.pictureRecordsPerSlot();
        const int cycle = pics ? (recs > 0 ? (21 + recs - 1) / recs : 30) : 0;   // 5000 B = 20 chunks + 1 info record
        const int sf = 4 + std::max(std::min(cycle, 30), (int)std::ceil(40.0 / F)) + 3;   // at least 40 s after the tune-in window: the metadata carousel
        const auto g0 = Clock::now();
        const Sig s = makeSignal(id, sf, pics);
        const double genSec = std::chrono::duration<double>(Clock::now() - g0).count();
        const double need = kaalapp::kaalmNeedDb(p);
        std::printf("\nPROFILE %d %s: %d kbit/s x%d %s, %.1f kHz wide, %d kHz rate, superframe %.2f s, picture records/sf %d, need %.0f dB (signal made in %.0f s)\n",
                    idv, p.name, p.netKbps, p.slots, p.stereo ? "stereo" : "mono", p.widthHz() / 1e3, p.sampleRate / 1000, F, recs, need, genSec);
        for (int strong = 1; strong >= 0; strong--) {
            const double snr = need + 3.5 + (strong ? 15 : 1);
            std::vector<double> vs[7];
            std::mutex mu;
            std::mt19937 rng(100 + idv);
            std::vector<double> starts(trials);
            for (auto& t : starts) t = std::uniform_real_distribution<double>(0, 4 * F)(rng);
            const double limit = (double)(sf - 4) * F;
            std::vector<std::thread> th;
            for (int w = 0; w < 3; w++)
                th.emplace_back([&, w] {
                    for (int i = w; i < trials; i += 3) {
                        const Core c = coreTrial(s, starts[i], snr, 1000u + (unsigned)i, limit, pics && i < std::max(4, trials / 3));
                        std::lock_guard<std::mutex> lk(mu);
                        vs[0].push_back(c.sync); vs[1].push_back(c.frame); vs[2].push_back(c.audio); vs[3].push_back(c.svc); vs[4].push_back(c.name);
                        if (pics && i < std::max(4, trials / 3)) vs[5].push_back(c.pic);
                        vs[6].push_back(c.decodeMs);
                    }
                });
            for (auto& t : th) t.join();
            std::printf("  core %-6s (%.1f dB in its width): sync %s | frame %s | audio %s | svc name %s | meta name %s | picture %s | decode %s ms\n",
                        strong ? "strong" : "weak", snr, fmt(stat(vs[0])).c_str(), fmt(stat(vs[1])).c_str(), fmt(stat(vs[2])).c_str(), fmt(stat(vs[3])).c_str(),
                        fmt(stat(vs[4])).c_str(), fmt(stat(vs[5])).c_str(), fmt(stat(vs[6])).c_str());
            std::fflush(stdout);
            if (appTrials <= 0) continue;
            std::vector<double> va[4];
            std::vector<std::thread> ta;
            for (int w = 0; w < 3; w++)
                ta.emplace_back([&, w] {
                    for (int i = w; i < appTrials; i += 3) {
                        const App a = appTrial(s, starts[(size_t)i % starts.size()], snr, std::min(limit, 14 * F));
                        std::lock_guard<std::mutex> lk(mu);
                        va[0].push_back(a.det); va[1].push_back(a.pick); va[2].push_back(a.audible); va[3].push_back(a.name);
                    }
                });
            for (auto& t : ta) t.join();
            std::printf("  app  %-6s: detector %s | picked %s | first audible %s | name shown %s\n", strong ? "strong" : "weak", fmt(stat(va[0])).c_str(),
                        fmt(stat(va[1])).c_str(), fmt(stat(va[2])).c_str(), fmt(stat(va[3])).c_str());
            std::fflush(stdout);
        }
    }
    return 0;
}
