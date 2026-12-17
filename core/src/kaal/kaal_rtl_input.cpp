// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The rtl_tcp input of the onair-kaal app (kaal_rtl_input.h). The connection, the reconnects, the tuning commands and the 8-bit conversion are
// OnAir's rtl_tcp source (source_rtltcp.cpp), reached through makeSource(); this file only reads its ring, feeds the decoder and keeps a spectrum.
#include "dect2/kaal/kaal_rtl_input.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/source/source.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <mutex>
#include <thread>

namespace dect2 {

namespace {
constexpr int kFft = 8192;   // fine enough to zoom into
}

struct KaalRtlInput::Impl {
    std::unique_ptr<KaalDecoder> dec = makeKaalVoiceDecoder();
    // src and ring are replaced by connect() and disconnect() on a worker thread while the window thread reads the status: always through a copy taken under smu
    mutable std::mutex smu;
    std::shared_ptr<IqSource> src;
    std::shared_ptr<IqRing> ring;
    std::shared_ptr<IqSource> getSrc() const { std::lock_guard<std::mutex> lk(smu); return src; }
    std::shared_ptr<IqRing> getRing() const { std::lock_guard<std::mutex> lk(smu); return ring; }
    std::thread th;
    // connectAsync / disconnectAsync: one control thread at a time; the window only reads the atomic state
    std::thread ctl;
    std::atomic<int> link{(int)KaalRtlInput::Link::Idle};
    std::atomic<bool> cancelReq{false};   // the user (or the exit) cancelled a Connecting: the end is Idle, not Failed
    std::string linkMsg;   // under mu
    std::mutex ctlMu;      // serialises the starting and joining of ctl
    double pendingRetuneHz = 0;   // under cmu: the decoder is told about the moves on the command worker, not on the window thread
    std::atomic<bool> run{false};
    mutable std::mutex mu;
    KaalRtlConfig cfg;
    TuneSettings ts;
    std::string note;
    std::atomic<uint64_t> samples{0};
    KaalDecoderStatus last;
    std::vector<float> spec, acc;
    uint64_t specSeq = 0;
    int accN = 0;

    // The tuning commands go over the socket to the server: they are sent by this worker, never by the window thread that asked for them, so a server or a
    // link that stalls cannot freeze the window. The newest settings win; a failure shows in the status line.
    std::thread cmdTh;
    std::mutex cmu;
    std::condition_variable ccv;
    bool cmdPending = false, cmdStop = false;
    std::string retuneErr;
    bool retune(std::string&) {
        { std::lock_guard<std::mutex> lk(cmu); cmdPending = true; }
        ccv.notify_one();
        return true;
    }
    void commandLoop() {
        for (;;) {
            {
                std::unique_lock<std::mutex> lk(cmu);
                ccv.wait(lk, [&] { return cmdPending || cmdStop; });
                if (cmdStop) return;
                cmdPending = false;
            }
            TuneSettings t;
            { std::lock_guard<std::mutex> lk(mu); t = ts; }
            double moved = 0;
            { std::lock_guard<std::mutex> lk(cmu); moved = pendingRetuneHz; pendingRetuneHz = 0; }
            if (moved != 0) dec->retuned(moved);   // the decoder drops or shifts its lock now instead of discovering the move after bad frames
            std::string e;
            const std::shared_ptr<IqSource> sp = getSrc();
            const bool ok = sp && sp->retune(t, e);
            std::lock_guard<std::mutex> lk(mu);
            retuneErr = ok ? std::string() : e;
        }
    }

