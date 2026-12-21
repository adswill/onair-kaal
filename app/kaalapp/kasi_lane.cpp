// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kasi_lane.h"
#include "dect2/dsp/resampler.h"
#include "kaan/kasi.h"
#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../third_party/stb/stb_image_write.h"
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kaalapp {

constexpr size_t kMaxAudio = 48000 * 150;     // the longest send (8k) plus room
constexpr size_t kTryEvery = 48000 * 2;       // look again after this much new audio

struct KasiLane::Impl {
    std::mutex in;                  // feed side
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::vector<float> audio;       // guarded by qm
    size_t fresh = 0;
    bool busy = false, quit = false;
    std::thread th;

    mutable std::mutex mu;
    KasiView v;
    double heardAt = 0; uint64_t fed = 0, lastHeard = 0;
    int rev = 0;

    Impl() { th = std::thread([this] { loop(); }); }
    ~Impl() { { std::lock_guard<std::mutex> l(qm); quit = true; } cv.notify_all(); if (th.joinable()) th.join(); }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        for (;;) {
            cv.wait(l, [&] { return quit || fresh >= kTryEvery; });
            if (quit) return;
            std::vector<float> a = audio; fresh = 0; busy = true;
            l.unlock();
            const kasi::RxResult r = kasi::decode(a, nullptr, 1.0);
            l.lock();
            if (r.ok && r.img.w > 0) {
                audio.clear(); fresh = 0;       // this send is done; the next one starts from nothing
                std::lock_guard<std::mutex> g(mu);
                KasiPicture p; p.w = r.img.w; p.h = r.img.h; p.rgb = r.img.rgb; p.callsign = r.callsign; p.mode = r.mode; p.snrDb = r.snrDb; p.quality = r.quality; p.reach = r.reach; p.rev = ++rev;
                v.pictures.insert(v.pictures.begin(), std::move(p));
                if (v.pictures.size() > 4) v.pictures.pop_back();
                v.stage = 3;
            } else {
                std::lock_guard<std::mutex> g(mu);
                if (r.stage >= 1 && v.stage < 3) v.stage = 1;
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
    { std::lock_guard<std::mutex> l(m.qm); m.audio.clear(); m.fresh = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
}
void KasiLane::clear() { std::lock_guard<std::mutex> g(p_->mu); p_->v = KasiView(); }
void KasiLane::setAsync(bool) {}
void KasiLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    if (!m.usable) return;
    if (m.rs.passthrough()) m.b48.insert(m.b48.end(), iq, iq + n); else m.rs.process(iq, n, m.b48);
    if (m.b48.empty()) return;
    {
        std::lock_guard<std::mutex> l(m.qm);
        for (const dect2::cf32& x : m.b48) m.audio.push_back(x.real());   // the real part of the upper sideband is the audio
        m.fresh += m.b48.size();
        if (m.audio.size() > kMaxAudio) { m.audio.erase(m.audio.begin(), m.audio.begin() + (long)(m.audio.size() - kMaxAudio / 2)); }
    }
    m.b48.clear();
    { std::lock_guard<std::mutex> g(m.mu); m.v.on = true; }
    m.cv.notify_one();
}
void KasiLane::flush() {
    Impl& m = *p_;
    { std::lock_guard<std::mutex> l(m.qm); m.fresh = std::max(m.fresh, kTryEvery); }   // look at once, whatever came
    m.cv.notify_one();
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait_for(l, std::chrono::seconds(120), [&] { return m.fresh < kTryEvery && !m.busy; });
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
