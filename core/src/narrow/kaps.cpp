// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KAPS: the beacon format and a receiver bank on the KA-NARROW modem. The format is in docs/KAPS.md.
#include "dect2/narrow/kaps.h"
#include <algorithm>
#include <cmath>

namespace dect2::kaps {
using narrow::cf;

namespace {
constexpr char kAlphabet[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-/";   // 39 characters: a callsign of 8 is 39^8 < 2^43
constexpr int kBase = 39;
constexpr int kCallBits = 43, kLatBits = 22, kLonBits = 23;
constexpr int kAltBits = 13, kSpeedBits = 9, kHeadBits = 9;
constexpr double kAltStep = 8, kAltBase = -400;
constexpr double kTempStep = 0.5, kTempBase = -60;
constexpr double kPi = 3.14159265358979323846;

struct BitWriter {
    std::vector<uint8_t> v;
    size_t bits = 0;
    void put(uint64_t x, int n) {
        for (int i = n - 1; i >= 0; i--) {
            if (bits % 8 == 0) v.push_back(0);
            if ((x >> i) & 1) v.back() |= (uint8_t)(0x80 >> (bits % 8));
            bits++;
        }
    }
};
struct BitReader {
    const std::vector<uint8_t>& v;
    size_t at = 0;
    bool ok = true;
    uint64_t get(int n) {
        uint64_t x = 0;
        for (int i = 0; i < n; i++) {
            if (at >= v.size() * 8) { ok = false; return 0; }
            x = (x << 1) | ((v[at / 8] >> (7 - at % 8)) & 1u);
            at++;
        }
        return x;
    }
};
int callIndex(char c) { for (int i = 0; i < kBase; i++) if (kAlphabet[i] == c) return i; return -1; }
uint64_t quant(double x, double base, double step, uint64_t maxv) {
    const double q = std::floor((x - base) / step + 0.5);
    return q < 0 ? 0 : q > (double)maxv ? maxv : (uint64_t)q;
}
}  // namespace

bool validCall(const std::string& c) {
    if (c.empty() || (int)c.size() > kCallMax) return false;
    for (char ch : c) if (ch == ' ' || callIndex(ch) < 0) return false;
    return true;
}
std::string cleanStatus(const std::string& s) {
    std::string o;
    for (unsigned char c : s) if (c >= 32 && c < 127 && (int)o.size() < kStatusMax) o += (char)c;
    return o;
}

int packedBits(const Beacon& b) {
    int n = 3 + 3 + kCallBits + kLatBits + kLonBits + 6;
    if (b.hasMotion) n += kAltBits + kSpeedBits + kHeadBits;
    if (b.hasTelemetry) n += 7 + 8 + 24;
    if (!cleanStatus(b.status).empty()) n += 6 + 7 * (int)cleanStatus(b.status).size();
    return n;
}

std::vector<uint8_t> pack(const Beacon& b) {
    if (!validCall(b.call)) return {};
    const std::string st = cleanStatus(b.status);
    BitWriter w;
    w.put(kVersion, 3);
    w.put((b.hasMotion ? 1 : 0) | (b.hasTelemetry ? 2 : 0) | (st.empty() ? 0 : 4), 3);
    uint64_t c = 0;
    for (int i = 0; i < kCallMax; i++) c = c * kBase + (uint64_t)(i < (int)b.call.size() ? callIndex(b.call[i]) : 0);
    w.put(c, kCallBits);
    w.put(quant(b.lat, -90, 180.0 / (double)(1u << kLatBits), (1u << kLatBits) - 1), kLatBits);
    double lon = std::fmod(b.lon + 180, 360);
    if (lon < 0) lon += 360;
    w.put(quant(lon, 0, 360.0 / (double)(1u << kLonBits), (1u << kLonBits) - 1), kLonBits);
    w.put((uint64_t)std::max(0, std::min(kIcons - 1, b.icon)), 6);
    if (b.hasMotion) {
        w.put(quant(b.altM, kAltBase, kAltStep, (1u << kAltBits) - 1), kAltBits);
        w.put((uint64_t)std::max(0, std::min((1 << kSpeedBits) - 1, b.speedKmh)), kSpeedBits);
        w.put((uint64_t)(((b.headingDeg % 360) + 360) % 360), kHeadBits);
    }
    if (b.hasTelemetry) {
        w.put((uint64_t)std::max(0, std::min(100, b.batteryPct)), 7);
        w.put(quant(b.tempC, kTempBase, kTempStep, 255), 8);
        for (int i = 0; i < 3; i++) w.put((uint64_t)std::max(0, std::min(255, b.user[i])), 8);
    }
    if (!st.empty()) {
        w.put(st.size(), 6);
        for (char ch : st) w.put((uint64_t)ch, 7);
    }
    return w.v;
}

bool unpack(const std::vector<uint8_t>& bytes, Beacon& out) {
    BitReader r{bytes};
    if (r.get(3) != (uint64_t)kVersion) return false;
    const unsigned flags = (unsigned)r.get(3);
    Beacon b;
    uint64_t c = r.get(kCallBits);
    if (!r.ok || c >= 5352009260481ull) return false;   // 39^8
    std::string call(kCallMax, ' ');
    for (int i = kCallMax - 1; i >= 0; i--) { call[i] = kAlphabet[c % kBase]; c /= kBase; }
    while (!call.empty() && call.back() == ' ') call.pop_back();
    if (!validCall(call)) return false;
    b.call = call;
    b.lat = -90 + (double)r.get(kLatBits) * 180.0 / (double)(1u << kLatBits);
    b.lon = -180 + (double)r.get(kLonBits) * 360.0 / (double)(1u << kLonBits);
    b.icon = (int)r.get(6);
    if (flags & 1) {
        b.hasMotion = true;
        b.altM = kAltBase + (double)r.get(kAltBits) * kAltStep;
        b.speedKmh = (int)r.get(kSpeedBits);
        b.headingDeg = (int)r.get(kHeadBits);
        if (b.headingDeg > 359) return false;
    }
    if (flags & 2) {
        b.hasTelemetry = true;
        b.batteryPct = (int)r.get(7);
        b.tempC = kTempBase + (double)r.get(8) * kTempStep;
        for (int i = 0; i < 3; i++) b.user[i] = (int)r.get(8);
        if (b.batteryPct > 100) return false;
    }
    if (flags & 4) {
        const int n = (int)r.get(6);
        if (n < 1 || n > kStatusMax) return false;
        for (int i = 0; i < n; i++) {
            const int ch = (int)r.get(7);
            if (ch < 32 || ch > 126) return false;
            b.status += (char)ch;
        }
    }
    if (!r.ok) return false;
    out = b;
    return true;
}

double distanceKm(double la1, double lo1, double la2, double lo2) {
    const double d = kPi / 180, a = std::sin((la2 - la1) * d / 2), b = std::sin((lo2 - lo1) * d / 2);
    const double h = a * a + std::cos(la1 * d) * std::cos(la2 * d) * b * b;
    return 2 * 6371.0 * std::asin(std::min(1.0, std::sqrt(h)));
}
double bearingDeg(double la1, double lo1, double la2, double lo2) {
    const double d = kPi / 180;
    const double y = std::sin((lo2 - lo1) * d) * std::cos(la2 * d);
    const double x = std::cos(la1 * d) * std::sin(la2 * d) - std::sin(la1 * d) * std::cos(la2 * d) * std::cos((lo2 - lo1) * d);
    double t = std::atan2(y, x) / d;
    if (t < 0) t += 360;
    return t;
}

double channelOffsetHz(int channel) { return kChannelHz * (double)std::max(-kChannelMax, std::min(kChannelMax, channel)); }

std::vector<cf> modulate(narrow::Profile p, const Beacon& b, int channel) {
    std::vector<cf> s = narrow::modulate(p, pack(b));
    const double off = channelOffsetHz(channel);
    if (off == 0) return s;
    for (size_t i = 0; i < s.size(); i++) {
        const double ph = 2 * kPi * off * (double)i / narrow::kFsAir;
        s[i] *= cf((float)std::cos(ph), (float)std::sin(ph));
    }
    return s;
}

struct Bank::Impl {
    struct Chan { int channel; std::unique_ptr<narrow::Receiver> rx; double phase = 0; };
    std::vector<Chan> ch;
    std::vector<cf> tmp;
    int lo = -kChannelMax, hi = kChannelMax;
    // A strong beacon is also decoded by the receivers on the channels beside it. Beacons wait here a moment, and of those that are the same (same callsign
    // and bytes, started within kSameSec) only the one with the best SNR leaves.
    struct Pending { Heard h; std::vector<uint8_t> bytes; double arrivedSec; };
    std::vector<Pending> pending;
    double pushedSec = 0;
    void build() {
        pending.clear();
        ch.clear();
        for (int c = lo; c <= hi; c++) { Chan x; x.channel = c; x.rx = std::make_unique<narrow::Receiver>(); ch.push_back(std::move(x)); }
    }
};
Bank::Bank() : p_(new Impl) { p_->build(); }
Bank::~Bank() = default;
void Bank::setChannels(int lo, int hi) {
    p_->lo = std::max(-kChannelMax, std::min(kChannelMax, lo));
    p_->hi = std::max(p_->lo, std::min(kChannelMax, hi));
    p_->build();
}
void Bank::push(const cf* x, size_t n) {
    Impl& m = *p_;
    m.pushedSec += (double)n / narrow::kFsAir;
    m.tmp.resize(n);
    for (auto& c : m.ch) {
        if (c.channel == 0) { c.rx->push(x, n); continue; }
        const double step = -2 * kPi * channelOffsetHz(c.channel) / narrow::kFsAir;
        const std::complex<double> turn = std::polar(1.0, step);
        std::complex<double> osc = std::polar(1.0, c.phase);
        for (size_t i = 0; i < n; i++) { m.tmp[i] = x[i] * cf((float)osc.real(), (float)osc.imag()); osc *= turn; }
        c.phase = std::fmod(c.phase + step * (double)n, 2 * kPi);
        c.rx->push(m.tmp.data(), n);
    }
}
std::vector<Heard> Bank::take(bool flush) {
    constexpr double kSameSec = 1.5, kHoldSec = 0.5;
    Impl& m = *p_;
    for (auto& c : m.ch)
        for (auto& r : c.rx->take()) {
            Impl::Pending q;
            if (!unpack(r.data, q.h.beacon)) continue;
            q.h.profile = r.profile; q.h.channel = c.channel; q.h.snrDb = r.snrDb; q.h.offsetHz = r.offsetHz; q.h.timeSec = r.startSec;
            q.bytes = r.data; q.arrivedSec = m.pushedSec;
            m.pending.push_back(std::move(q));
        }
    std::stable_sort(m.pending.begin(), m.pending.end(), [](const Impl::Pending& a, const Impl::Pending& b) { return a.h.timeSec < b.h.timeSec; });
    std::vector<Heard> out;
    std::vector<Impl::Pending> keep;
    std::vector<bool> used(m.pending.size(), false);
    for (size_t i = 0; i < m.pending.size(); i++) {
        if (used[i]) continue;
        size_t best = i;
        double last = m.pending[i].arrivedSec;
        std::vector<size_t> group{i};
        for (size_t j = i + 1; j < m.pending.size(); j++) {
            if (used[j] || m.pending[j].h.timeSec - m.pending[i].h.timeSec > kSameSec) continue;
            if (m.pending[j].h.beacon.call != m.pending[i].h.beacon.call || m.pending[j].bytes != m.pending[i].bytes) continue;
            used[j] = true;
            group.push_back(j);
            last = std::max(last, m.pending[j].arrivedSec);
            if (m.pending[j].h.snrDb > m.pending[best].h.snrDb) best = j;
        }
        used[i] = true;
        if (flush || m.pushedSec - last >= kHoldSec) out.push_back(m.pending[best].h);
        else for (size_t j : group) keep.push_back(m.pending[j]);   // the others of its group may still come
    }
    m.pending = std::move(keep);
    std::sort(out.begin(), out.end(), [](const Heard& a, const Heard& b) { return a.timeSec < b.timeSec; });
    return out;
}

void Book::add(const Heard& h, double nowSec) {
    auto it = m_.find(h.beacon.call);
    if (it == m_.end()) {
        Station s;
        s.firstSec = nowSec;
        it = m_.emplace(h.beacon.call, s).first;
    }
    Station& s = it->second;
    s.beacon = h.beacon; s.profile = h.profile; s.channel = h.channel; s.snrDb = h.snrDb; s.lastSec = nowSec; s.count++;
}
std::vector<Station> Book::list() const {
    std::vector<Station> o;
    for (const auto& kv : m_) o.push_back(kv.second);
    std::sort(o.begin(), o.end(), [](const Station& a, const Station& b) { return a.lastSec > b.lastSec; });
    return o;
}

}  // namespace dect2::kaps