    void loop() {
        const std::shared_ptr<IqRing> rg = getRing();
        std::vector<cf32> buf(16384);
        Fft fft(kFft);
        std::vector<float> win(kFft);
        for (int i = 0; i < kFft; i++) win[i] = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * (float)i / (float)kFft);
        // The spectrum picture averages at most kMaxAvg FFTs and skips the rest of its 1/16 s: at 2.4 Msps it ran about 290 FFTs a second
        // (each with a 64 KB allocation) to draw 16 pictures.
        constexpr int kMaxAvg = 8;
        std::vector<cf32> x(kFft);
        size_t fill = 0, since = 0;
        acc.assign(kFft, 0.f);
        double rateNow = 0;
        while (run) {
            rg->waitData((size_t)std::min(16384.0, std::max(4096.0, rateNow / 100)), std::chrono::milliseconds(50));   // 10 ms at a time: 100 to 150 wake-ups a second, not 600 at 2.4 Msps
            const size_t n = rg->read(buf.data(), buf.size());
            if (!n) continue;
            dec->feed(buf.data(), n);
            samples += n;
            double rate;
            { std::lock_guard<std::mutex> lk(mu); rate = ts.sampleRate; }
            rateNow = rate;
            const size_t perPicture = (size_t)std::max(1.0, rate / 16);   // about 16 pictures a second at any sample rate
            for (size_t i = 0; i < n;) {
                if (accN < kMaxAvg) {
                    const size_t take = std::min(n - i, (size_t)kFft - fill);
                    for (size_t j = 0; j < take; j++) x[fill + j] = buf[i + j] * win[fill + j];
                    fill += take; i += take; since += take;
                    if (fill == (size_t)kFft) {
                        fft.forward(x.data());
                        for (int k = 0; k < kFft; k++) acc[(k + kFft / 2) % kFft] += std::norm(x[k]);
                        fill = 0;
                        accN++;
                    }
                } else {
                    const size_t skip = std::min(n - i, perPicture > since ? perPicture - since : (size_t)0);
                    i += skip; since += skip;
                }
                if (since >= perPicture && accN > 0) {
                    since = 0;
                    fill = 0;
                    std::lock_guard<std::mutex> lk(mu);
                    spec.resize(kFft);
                    for (int k = 0; k < kFft; k++) spec[k] = 10.f * std::log10(acc[k] / accN / (float)(kFft * kFft) + 1e-12f);
                    specSeq++;
                    std::fill(acc.begin(), acc.end(), 0.f);
                    accN = 0;
                }
            }
            KaalDecoderStatus s;
            if (dec->status(s)) { std::lock_guard<std::mutex> lk(mu); last = s; }
        }
    }
};

KaalRtlInput::KaalRtlInput() : p_(new Impl) {}
KaalRtlInput::~KaalRtlInput() {
    cancelConnecting();   // a Connecting that waits for a silent server is cut short: leaving the app never waits for the network
    { std::lock_guard<std::mutex> cl(p_->ctlMu); if (p_->ctl.joinable()) p_->ctl.join(); }
    disconnect();
}

