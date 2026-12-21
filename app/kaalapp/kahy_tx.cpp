// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kahy_tx.h"

#include "kaan/kahy_phy.h"
#include "kava_sound.h"
#include "live_feed.h"
#include "kavl/kavl_av.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

namespace {
const kavl::Modcod& kahyModcod() {   // the container layer sees the KAHY frame as ncw code words of bytes1 bytes (no erasure protection)
    static const kavl::Modcod m = [] {
        const auto& l = kaan::kahyphy::layout();
        kavl::Modcod c{};
        c.id = 0; c.name = "KAHY"; c.bitsPerSym = 2 * l.ncw; c.rate15 = 5; c.blocks = l.ncw; c.kBits = l.k1(); c.payloadBytes = l.bytes1();
        return c;
    }();
    return m;
}
constexpr double kFrameSec = 0.2;
}  // namespace

const kavl::Modcod& kahyContainerModcod() { return kahyModcod(); }

struct KahyTx::Impl {
    Settings s;
    LiveFeed feed;
    std::thread th;
    std::atomic<bool> quit{false}, ended{false};
    mutable std::mutex m;
    std::deque<std::vector<std::complex<float>>> q;
    size_t off = 0, queued = 0;
    std::string msg;
    void setMsg(const std::string& t) { std::lock_guard<std::mutex> l(m); msg = t; }
    void pump() {
        const auto& mc = kahyModcod();
        kavl::av::Muxer mux(mc, 0);
        kaan::kahyphy::Tx phy;
        std::vector<kavl::av::Packet> v, a;
        std::vector<uint8_t> head;
        std::vector<int64_t> wall;
        std::deque<kavl::av::Packet> qv, qa;
        uint32_t nextCfg = 0;
        auto lastClock = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        const auto t0 = std::chrono::steady_clock::now();
        long n = 0;
        while (!quit) {
            v.clear(); a.clear(); wall.clear();
            const bool over = feed.ended();
            feed.take(v, a, head, &wall);
            for (auto& p : v) qv.push_back(std::move(p));
            for (auto& p : a) qa.push_back(std::move(p));
            size_t wi = 0;
            while (!qv.empty() || !qa.empty()) {
                const bool tv = qa.empty() || (!qv.empty() && qv.front().ptsMs <= qa.front().ptsMs);
                if ((int)mux.pending() > 2 * kaan::kahyphy::layout().ncw * kaan::kahyphy::layout().bytes1()) break;   // two frames are enough; the rest waits
                kavl::av::Packet p = std::move(tv ? qv.front() : qa.front());
                (tv ? qv : qa).pop_front();
                if (!head.empty() && p.ptsMs >= nextCfg) {
                    kavl::av::Packet c;
                    c.type = kavl::av::kAudioConfig; c.ptsMs = p.ptsMs; c.data = head;
                    mux.push(c);
                    nextCfg = p.ptsMs + kavl::av::kConfigEveryMs;
                }
                mux.push(p);
                if (tv && wi < wall.size() && std::chrono::steady_clock::now() - lastClock > std::chrono::milliseconds(kavl::av::kClockEveryMs)) {
                    mux.push(kavl::av::clockPacket(p.ptsMs, wall[wi]));
                    lastClock = std::chrono::steady_clock::now();
                }
                if (tv) wi++;
            }
            const auto pay = mux.takeFrame(true);
            std::vector<std::complex<float>> iq;
            phy.frame(pay.data(), iq);
            n++;
            {
                std::unique_lock<std::mutex> l(m);
                q.push_back(std::move(iq));
                queued += kaan::kahyphy::FRAME;
            }
            if (over && qv.empty() && qa.empty() && !mux.pending() && !s.loop) break;
            std::this_thread::sleep_until(t0 + std::chrono::microseconds((long long)(n * kFrameSec * 1e6) - 400000));   // 0.4 s ahead of the clock
        }
        ended = true;
    }
};

KahyTx::KahyTx(const Settings& s) : p_(new Impl) { p_->s = s; }
KahyTx::~KahyTx() { stop(); }

double KahyTx::payloadKbps() { const auto& l = kaan::kahyphy::layout(); return l.ncw * l.bytes1() * 8.0 / kFrameSec / 1000.0; }

bool KahyTx::start() {
    Impl& m = *p_;
    stop();
    m.quit = false; m.ended = false;
    LiveEncode enc;
    enc.keySec = 4; enc.lowDelay = true; enc.airSec = kFrameSec;
    if (kavasound::available()) { enc.kavaKbit = 16; enc.soundKbps = 16; } else { enc.soundKbps = 24; }
    // what is left for the picture: the frame's payload less the sound, the packet headers and the code words' offsets, with 15 % to spare for the rate controller
    const double videoKbps = std::max(40.0, (payloadKbps() - enc.soundKbps - 8) * 0.85);
    const bool ok = m.s.file.empty() ? m.feed.start(-1, -1, m.s.width, m.s.height, m.s.fps, (int)videoKbps, enc)
                                     : m.feed.startFile(m.s.file, m.s.loop, true, m.s.width, m.s.height, m.s.fps, (int)videoKbps, enc);
    if (!ok) { m.setMsg(m.feed.error()); return false; }
    m.setMsg("sending " + std::to_string((int)videoKbps) + " kbit/s of picture");
    m.th = std::thread([&m] { m.pump(); });
    return true;
}

void KahyTx::stop() {
    Impl& m = *p_;
    m.quit = true;
    if (m.th.joinable()) m.th.join();
    m.feed.stop();
    std::lock_guard<std::mutex> l(m.m);
    m.q.clear(); m.off = 0; m.queued = 0;
}

size_t KahyTx::read(std::complex<float>* out, size_t max) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> l(m.m);
    size_t n = 0;
    while (n < max && !m.q.empty()) {
        const auto& c = m.q.front();
        const size_t k = std::min(max - n, c.size() - m.off);
        std::copy(c.begin() + (long)m.off, c.begin() + (long)(m.off + k), out + n);
        n += k; m.off += k;
        if (m.off == c.size()) { m.q.pop_front(); m.off = 0; }
    }
    m.queued -= n;
    return n;
}

bool KahyTx::finished() const { std::lock_guard<std::mutex> l(p_->m); return p_->ended && p_->q.empty(); }
std::string KahyTx::message() const { std::lock_guard<std::mutex> l(p_->m); return p_->msg; }
