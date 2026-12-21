// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KASA link: the burst with its carrier tone, the Doppler tracker and the stream receiver (docs/KASA.md).
#include "dect2/kasa/kasa.h"
#include <algorithm>
#include <cmath>
#include <mutex>

namespace dect2::kasa {
namespace {
constexpr double kPi = 3.14159265358979323846, kFs = 48000.0;
constexpr int kFft = 4096, kHop = 1024, kBlk = 8;   // acquisition window; tracker update every kBlk samples
// n = kFft only (the acquisition window); the twiddles and the bit reversal are tabulated once
void fft(std::vector<cf>& a) {
    const size_t n = a.size();
    static const std::vector<cf> tw = [] {
        std::vector<cf> w((size_t)kFft / 2);
        for (size_t k = 0; k < w.size(); k++) {
            const double ang = -2 * kPi * (double)k / (double)kFft;
            w[k] = cf((float)std::cos(ang), (float)std::sin(ang));
        }
        return w;
    }();
    static const std::vector<uint16_t> rev = [] {
        std::vector<uint16_t> r((size_t)kFft, 0);
        for (size_t i = 1, j = 0; i < r.size(); i++) { size_t bit = r.size() >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; r[i] = (uint16_t)j; }
        return r;
    }();
    for (size_t i = 0; i < n; i++) if (i < rev[i]) std::swap(a[i], a[rev[i]]);
    for (size_t len = 2; len <= n; len <<= 1) {
        const size_t half = len / 2, step = (size_t)kFft / len;
        for (size_t i = 0; i < n; i += len) for (size_t k = 0; k < half; k++) {
            const cf u = a[i + k], v = a[i + k + half] * tw[k * step];
            a[i + k] = u + v; a[i + k + half] = u - v;
        }
    }
}
}  // namespace

std::vector<cf> burst(Profile p, const std::vector<uint8_t>& packet) {
    const std::vector<cf> s = narrow::modulate(p, packet);
    const size_t lead = (size_t)(kToneLeadSec * kFs), tail = (size_t)(kToneTailSec * kFs);
    std::vector<cf> y(lead + s.size() + tail);
    const double gS = 1.0 / std::sqrt(1.0 + kToneShare), gT = std::sqrt(kToneShare / (1.0 + kToneShare));
    for (size_t i = 0; i < y.size(); i++) {
        const double ph = 2 * kPi * kToneHz / kFs * (double)(i % 8 == 0 ? 0 : i % 8) ;
        y[i] = cf((float)(gT * std::cos(ph)), (float)(gT * std::sin(ph)));
        if (i >= lead && i - lead < s.size()) y[i] += (float)gS * s[i - lead];
    }
    return y;
}

struct Receiver::Impl {
    mutable std::mutex mu;
    // tracker
    bool track = false;
    std::vector<cf> ring; size_t rpos = 0, rfill = 0; int hop = 0;
    double psi = 0, w = 0, r = 0;           // phase (rad), offset (rad/s), drift (rad/s^2) of the tone from its nominal place
    long n = 0; int bc = 0; cf z{0, 0};
    double a = 2 * kPi * 7.0;               // loop poles
    double mean = 0, m2 = 0; long age = 0;
    cf notch{0, 0};
    std::unique_ptr<narrow::Receiver> rx;
    // state
    View v; PictureAssembler pic; int rev = 0; long lastPacketN = 0;
    std::map<int, TmRow> rows; std::map<int, std::string> names; std::map<int, long> seen;
    long total = 0;