// Ends a Connecting at once. The worker may not have handed its source to the radio library yet (or may be inside a retry that resets the flag),
// so the request is repeated every 20 ms until the worker is out of Connecting.
void KaalRtlInput::cancelConnecting() {
    Impl& m = *p_;
    m.cancelReq = true;
    while (m.link.load() == (int)Link::Connecting) {
        const std::shared_ptr<IqSource> sp = m.getSrc();
        if (sp) sp->cancelStart();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

void KaalRtlInput::setDecoder(std::unique_ptr<KaalDecoder> d) {
    const int l = p_->link.load();
    if (!connected() && l != (int)Link::Connecting && l != (int)Link::Disconnecting && d) p_->dec = std::move(d);
}
KaalDecoder& KaalRtlInput::decoder() { return *p_->dec; }
bool KaalRtlInput::connected() const { return p_->run; }
KaalRtlConfig KaalRtlInput::config() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->cfg; }

bool KaalRtlInput::connect(const KaalRtlConfig& c, std::string& err) {
    disconnect();
    Impl& m = *p_;
    DeviceInfo d;
    d.kind = DeviceInfo::Native;
    d.board = "rtltcp";
    d.nativeArgs = (c.host.find(':') != std::string::npos ? "[" + c.host + "]" : c.host) + ":" + std::to_string(c.port);
    d.serial = d.nativeArgs;
    d.name = "rtl_tcp " + d.nativeArgs + " (network)";
    std::shared_ptr<IqSource> src = makeSource(d);
    if (!src) { err = "no rtl_tcp support in this build"; return false; }
    size_t ringN = 1u << 18;   // about 2 s of samples (a stalled decoder catches up), at most the old fixed 4 M (32 MB) for the fastest rates
    while (ringN < (size_t)(2 * std::max(1.0, c.sampleRate)) && ringN < (1u << 22)) ringN <<= 1;
    auto ring = std::make_shared<IqRing>(ringN);
    { std::lock_guard<std::mutex> lk(m.smu); m.src = src; m.ring = ring; }
    TuneSettings ts;   // built here, stored under mu: a window-thread setter may be changing m.ts.radio while a reconnect runs
    ts.centerHz = tunedHz(c);
    ts.radio["ds"] = c.directSampling == 1 ? "i" : c.directSampling == 2 ? "q" : "auto";   // sent before the frequency (source_rtltcp.cpp)
    ts.sampleRate = c.sampleRate;
    ts.rateChosen = true;
    ts.gainDb = c.gainDb;
    ts.radio["ppm"] = std::to_string(c.ppm);
    { std::lock_guard<std::mutex> lk(m.mu); m.ts = ts; }
    if (!src->start(ts, *ring, err)) { std::lock_guard<std::mutex> lk(m.smu); m.src.reset(); m.ring.reset(); return false; }
    {
        std::lock_guard<std::mutex> lk(m.mu);
        m.cfg = c;
        m.note = err;
        m.last = KaalDecoderStatus{};
        m.spec.clear();
        m.specSeq = 0;
        m.accN = 0;
    }
    m.samples = 0;
    m.dec->reset();
    m.dec->configure(src->sampleRate() > 0 ? src->sampleRate() : c.sampleRate);
    m.run = true;
    { std::lock_guard<std::mutex> lk(m.cmu); m.cmdStop = false; m.cmdPending = false; m.pendingRetuneHz = 0; }
    { std::lock_guard<std::mutex> lk(m.mu); m.retuneErr.clear(); }
    m.cmdTh = std::thread([&m] { m.commandLoop(); });
    m.th = std::thread([&m] { m.loop(); });
    return true;
}

void KaalRtlInput::disconnect() {
    Impl& m = *p_;
    m.run = false;
    if (m.th.joinable()) m.th.join();
    { std::lock_guard<std::mutex> lk(m.cmu); m.cmdStop = true; }
    m.ccv.notify_all();
    if (m.cmdTh.joinable()) m.cmdTh.join();
    std::shared_ptr<IqSource> src = m.getSrc();
    if (src) src->stop();
    { std::lock_guard<std::mutex> lk(m.smu); m.src.reset(); m.ring.reset(); }
}

void KaalRtlInput::connectAsync(const KaalRtlConfig& c) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> cl(m.ctlMu);
    const int l = m.link.load();
    if (l == (int)Link::Connecting || l == (int)Link::Disconnecting) return;
    if (m.ctl.joinable()) m.ctl.join();   // a finished one
    m.link = (int)Link::Connecting;
    m.cancelReq = false;
    { std::lock_guard<std::mutex> lk(m.mu); m.linkMsg.clear(); }
    m.ctl = std::thread([this, c] {
        std::string e;
        const bool ok = connect(c, e);
        if (!ok && p_->cancelReq) { p_->link = (int)Link::Idle; return; }   // cancelled: nothing to show
        if (ok && p_->cancelReq) { disconnect(); p_->link = (int)Link::Idle; return; }   // Disconnect came just as the server answered: stay disconnected
        if (!ok) { std::lock_guard<std::mutex> lk(p_->mu); p_->linkMsg = e.empty() ? "could not connect" : e; }
        p_->link = (int)(ok ? Link::Connected : Link::Failed);
    });
}

