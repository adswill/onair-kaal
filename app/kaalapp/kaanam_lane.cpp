// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kaanam_lane.h"
#include "dect2/audio/audioout.h"
#include "dect2/dsp/resampler.h"
#include "kaan/amst_stream.h"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace kaalapp {

struct KaanAmLane::Impl {
    mutable std::mutex mx;
    double inRate = 48000;
    int width = 9;
    dect2::RationalResampler rs;
    std::unique_ptr<kaan::AmstRx> rx;   // made on the first feed: the mode is rarely chosen
    std::vector<dect2::cf32> b48;
    std::vector<kaan::cd> in;
    std::vector<float> left, right, lr, keep;
    bool keeping = false;
    float volume = 1;
    bool muted = false, silent = false;
    std::function<void(const int16_t*, size_t)> tap;
    std::unique_ptr<dect2::AudioOut> out;
    KaanAmView v;
    void restart() {
        rs.configure(inRate, 48000.0);
        rs.reset();
        rx.reset();
        v = KaanAmView();
        keep.clear();
        if (out) out->flush();
    }
};

KaanAmLane::KaanAmLane() : p_(new Impl) {}
KaanAmLane::~KaanAmLane() = default;

void KaanAmLane::configure(double r) { std::lock_guard<std::mutex> l(p_->mx); p_->inRate = r; p_->restart(); }

void KaanAmLane::setWidth(int kHz) {
    std::lock_guard<std::mutex> l(p_->mx);
    const int w = kaanAmWidth(kHz);
    if (w == p_->width) return;
    p_->width = w;
    p_->restart();
}

void KaanAmLane::setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap) {
    std::lock_guard<std::mutex> l(p_->mx);
    p_->volume = volume; p_->muted = muted; p_->silent = silent; p_->tap = std::move(tap);
}

void KaanAmLane::keepSound(bool on) { std::lock_guard<std::mutex> l(p_->mx); p_->keeping = on; }
std::vector<float> KaanAmLane::takeSound() { std::lock_guard<std::mutex> l(p_->mx); std::vector<float> o; o.swap(p_->keep); return o; }

void KaanAmLane::feed(const std::complex<float>* iq, size_t n) {
    std::lock_guard<std::mutex> l(p_->mx);
    Impl& m = *p_;
    if (!m.rx) m.rx = std::make_unique<kaan::AmstRx>(kaan::amWidthPreset(m.width), kaan::AmRxOpts(), 48000.0, 48000.0);
    m.b48.clear();
    if (m.rs.passthrough()) m.b48.assign(iq, iq + n); else m.rs.process(iq, n, m.b48);
    m.in.assign(m.b48.begin(), m.b48.end());
    if (!m.in.empty()) m.rx->push(m.in.data(), m.in.size());
    const size_t avail = m.rx->available();
    if (!avail) return;   // the first sound comes after the receiver's start-up time
    m.left.resize(avail); m.right.resize(avail);
    const size_t got = m.rx->pull(m.left.data(), m.right.data(), avail);
    const kaan::AmstStatus st = m.rx->status();
    m.v.on = st.locked && !st.carrierLost && st.cnrDb > (m.v.on ? 8 : 11);   // the library follows anything: without a carrier its figure stays low
    m.v.stereo = m.v.on && st.stereo;
    m.v.snrDb = m.v.on ? (float)st.cnrDb : -99.f;
    m.lr.resize(2 * got);
    float pk = 0;
    for (size_t i = 0; i < got; i++) {   // no carrier: silence, not noise
        m.lr[2 * i] = m.v.on ? std::max(-1.f, std::min(1.f, m.left[i])) : 0.f;
        m.lr[2 * i + 1] = m.v.on ? std::max(-1.f, std::min(1.f, m.right[i])) : 0.f;
        pk = std::max(pk, std::max(std::fabs(m.lr[2 * i]), std::fabs(m.lr[2 * i + 1])));
    }
    m.v.level = pk;
    if (m.keeping) m.keep.insert(m.keep.end(), m.lr.begin(), m.lr.end());
    if (m.tap) {
        std::vector<int16_t> s(got);
        for (size_t i = 0; i < got; i++) s[i] = (int16_t)std::lround(0.5f * (m.lr[2 * i] + m.lr[2 * i + 1]) * 32767.f);
        m.tap(s.data(), s.size());
    }
    if (m.silent) return;
    if (!m.out) { m.out = std::make_unique<dect2::AudioOut>(); m.out->start(48000); }
    m.out->setVolume(m.volume);
    m.out->setMuted(m.muted);
    m.out->setStartThreshold(4800);
    if (m.out->bufferedFrames() > 48000) m.out->flush();
    m.out->write(m.lr.data(), (int)got);
}

KaanAmView KaanAmLane::view() const { std::lock_guard<std::mutex> l(p_->mx); return p_->v; }

}  // namespace kaalapp
