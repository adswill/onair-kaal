// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kasi_lane.h"
#include "dect2/dsp/resampler.h"
#include "kaan/kasi.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../third_party/stb/stb_image_write.h"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr int kRates[3] = {48000, 96000, 192000};   // the audio rates of the sizes: 2k to 16k, 32k, 48k
constexpr double kMaxSeconds[3] = {150, 75, 75};      // the longest send (2k, Best quality, Very far: 128 s) plus room
constexpr double kTryEverySec = 2;                    // look again after this much new audio
constexpr double kDoneHeard = 0.995;                  // a take with this much heard is complete

struct KasiLane::Impl {
    struct Stream {
        int rate = 48000;
        dect2::RationalResampler rs;
        bool usable = false;
        std::vector<dect2::cf32> tmp;
        std::vector<float> audio;       // guarded by qm
        size_t fresh = 0;               // guarded by qm
        std::unique_ptr<kasi::Combiner> comb, alone;   // the decoder thread only; alone never keeps a take (how much of one send is in the audio)
        size_t tryAt() const { return (size_t)(kTryEverySec * rate); }
    };
    std::mutex in;                  // feed side
    Stream st[3];

    std::mutex qm;
    std::condition_variable cv, idle;
    bool busy = false, quit = false, resetReq = false;
    std::thread th;

    mutable std::mutex mu;
    KasiView v;
    uint64_t rev = 0;

    Impl() { for (int i = 0; i < 3; i++) st[i].rate = kRates[i]; th = std::thread([this] { loop(); }); }
    ~Impl() { { std::lock_guard<std::mutex> l(qm); quit = true; } cv.notify_all(); if (th.joinable()) th.join(); }
    bool ready() const { for (const Stream& s : st) if (s.usable && s.fresh >= s.tryAt()) return true; return false; }

    static KasiPicture picture(const kasi::RxResult& r) {
        KasiPicture p; p.w = r.img.w; p.h = r.img.h; p.rgb = r.img.rgb; p.callsign = r.callsign; p.mode = r.mode; p.snrDb = r.snrDb; p.quality = r.quality; p.reach = r.reach;
        p.heard = r.heard; p.takes = std::max(1, r.takes);
        return p;
    }
    // Combiner::preview (libkasi aa24775) gives no picture for a lone 32k or 48k take (decode and add do): fall back to decode for the look
    static kasi::RxResult probe(Stream& s, const std::vector<float>& a) {
        kasi::RxResult r = s.comb->preview(a);
        if (!r.ok && s.rate > 48000) { kasi::RxResult d = kasi::decode(a, nullptr, 1.0, s.rate); if (d.ok) { d.takes = std::max(1, s.comb->takes()); return d; } if (d.stage > r.stage) r.stage = d.stage; }
        return r;
    }
    static kasi::RxResult probeAlone(Stream& s, const std::vector<float>& a) {
        if (!s.alone) s.alone.reset(new kasi::Combiner(nullptr, s.rate));
        kasi::RxResult r = s.alone->preview(a);
        if (!r.ok && s.rate > 48000) { kasi::RxResult d = kasi::decode(a, nullptr, 1.0, s.rate); if (d.ok) return d; if (d.stage > r.stage) r.stage = d.stage; }
        return r;
    }
    void handle(Stream& s, const std::vector<float>& a, size_t& consumed) {
        consumed = 0;
        if (!s.comb) s.comb.reset(new kasi::Combiner(nullptr, s.rate));
        const int before = s.comb->takes();
        const kasi::RxResult alone = probeAlone(s, a);   // this send on its own: how much of it is here
        kasi::RxResult r = before > 0 ? probe(s, a) : alone;   // with the kept sends: the picture to show
        if (!r.ok) r = alone;
        r.heard = alone.ok ? alone.heard : r.heard;
        const bool got = r.ok && r.img.w > 0;
        bool over = false;
        if (r.stage >= 1) {
            double sec = kMaxSeconds[s.rate == 48000 ? 0 : 1];
            if (got) { const kasi::Mode* b = kasi::findMode(r.mode); if (b) sec = kasi::variantSeconds(kasi::variantMode(*b, r.quality, r.reach), r.quality, r.reach) + 10; }
            over = (double)a.size() > sec * s.rate;
        }
        if (got && (r.heard >= kDoneHeard || over)) {
            // the send is whole (or has been going on too long to be waited for): keep it as a take; the pause after it is ahead.
            // Fed faster than real time (a file), the buffer can hold more than one send: the take ends at the shortest start of the buffer that holds it whole.
            size_t len = a.size();
            if (r.heard >= kDoneHeard && got) {
                const kasi::Mode* b = kasi::findMode(r.mode);
                const double need = b ? kasi::variantSeconds(kasi::variantMode(*b, r.quality, r.reach), r.quality, r.reach) : 0;
                if (b && (double)a.size() > (need + 4) * s.rate) {
                    size_t lo = 0, hi = a.size();   // lo: not whole, hi: whole
                    const size_t step = (size_t)(0.5 * s.rate);
                    while (hi - lo > step) {
                        const size_t mid = lo + (hi - lo) / 2;
                        const kasi::RxResult q = probeAlone(s, std::vector<float>(a.begin(), a.begin() + (long)mid));
                        if (q.ok && q.heard >= kDoneHeard) hi = mid; else lo = mid;
                    }
                    len = std::min(a.size(), hi + (size_t)(0.5 * s.rate));
                }
            }
            const kasi::RxResult res = s.comb->add(len == a.size() ? a : std::vector<float>(a.begin(), a.begin() + (long)len));
            consumed = len;
            std::lock_guard<std::mutex> g(mu);
            v.arriving = false; v.live = KasiPicture();
            if (!res.ok || res.img.w <= 0) return;
            KasiPicture p = picture(res);
            const bool again = before > 0 && p.takes > before && !v.pictures.empty();   // one more repeat of the picture on show
            const bool same = !v.pictures.empty() && v.pictures[0].takes == p.takes && v.pictures[0].rgb == p.rgb;   // a repeat that could not be used
            if (same) { v.stage = 3; return; }
            p.rev = (int)++rev;
            if (again) v.pictures[0] = std::move(p);
            else { v.pictures.insert(v.pictures.begin(), std::move(p)); if (v.pictures.size() > 4) v.pictures.pop_back(); }
            v.stage = 3;
            return;
        }
        std::lock_guard<std::mutex> g(mu);
        if (got) {
            v.live = picture(r); v.live.rev = (int)++rev; v.arriving = true; if (v.stage < 1) v.stage = 1;
        } else {
            v.arriving = false; v.live = KasiPicture();
            if (r.stage >= 1 && v.stage < 3) v.stage = 1;
        }
    }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        for (;;) {
            cv.wait(l, [&] { return quit || resetReq || ready(); });
            if (quit) return;
            if (resetReq) { resetReq = false; for (Stream& s : st) if (s.comb) s.comb->reset(); }
            busy = true;
            for (Stream& s : st) {
                if (!s.usable || s.fresh < s.tryAt()) continue;
                for (;;) {
                    std::vector<float> a = s.audio; s.fresh = 0;
                    l.unlock();
                    size_t used = 0;
                    handle(s, a, used);
                    l.lock();
                    if (used) s.audio.erase(s.audio.begin(), s.audio.begin() + (long)std::min(used, s.audio.size()));
                    if (resetReq) { resetReq = false; for (Stream& t : st) if (t.comb) t.comb->reset(); }
                    if (!used || s.audio.size() < s.tryAt()) break;   // what is left may hold the next send
                }
            }
            busy = false; idle.notify_all();
        }
    }
};

