// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kaan_wide.h"
#include "dect2/dsp/dsp_compat.h"
#include "dect2/dsp/resampler.h"
#include <cmath>

namespace kaalapp {

struct KaanWideDemodulator::Impl {
    kaan::StereoDemodulator dem{dect2::fftSplit};
    dect2::RationalResampler down, up;
    std::vector<dect2::cf32> mixed, in, out;
    double inRate = 48000, phase = 0;
    bool ok = false;
};

KaanWideDemodulator::KaanWideDemodulator() : p_(std::make_unique<Impl>()) {}
KaanWideDemodulator::~KaanWideDemodulator() = default;
bool KaanWideDemodulator::configure(double r) {
    Impl& m = *p_;
    m.inRate = r;
    m.ok = r >= 40000 && m.down.configure(r, kaan::kStereoFs) && m.up.configure(kaan::kStereoFs, 48000);
    reset();
    return m.ok;
}
void KaanWideDemodulator::reset() { Impl& m = *p_; m.dem.reset(); m.down.reset(); m.up.reset(); m.phase = 0; }
void KaanWideDemodulator::retuned(double d) { Impl& m = *p_; if (!m.dem.retuned(d, m.inRate)) reset(); }
void KaanWideDemodulator::setListen(bool on) { p_->dem.setListen(on); }
void KaanWideDemodulator::process(const std::complex<float>* iq, size_t n, std::vector<float>& lr) {
    Impl& m = *p_;
    if (!m.ok) return;
    const double centre = m.dem.centreHz();
    if (centre != 0) {   // the signal is off to one side: into the middle before the filter
        constexpr double k2Pi = 6.28318530717958647692;
        m.mixed.resize(n);
        const double w = -k2Pi * centre / m.inRate;
        std::complex<double> osc = std::polar(1.0, m.phase); const std::complex<double> st = std::polar(1.0, w);
        for (size_t i = 0; i < n; i++) { m.mixed[i] = iq[i] * dect2::cf32((float)osc.real(), (float)osc.imag()); osc *= st; }
        m.phase = std::fmod(m.phase + w * (double)n, k2Pi);
        iq = m.mixed.data();
    }
    if (m.down.passthrough()) m.dem.process(iq, n);
    else { m.in.clear(); m.down.process(iq, n, m.in); m.dem.process(m.in.data(), m.in.size()); }
    if (m.dem.centreHz() != centre) m.down.reset();
    if (!m.dem.ready()) return;
    m.out.clear(); m.up.process(m.dem.sound(), m.dem.ready(), m.out); m.dem.clearSound();
    const size_t o = lr.size(); lr.resize(o + 2 * m.out.size());
    for (size_t i = 0; i < m.out.size(); i++) { lr[o + 2 * i] = m.out[i].real(); lr[o + 2 * i + 1] = m.out[i].imag(); }
}
KaanWideStatus KaanWideDemodulator::status() const { return p_->dem.status(); }
bool KaanWideDemodulator::takePacket(std::vector<uint8_t>& p) { return p_->dem.takePacket(p); }

}  // namespace kaalapp
