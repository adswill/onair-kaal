// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kvoice_lane.h"
#include "dect2/audio/audioout.h"
#include "dect2/dsp/resampler.h"
#include "kaan/voice.h"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace kaalapp {

struct KvoiceLane::Impl {
    mutable std::mutex mx;
    double inRate = 48000;
    dect2::RationalResampler rs;
    std::unique_ptr<kaan::VoiceRx> rx = std::make_unique<kaan::VoiceRx>();
    std::vector<dect2::cf32> b48;
    std::vector<float> pcm, keep;
    bool keeping = false;
    float volume = 1, level = 0;
    bool muted = false, silent = false;
    std::function<void(const int16_t*, size_t)> tap;
    std::unique_ptr<dect2::AudioOut> out;
    KvoiceView v;
};

KvoiceLane::KvoiceLane() : p_(new Impl) {}
KvoiceLane::~KvoiceLane() = default;

void KvoiceLane::configure(double r) {
    std::lock_guard<std::mutex> l(p_->mx);
    p_->inRate = r;
    p_->rs.configure(r, 48000.0);
    p_->rs.reset();
    p_->rx = std::make_unique<kaan::VoiceRx>();
    p_->v = KvoiceView();
    p_->keep.clear();
    if (p_->out) p_->out->flush();
}

void KvoiceLane::setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap) {
    std::lock_guard<std::mutex> l(p_->mx);
    p_->volume = volume; p_->muted = muted; p_->silent = silent; p_->tap = std::move(tap);
}

void KvoiceLane::keepSound(bool on) { std::lock_guard<std::mutex> l(p_->mx); p_->keeping = on; }
std::vector<float> KvoiceLane::takeSound() { std::lock_guard<std::mutex> l(p_->mx); std::vector<float> o; o.swap(p_->keep); return o; }

void KvoiceLane::feed(const std::complex<float>* iq, size_t n) {
    std::lock_guard<std::mutex> l(p_->mx);
    Impl& m = *p_;
    m.b48.clear();
    if (m.rs.passthrough()) m.b48.assign(iq, iq + n); else m.rs.process(iq, n, m.b48);
    if (!m.b48.empty()) m.rx->pushBaseband(reinterpret_cast<const std::complex<float>*>(m.b48.data()), m.b48.size());
    const size_t avail = m.rx->available();
    m.pcm.resize(avail);
    const size_t got = avail ? m.rx->pull(m.pcm.data(), avail) : 0;
    m.pcm.resize(got);
    const kaan::VoiceStatus st = m.rx->status();
    m.v.on = st.locked; m.v.snrDb = st.snr_db; m.v.quality = st.quality; m.v.offsetHz = st.offset_hz;
    if (!got) return;
    float pk = 0;
    for (float x : m.pcm) pk = std::max(pk, std::fabs(x));
    m.level = m.v.level = std::min(1.f, pk);
    if (m.keeping) m.keep.insert(m.keep.end(), m.pcm.begin(), m.pcm.end());
    if (m.tap) {
        std::vector<int16_t> s(got);
        for (size_t i = 0; i < got; i++) s[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, m.pcm[i])) * 32767.f);
        m.tap(s.data(), s.size());
    }
    if (m.silent) return;
    if (!m.out) { m.out = std::make_unique<dect2::AudioOut>(); m.out->start(48000); }
    m.out->setVolume(m.volume);
    m.out->setMuted(m.muted);
    m.out->setStartThreshold(4800);
    if (m.out->bufferedFrames() > 48000 / 2) m.out->flush();
    std::vector<float> st2(2 * got);
    for (size_t i = 0; i < got; i++) st2[2 * i] = st2[2 * i + 1] = std::max(-1.f, std::min(1.f, m.pcm[i]));
    m.out->write(st2.data(), (int)got);
}

KvoiceView KvoiceLane::view() const { std::lock_guard<std::mutex> l(p_->mx); return p_->v; }

}  // namespace kaalapp