void KaalRtlInput::disconnectAsync() {
    Impl& m = *p_;
    std::lock_guard<std::mutex> cl(m.ctlMu);
    const int l = m.link.load();
    if (l == (int)Link::Connecting) {   // a click on Disconnect while the server has not answered: the connect stops, the window never waits
        m.cancelReq = true;
        if (const std::shared_ptr<IqSource> sp = m.getSrc()) sp->cancelStart();
        return;
    }
    if (l == (int)Link::Disconnecting) return;
    if (m.ctl.joinable()) m.ctl.join();
    m.link = (int)Link::Disconnecting;
    m.run = false;   // connected() is false at once; the socket closes on the worker
    m.ctl = std::thread([this] { disconnect(); p_->link = (int)Link::Idle; });
}

KaalRtlInput::Link KaalRtlInput::link() const { return (Link)p_->link.load(); }
std::string KaalRtlInput::linkMessage() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->linkMsg; }
void KaalRtlInput::acknowledgeFailure() {
    int f = (int)Link::Failed;
    p_->link.compare_exchange_strong(f, (int)Link::Idle);
}

bool KaalRtlInput::setFrequency(double hz, std::string& err) {
    if (!p_->run) { err = "not connected"; return false; }
    double was;
    { std::lock_guard<std::mutex> lk(p_->mu); was = p_->cfg.freqHz; p_->cfg.freqHz = hz; p_->ts.centerHz = tunedHz(p_->cfg); }
    if (hz != was) { std::lock_guard<std::mutex> lk(p_->cmu); p_->pendingRetuneHz += hz - was; }   // the command worker tells the decoder
    return p_->retune(err);
}
bool KaalRtlInput::setGain(double db, std::string& err) {
    if (!p_->run) { err = "not connected"; return false; }
    { std::lock_guard<std::mutex> lk(p_->mu); p_->cfg.gainDb = db; p_->ts.gainDb = db; }
    return p_->retune(err);
}
bool KaalRtlInput::setPpm(double ppm, std::string& err) {
    if (!p_->run) { err = "not connected"; return false; }
    { std::lock_guard<std::mutex> lk(p_->mu); p_->cfg.ppm = ppm; p_->ts.radio["ppm"] = std::to_string(ppm); }
    return p_->retune(err);
}
bool KaalRtlInput::setDirectSampling(int mode, std::string& err) {
    if (!p_->run) { err = "not connected"; return false; }
    mode = mode == 1 ? 1 : mode == 2 ? 2 : 0;
    {
        std::lock_guard<std::mutex> lk(p_->mu);
        p_->cfg.directSampling = mode;
        p_->ts.radio["ds"] = mode == 1 ? "i" : mode == 2 ? "q" : "auto";
        p_->ts.centerHz = tunedHz(p_->cfg);
    }
    return p_->retune(err);
}
bool KaalRtlInput::setUpconverter(double hz, std::string& err) {
    if (!p_->run) { err = "not connected"; return false; }
    { std::lock_guard<std::mutex> lk(p_->mu); p_->cfg.upconverterHz = hz; p_->ts.centerHz = tunedHz(p_->cfg); }
    return p_->retune(err);
}
KaalRtlStatus KaalRtlInput::status() {
    Impl& m = *p_;
    KaalRtlStatus s;
    s.state = m.run ? KaalRtlStatus::Streaming : KaalRtlStatus::Stopped;
    s.samples = m.samples;
    if (m.run) {
        const std::shared_ptr<IqSource> sp = m.getSrc();
        const std::shared_ptr<IqRing> rg = m.getRing();
        if (sp) { s.rateHz = sp->sampleRate(); s.message = sp->statusNote(); }
        s.dropped = rg ? rg->dropped() : 0;
    }
    std::lock_guard<std::mutex> lk(m.mu);
    s.rx = m.last;
    if (!m.retuneErr.empty()) s.message = m.retuneErr;
    if (s.message.empty()) s.message = m.note;
    return s;
}

bool KaalRtlInput::spectrum(std::vector<float>& db, uint64_t& seq) {
    std::lock_guard<std::mutex> lk(p_->mu);
    if (p_->spec.empty() || p_->specSeq == seq) return false;
    db = p_->spec;
    seq = p_->specSeq;
    return true;
}

} // namespace dect2