KasiLane::KasiLane() : p_(new Impl) {}
KasiLane::~KasiLane() = default;
void KasiLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    std::lock_guard<std::mutex> l(m.qm);
    for (Impl::Stream& s : m.st) {
        s.audio.clear(); s.fresh = 0; s.tmp.clear();
        // 48 kHz always; 96 and 192 kHz (the wide sizes) when the input is wide enough to hold them
        s.usable = r >= 8000 && (s.rate == 48000 || r >= s.rate) && s.rs.configure(r, s.rate);
        s.rs.reset();
    }
}
void KasiLane::clear() {
    { std::lock_guard<std::mutex> l(p_->qm); p_->resetReq = true; }
    p_->cv.notify_one();
    std::lock_guard<std::mutex> g(p_->mu); p_->v = KasiView();
}
void KasiLane::setAsync(bool) {}
void KasiLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    bool any = false;
    for (Impl::Stream& s : m.st) {
        if (!s.usable) continue;
        s.tmp.clear();
        if (s.rs.passthrough()) s.tmp.insert(s.tmp.end(), iq, iq + n); else s.rs.process(iq, n, s.tmp);
        if (s.tmp.empty()) continue;
        any = true;
        std::lock_guard<std::mutex> l(m.qm);
        for (const dect2::cf32& x : s.tmp) s.audio.push_back(x.real());   // the real part of the upper sideband is the audio
        s.fresh += s.tmp.size();
        const size_t mx = (size_t)(kMaxSeconds[s.rate == 48000 ? 0 : 1] * s.rate);
        if (s.audio.size() > mx) s.audio.erase(s.audio.begin(), s.audio.begin() + (long)(s.audio.size() - mx / 2));
        s.tmp.clear();
    }
    if (!any) return;
    { std::lock_guard<std::mutex> g(m.mu); m.v.on = true; }
    m.cv.notify_one();
}
void KasiLane::flush() {
    Impl& m = *p_;
    { std::lock_guard<std::mutex> l(m.qm); for (Impl::Stream& s : m.st) if (s.usable) s.fresh = std::max(s.fresh, s.tryAt()); }   // look at once, whatever came
    m.cv.notify_one();
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait_for(l, std::chrono::seconds(300), [&] { return !m.ready() && !m.busy; });
}
KasiView KasiLane::view() const { std::lock_guard<std::mutex> g(p_->mu); return p_->v; }

std::string kasiVariantText(int quality, int reach) {
    static const char* const q[3] = {"Normal", "High", "Best"};
    static const char* const r[3] = {"Normal", "Far", "Very far"};
    return std::string(q[std::max(0, std::min(2, quality))]) + " quality, " + r[std::max(0, std::min(2, reach))] + " reach";
}

bool saveKasiPicture(const KasiPicture& p, const std::string& path) {
    return !p.rgb.empty() && stbi_write_png(path.c_str(), p.w, p.h, 3, p.rgb.data(), p.w * 3) != 0;
}

}  // namespace kaalapp