    Impl() { ring.assign(kFft, cf(0, 0)); }
    bool acquire(double& fHz) {
        static const std::vector<float> hann = [] {
            std::vector<float> w((size_t)kFft);
            for (int i = 0; i < kFft; i++) w[(size_t)i] = 0.5f - 0.5f * (float)std::cos(2 * kPi * i / kFft);
            return w;
        }();
        std::vector<cf> a(kFft);
        for (int i = 0; i < kFft; i++) a[(size_t)i] = ring[(rpos + (size_t)i) & (kFft - 1)] * hann[(size_t)i];
        fft(a);
        const int lo = (int)((kToneHz - 10600) / kFs * kFft + kFft) % kFft, cnt = (int)(21200 / kFs * kFft);
        std::vector<float> pw((size_t)cnt);
        int bi = 0;
        for (int i = 0; i < cnt; i++) { pw[(size_t)i] = std::norm(a[(size_t)((lo + i) % kFft)]); if (pw[(size_t)i] > pw[(size_t)bi]) bi = i; }
        std::vector<float> s = pw; std::nth_element(s.begin(), s.begin() + cnt / 2, s.end());
        const float med = s[(size_t)cnt / 2];
        if (!(pw[(size_t)bi] > 20.f * med) || bi < 1 || bi >= cnt - 1) return false;
        const double l0 = std::log(pw[(size_t)bi - 1] + 1e-20), l1 = std::log(pw[(size_t)bi]), l2 = std::log(pw[(size_t)bi + 1] + 1e-20);
        const double d = 0.5 * (l0 - l2) / (l0 - 2 * l1 + l2 - 1e-30);
        fHz = ((double)(lo + bi) + d) / kFft * kFs;
        if (fHz > kFs / 2) fHz -= kFs;
        return true;
    }
    void startTrack(double fHz) {
        track = true; w = 2 * kPi * (fHz - kToneHz); r = 0; psi = 0; bc = 0; z = cf(0, 0); mean = m2 = 0; age = 0; notch = cf(0, 0);
        // phase from the last 512 samples
        cf c(0, 0);
        for (int i = 0; i < 512; i++) { const size_t idx = (rpos + kFft - 512 + (size_t)i) % kFft; const double ph = 2 * kPi * fHz / kFs * i; c += ring[idx] * cf((float)std::cos(ph), (float)-std::sin(ph)); }
        psi = std::arg(c); psi -= 2 * kPi * (fHz - kToneHz) / kFs * 0;
        rx = std::make_unique<narrow::Receiver>();
    }
    void stopTrack() {
        if (rx) { std::vector<cf> zero(6000, cf(0, 0)); rx->push(zero.data(), zero.size()); take(); }
        rx.reset(); track = false; rfill = 0; hop = 0;
    }
    void take() {
        if (!rx) return;
        for (auto& m : rx->take()) {
            Packet pk;
            if (!unpack(m.data.data(), m.data.size(), pk)) continue;
            v.on = true; v.packets++; v.callsign = pk.callsign; v.profile = m.profile; v.snrDb = m.snrDb;
            v.offsetHz = w / (2 * kPi); v.driftHzPerSec = r / (2 * kPi);
            for (const auto& l : pk.labels) names[l.id] = l.name;
            for (const auto& c : pk.tm) {
                TmRow& t = rows[c.id]; const ChannelInfo ci = channelInfo(c.id);
                t.id = c.id; t.name = ci.name; t.unit = ci.unit; t.value = c.value; seen[c.id] = total;
            }
            for (auto& kv : names) if (rows.count(kv.first)) rows[kv.first].name = kv.second;
            if (pk.hasChunk && pic.add(pk.chunk)) rev++;
        }
    }
    void sample(cf x) {
        total++;
        if (!track) {
            ring[rpos] = x; rpos = (rpos + 1) % kFft; if (rfill < (size_t)kFft) rfill++;
            if (rfill == (size_t)kFft && ++hop >= kHop) { hop = 0; double f; if (acquire(f)) startTrack(f); }
            return;
        }
        const double ph = psi + (double)(n % 8) * kPi / 4;   // the tone's nominal phase runs a quarter... (kToneHz / kFs = 1/8)
        const cf t((float)std::cos(ph), (float)-std::sin(ph));
        z += x * t;
        cf y = x * cf((float)std::cos(psi), (float)-std::sin(psi));
        // take the tone out of the signal the modem sees
        const double tp = (double)(n % 8) * kPi / 4;
        const cf tc((float)std::cos(tp), (float)-std::sin(tp));
        notch += (y * tc - notch) * (1.f / 256.f);
        y -= notch * cf(tc.real(), -tc.imag());
        rx->push(&y, 1);
        psi += w / kFs; n++;
        if (++bc >= kBlk) {
            bc = 0;
            const double T = kBlk / kFs, e = std::atan2((double)z.imag(), (double)z.real());
            psi += 3 * a * T * e; w += 3 * a * a * T * e + r * T; r += a * a * a * T * e;
            mean += (z.real() - mean) * (1.0 / 1200); m2 += ((double)std::norm(z) - m2) * (1.0 / 1200);
            z = cf(0, 0); age++;
            if (age > 2400) {   // 0.4 s of grace, then the tone must stand out of the noise
                const double var = std::max(m2 - mean * mean, 1e-30);
                if (!(mean > 3.0 * std::sqrt(var / 1200))) stopTrack();
            }
        }
        if ((n & 0x3fff) == 0 && rx) take();
    }
};

Receiver::Receiver() : p_(new Impl) {}
Receiver::~Receiver() = default;
void Receiver::push(const cf* x, size_t n) {
    std::lock_guard<std::mutex> g(p_->mu);
    for (size_t i = 0; i < n; i++) p_->sample(x[i]);
    p_->take();
    p_->v.locked = p_->track;
    if (p_->track) { p_->v.offsetHz = p_->w / (2 * kPi); p_->v.driftHzPerSec = p_->r / (2 * kPi); }
}
void Receiver::clear() { std::lock_guard<std::mutex> g(p_->mu); p_->stopTrack(); p_->v = View(); p_->pic.reset(); p_->rows.clear(); p_->names.clear(); p_->rev++; }
bool Receiver::locked() const { std::lock_guard<std::mutex> g(p_->mu); return p_->track; }
double Receiver::offsetHz() const { std::lock_guard<std::mutex> g(p_->mu); return p_->w / (2 * kPi); }
double Receiver::driftHzPerSec() const { std::lock_guard<std::mutex> g(p_->mu); return p_->r / (2 * kPi); }
int Receiver::packets() const { std::lock_guard<std::mutex> g(p_->mu); return p_->v.packets; }
int Receiver::pictureRev() const { std::lock_guard<std::mutex> g(p_->mu); return p_->rev; }
View Receiver::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    View v = p_->v;
    for (auto& kv : p_->rows) { TmRow t = kv.second; t.ageSec = (double)(p_->total - p_->seen.at(kv.first)) / kFs; v.tm.push_back(t); }
    v.pictureRev = p_->rev;
    if (p_->pic.any()) { v.pp = p_->pic.params(); v.pid = p_->pic.pid(); v.have = p_->pic.have(); v.total = p_->pic.total(); v.chunkMap = p_->pic.map(); v.rgb = p_->pic.render(); }
    return v;
}

}  // namespace dect2::kasa
