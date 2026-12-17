// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "channel_fit.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>

namespace dect2::kaalm {
namespace {
using cd = std::complex<double>;
using cf = std::complex<float>;
constexpr double kPi = 3.14159265358979323846;

// Cholesky factor of a Hermitian positive definite matrix (lower part, row by row).
struct Factor {
    int n = 0;
    std::vector<cd> l;
    double logDet = 0;
    bool make(int size, std::vector<cd> a) {
        n = size;
        l = std::move(a);
        logDet = 0;
        for (int j = 0; j < n; j++) {
            double d = l[j * n + j].real();
            for (int i = 0; i < j; i++) d -= std::norm(l[j * n + i]);
            if (!(d > 1e-14)) return false;
            const double r = std::sqrt(d);
            logDet += std::log(d);
            l[j * n + j] = r;
            for (int i = j + 1; i < n; i++) {
                cd s = l[i * n + j];
                for (int m = 0; m < j; m++) s -= l[i * n + m] * std::conj(l[j * n + m]);
                l[i * n + j] = s / r;
            }
        }
        return true;
    }
    void forward(cd* x) const {
        for (int i = 0; i < n; i++) {
            for (int m = 0; m < i; m++) x[i] -= l[i * n + m] * x[m];
            x[i] /= l[i * n + i].real();
        }
    }
    void back(cd* x) const {
        for (int i = n - 1; i >= 0; i--) {
            for (int m = i + 1; m < n; m++) x[i] -= std::conj(l[m * n + i]) * x[m];
            x[i] /= l[i * n + i].real();
        }
    }
};

double sinc(double x) { return std::abs(x) < 1e-9 ? 1 : std::sin(kPi * x) / (kPi * x); }

// B (n rows) with B B^H = the matrix, by Cholesky with pivots until 1e-5 of the diagonal (which is 1) is left. Gives the number of columns.
int lowRank(int n, const std::function<cd(int, int)>& a, std::vector<cf>& B) {
    std::vector<std::vector<cd>> c;
    std::vector<double> left(n, 1.0);
    while ((int)c.size() < n) {
        const int p = (int)(std::max_element(left.begin(), left.end()) - left.begin());
        if (left[p] < 1e-5) break;
        std::vector<cd> v(n);
        const double r = std::sqrt(left[p]);
        for (int i = 0; i < n; i++) {
            cd s = a(i, p);
            for (const auto& u : c) s -= u[i] * std::conj(u[p]);
            v[i] = s / r;
        }
        for (int i = 0; i < n; i++) left[i] = i == p ? 0 : std::max(0.0, left[i] - std::norm(v[i]));
        c.push_back(std::move(v));
    }
    const int r = (int)c.size();
    B.resize((size_t)n * r);
    for (int i = 0; i < n; i++) for (int j = 0; j < r; j++) B[(size_t)i * r + j] = cf(c[j][i]);
    return r;
}

// What depends only on where the reference tones lie, not on what was received, is the same for every frame of a station: kept between frames
// (the newest few), shared by all receivers. The key holds every number the value is made from.
template <class V> class Kept {
public:
    explicit Kept(size_t most) : most_(most) {}
    template <class Make> std::shared_ptr<const V> get(const std::vector<double>& key, const Make& make) {
        {
            std::lock_guard<std::mutex> l(mu_);
            const auto it = at_.find(key);
            if (it != at_.end()) { use_.splice(use_.begin(), use_, it->second); return it->second->second; }
        }
        auto v = std::make_shared<const V>(make());   // without the lock: the other receivers go on
        std::lock_guard<std::mutex> l(mu_);
        if (at_.count(key)) return v;
        use_.emplace_front(key, v);
        at_[key] = use_.begin();
        if (use_.size() > most_) { at_.erase(use_.back().first); use_.pop_back(); }
        return v;
    }
private:
    std::mutex mu_;
    std::list<std::pair<std::vector<double>, std::shared_ptr<const V>>> use_;
    std::map<std::vector<double>, typename std::list<std::pair<std::vector<double>, std::shared_ptr<const V>>>::iterator> at_;
    size_t most_;
};

// The inverses of the matrices of a set of models, for x^H M^-1 x summed over many x: that is the sum of inverse * (sum of x x^H), cell by cell. Of the
// Hermitian matrices only the lower half is kept, the cells beside the diagonal twice (their mirror image gives the conjugate).
struct Inverses {
    int n = 0;
    std::vector<char> ok;
    std::vector<double> logDet;
    std::vector<std::vector<double>> re, im;   // im stays empty for real matrices
};
void addInverse(Inverses& o, bool good, const Factor& f, bool real) {
    const int n = o.n;
    o.ok.push_back(good);
    o.logDet.push_back(good ? f.logDet : 0);
    o.re.emplace_back(); o.im.emplace_back();
    if (!good) return;
    std::vector<cd> w((size_t)n * n);   // rows: the inverse of the factor
    for (int i = 0; i < n; i++) {
        const double d = 1 / f.l[(size_t)i * n + i].real();
        for (int j = 0; j < i; j++) {
            cd s = 0;
            for (int m = j; m < i; m++) s -= f.l[(size_t)i * n + m] * w[(size_t)m * n + j];
            w[(size_t)i * n + j] = s * d;
        }
        w[(size_t)i * n + i] = d;
    }
    auto& re = o.re.back(); auto& im = o.im.back();
    re.reserve((size_t)n * (n + 1) / 2);
    if (!real) im.reserve((size_t)n * (n + 1) / 2);
    for (int i = 0; i < n; i++)
        for (int j = 0; j <= i; j++) {
            cd s = 0;
            for (int m = i; m < n; m++) s += std::conj(w[(size_t)m * n + i]) * w[(size_t)m * n + j];
            const double twice = i == j ? 1 : 2;
            re.push_back(twice * s.real());
            if (!real) im.push_back(twice * s.imag());
        }
}
double sumOf(const std::vector<double>& a, const std::vector<double>& b) {   // four sums side by side: the compiler makes vectors of them
    double s[4] = {0, 0, 0, 0};
    size_t i = 0;
    for (; i + 4 <= a.size(); i += 4) for (int k = 0; k < 4; k++) s[k] += a[i + k] * b[i + k];
    for (; i < a.size(); i++) s[0] += a[i] * b[i];
    return s[0] + s[1] + s[2] + s[3];
}
struct Basis { int r = 0; std::vector<cf> B; };
Kept<Inverses>& keptTime() { static Kept<Inverses> k(24); return k; }
Kept<Inverses>& keptFreq() { static Kept<Inverses> k(32); return k; }
Kept<Basis>& keptBasis() { static Kept<Basis> k(24); return k; }
constexpr size_t kMostInverse = 64;   // a larger matrix is not worth its memory (it does not occur: a carrier has at most a reference tone per symbol)

constexpr double kRates[] = {0.0005, 0.003, 0.008, 0.016, 0.03, 0.05, 0.075, 0.11};   // turns per symbol (48 ms: 0.01 to 2.3 Hz)
constexpr double kWidths[] = {0.03, 0.1, 0.25, 0.5, 0.8, 1.2, 1.8};                    // half the spread of the delays, ms
constexpr double kPathWidths[] = {0.03, 0.1, 0.2};   // the same of each of several paths
constexpr size_t kMostPaths = 4;
constexpr int kMostTaps = 28;   // reference tones along the carriers looked at together

// o[k] = sum of f[a][k] m[a] over the rows a, f stored row by row (stride apart)
void sumOfRows(const float* fr, const float* fi, int stride, int rows, int n, const float* mr, const float* mi, float* or_, float* oi) {
    typedef float V __attribute__((vector_size(16)));
    constexpr int R = 4, B = 4 * R;
    int k = 0;
    for (; k + B <= n; k += B) {
        V sr[R] = {}, si[R] = {}, x[R], y[R];
        for (int a = 0; a < rows; a++) {
            std::memcpy(x, fr + (size_t)a * stride + k, sizeof x);
            std::memcpy(y, fi + (size_t)a * stride + k, sizeof y);
            for (int r = 0; r < R; r++) { sr[r] += x[r] * mr[a] - y[r] * mi[a]; si[r] += x[r] * mi[a] + y[r] * mr[a]; }
        }
        std::memcpy(or_ + k, sr, sizeof sr);
        std::memcpy(oi + k, si, sizeof si);
    }
    for (; k < n; k++) {
        float re = 0, im = 0;
        for (int a = 0; a < rows; a++) { const float x = fr[(size_t)a * stride + k], y = fi[(size_t)a * stride + k]; re += x * mr[a] - y * mi[a]; im += x * mi[a] + y * mr[a]; }
        or_[k] = re; oi[k] = im;
    }
}

// m[a] = sum of conj(g[k][a]) x[k] over the carriers k of the list, g stored carrier by carrier
void sumOfKnown(const float* gr, const float* gi, int n, const std::vector<int>& list, const float* xr, const float* xi, float* mr, float* mi) {
    typedef float V __attribute__((vector_size(16)));
    constexpr int R = 4, B = 4 * R;
    int a = 0;
    for (; a + B <= n; a += B) {
        V sr[R] = {}, si[R] = {}, x[R], y[R];
        for (int k : list) {
            std::memcpy(x, gr + (size_t)k * n + a, sizeof x);
            std::memcpy(y, gi + (size_t)k * n + a, sizeof y);
            for (int r = 0; r < R; r++) { sr[r] += x[r] * xr[k] + y[r] * xi[k]; si[r] += x[r] * xi[k] - y[r] * xr[k]; }
        }
        std::memcpy(mr + a, sr, sizeof sr);
        std::memcpy(mi + a, si, sizeof si);
    }
    for (; a < n; a++) {
        float re = 0, im = 0;
        for (int k : list) { const float x = gr[(size_t)k * n + a], y = gi[(size_t)k * n + a]; re += x * xr[k] + y * xi[k]; im += x * xi[k] - y * xr[k]; }
        mr[a] = re; mi[a] = im;
    }
}
}  // namespace

bool fitChannel(const std::vector<std::vector<ChannelKnot>>& kn, const std::vector<uint8_t>& skip, int T, double turnsPerMs, const std::vector<EchoPath>& paths, ChannelFit& out) {
    const int K = (int)kn.size();
    std::vector<int> use;   // carriers with reference tones
    for (int k = 0; k < K; k++) if (!skip[k] && kn[k].size() >= 2) use.push_back(k);
    const int M = (int)use.size();
    if (M < 3) return false;
    // carriers whose reference tones lie in the same symbols share their filters
    struct Group { std::vector<int> who; };
    std::vector<Group> groups;
    for (int i = 0; i < M; i++) {
        const auto& a = kn[use[i]];
        size_t g = 0;
        for (; g < groups.size(); g++) {
            const auto& b = kn[use[groups[g].who[0]]];
            if (a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const ChannelKnot& x, const ChannelKnot& y) { return x.t == y.t && x.b == y.b; })) break;
        }
        if (g == groups.size()) groups.push_back({});
        groups[g].who.push_back(i);
    }
    auto corrT = [](double rate, double dt) { return std::exp(-2 * kPi * kPi * rate * rate * dt * dt); };
    auto timeFactor = [&](const Group& g, double rate, double nu, Factor& f) {
        const auto& a = kn[use[g.who[0]]];
        const int n = (int)a.size();
        std::vector<cd> m((size_t)n * n);
        for (int i = 0; i < n; i++) for (int j = 0; j <= i; j++) m[i * n + j] = corrT(rate, a[i].t - a[j].t) + (i == j ? nu / (a[i].b * a[i].b) + 1e-6 : 0);
        return f.make(n, std::move(m));
    };
    // along the symbols: the most likely rate and noise, with the channel's power left open
    double best = -1e300, rate = 0, nu = 1, power = 0;
    std::vector<cd> x;
    constexpr int kNoises = 16;   // -10 to 35 dB in steps of 3
    auto noiseAt = [](int i) { return std::pow(10, -(-10.0 + 3 * i) / 10); };
    std::vector<std::shared_ptr<const Inverses>> inv;
    std::vector<std::vector<double>> seen;   // of each group: the sum of x x^T over its carriers, real and imaginary parts together
    for (const Group& g : groups) {
        const auto& a = kn[use[g.who[0]]];
        const int n = (int)a.size();
        if ((size_t)n > kMostInverse) return false;
        std::vector<double> key;
        for (const ChannelKnot& k : a) { key.push_back(k.t); key.push_back(k.b); }
        inv.push_back(keptTime().get(key, [&] {
            Inverses o;
            o.n = n;
            for (double r : kRates) for (int i = 0; i < kNoises; i++) { Factor f; const bool good = timeFactor(g, r, noiseAt(i), f); addInverse(o, good, f, true); }
            return o;
        }));
        std::vector<double> s((size_t)n * (n + 1) / 2, 0.0);
        for (int i : g.who) {
            const auto& b = kn[use[i]];
            size_t at = 0;
            for (int p = 0; p < n; p++) { const double pr = b[p].h.real(), pi = b[p].h.imag(); for (int q = 0; q <= p; q++) s[at++] += pr * b[q].h.real() + pi * b[q].h.imag(); }
        }
        seen.push_back(std::move(s));
    }
    size_t model = 0;
    for (double r : kRates)
        for (int i = 0; i < kNoises; i++, model++) {
            double quad = 0, det = 0, num = 0;
            bool ok = true;
            for (size_t g = 0; ok && g < groups.size(); g++) {
                if (!(ok = inv[g]->ok[model])) break;
                quad += sumOf(inv[g]->re[model], seen[g]);
                det += inv[g]->logDet[model] * (double)groups[g].who.size();
                num += (double)inv[g]->n * (double)groups[g].who.size();
            }
            if (!ok || quad <= 0) continue;
            const double like = -num * std::log(quad / num) - det;
            if (like > best) { best = like; rate = r; nu = noiseAt(i); power = quad / num; }
        }
    if (power <= 0) return false;
    out.rate = rate;
    out.noise = power * nu;
    std::vector<std::vector<cd>> A(T + 1, std::vector<cd>(M));
    std::vector<std::vector<double>> vA(T + 1, std::vector<double>(M));
    for (const Group& g : groups) {
        Factor f;
        if (!timeFactor(g, rate, nu, f)) return false;
        const auto& a = kn[use[g.who[0]]];
        std::vector<cd> w(f.n);
        for (int t = 1; t <= T; t++) {
            for (int j = 0; j < f.n; j++) w[j] = corrT(rate, t - a[j].t);
            f.forward(w.data());
            double got = 0;
            for (const cd& c : w) got += std::norm(c);
            f.back(w.data());
            for (int i : g.who) {
                const auto& b = kn[use[i]];
                cd s = 0;
                for (int j = 0; j < f.n; j++) s += w[j] * cd(b[j].h);
                A[t][i] = s;
                vA[t][i] = std::max(1 - got, 1e-6);
            }
        }
    }
    // along the carriers: the most likely place and spread of the delays. Segments of the reference tones, every symbol a sample of each.
    struct Delays { double width; std::vector<EchoPath> at; };   // every path as wide, powers with the sum 1
    auto corrF = [&](const Delays& d, double dk) {
        cd s = 0;
        for (const EchoPath& p : d.at) s += std::polar(p.power, -2 * kPi * p.at * turnsPerMs * dk);
        return s * sinc(2 * d.width * turnsPerMs * dk);
    };
    auto freqFactor = [&](int first, int n, const Delays& d, Factor& f) {
        std::vector<cd> m((size_t)n * n);
        for (int i = 0; i < n; i++)
            for (int j = 0; j <= i; j++) {
                m[i * n + j] = corrF(d, use[first + i] - use[first + j]);
                if (i == j) m[i * n + j] += 0.5 * (vA[T / 2][first + i] + vA[T / 2 + 1][first + i]) + 1e-5;
            }
        return f.make(n, std::move(m));
    };
    const int seg = std::min(M, kMostTaps);
    std::vector<Delays> tried;
    for (double w : kWidths)
        for (int c = -4; c <= 4; c++) {
            const double mid = c * std::max(0.5 * w, 0.05);
            if (std::abs(mid) <= 1.6) tried.push_back({w, {{mid, 1.0}}});
        }
    const size_t fixed = tried.size();   // the same in every frame; the places of the echoes are not
    if (paths.size() > 1) {
        std::vector<EchoPath> p = paths;
        std::sort(p.begin(), p.end(), [](const EchoPath& a, const EchoPath& b) { return a.power > b.power; });
        if (p.size() > kMostPaths) p.resize(kMostPaths);
        double all = 0;
        for (const EchoPath& e : p) all += e.power;
        for (EchoPath& e : p) e.power /= all;
        for (double w : kPathWidths) tried.push_back({w, p});
    }
    best = -1e300;
    const Delays* most = &tried[0];
    std::vector<double> quads(tried.size(), 0.0), dets(tried.size(), 0.0);
    std::vector<char> good(tried.size(), 1);
    double num = 0;
    const int rows = (T + 1) / 2;
    for (int s = 0; s + seg <= M; s += seg) {
        std::vector<double> sr((size_t)seg * (seg + 1) / 2, 0.0), si(sr.size(), 0.0);   // the sum of x x^H
        for (int t = 1; t <= T; t += 2) {
            size_t at = 0;
            const cd* v = &A[t][s];
            for (int p = 0; p < seg; p++) { const double pr = v[p].real(), pi = v[p].imag(); for (int q = 0; q <= p; q++, at++) { sr[at] += pr * v[q].real() + pi * v[q].imag(); si[at] += pi * v[q].real() - pr * v[q].imag(); } }
        }
        std::vector<double> key{turnsPerMs};
        for (int i = 0; i < seg; i++) { key.push_back(use[s + i] - use[s]); key.push_back(vA[T / 2][s + i] + vA[T / 2 + 1][s + i]); }
        const auto kept = keptFreq().get(key, [&] {
            Inverses o;
            o.n = seg;
            for (size_t d = 0; d < fixed; d++) { Factor f; const bool is = freqFactor(s, seg, tried[d], f); addInverse(o, is, f, false); }
            return o;
        });
        for (size_t d = 0; d < tried.size(); d++) {
            if (!good[d]) continue;
            if (d < fixed) {
                if (!kept->ok[d]) { good[d] = 0; continue; }
                quads[d] += sumOf(kept->re[d], sr) + sumOf(kept->im[d], si);
                dets[d] += kept->logDet[d] * rows;
                continue;
            }
            Factor f;
            if (!freqFactor(s, seg, tried[d], f)) { good[d] = 0; continue; }
            x.resize(seg);
            for (int t = 1; t <= T; t += 2) {
                for (int i = 0; i < seg; i++) x[i] = A[t][s + i];
                f.forward(x.data());
                for (const cd& v : x) quads[d] += std::norm(v);
            }
            dets[d] += f.logDet * rows;
        }
        num += (double)rows * seg;
    }
    for (size_t d = 0; d < tried.size(); d++) {
        if (!good[d] || quads[d] <= 0) continue;
        const double like = -num * std::log(quads[d] / num) - dets[d];
        if (like > best) { best = like; most = &tried[d]; }
    }
    // what the solver works with: the channel is Bf z Bt^T with independent z of the same power
    out.K = K;
    out.T = T;
    out.power = power;
    auto alongF = [&] { Basis b; b.r = lowRank(K, [&](int i, int j) { return corrF(*most, i - j); }, b.B); return b; };
    if (most < &tried[0] + fixed) { const auto b = keptBasis().get({1, (double)K, turnsPerMs, most->width, most->at[0].at}, alongF); out.rf = b->r; out.Bf = b->B; }
    else { Basis b = alongF(); out.rf = b.r; out.Bf = std::move(b.B); }
    const auto bt = keptBasis().get({2, (double)T, rate}, [&] { Basis b; b.r = lowRank(3 * (T + 1), [&](int i, int j) { return cd(corrT(rate, (i - j) / 3.0)); }, b.B); return b; });
    out.rt = bt->r;
    out.Bt = bt->B;   // three places in every symbol, for the change within it
    // values the channel has room for, for the error of the estimate
    out.freedom = (double)most->at.size() * (2 * most->width * turnsPerMs * K + 1) * (4 * rate * T + 1);
    return true;
}

// Conjugate gradients for (A^H W A + noise) z = A^H W y, A from z to the cells with a weight.
void ChannelFit::solve(const std::vector<std::vector<cf>>& y, const std::vector<std::vector<float>>& w) {
    // Real and imaginary parts apart, sixteen values at a time with their sums in registers. Every sum adds in the order of its formula.
    const size_t n = (size_t)rf * rt, cellsAll = (size_t)(T + 1) * K;
    const float reg = (float)(noise / power);
    std::vector<float> Fr((size_t)rf * K), Fi(Fr.size()), Gr(Fr.size()), Gi(Fr.size());   // Bf: by basis then carrier, and by carrier then basis
    for (int k = 0; k < K; k++)
        for (int a = 0; a < rf; a++) {
            const cf f = Bf[(size_t)k * rf + a];
            Fr[(size_t)a * K + k] = Gr[(size_t)k * rf + a] = f.real();
            Fi[(size_t)a * K + k] = Gi[(size_t)k * rf + a] = f.imag();
        }
    std::vector<std::vector<int>> known((size_t)T + 1);   // the carriers with a weight
    std::vector<float> W(cellsAll);
    for (int t = 0; t <= T; t++)
        for (int k = 0; k < K; k++) {
            W[(size_t)t * K + k] = w[t][k];
            if (!(w[t][k] <= 0)) known[t].push_back(k);
        }
    std::vector<float> mr((size_t)rf), mi((size_t)rf), Hr(cellsAll), Hi(cellsAll);
    auto cells = [&](const std::vector<cf>& from, int sub) {   // into Hr, Hi
        for (int t = 0; t <= T; t++) {
            std::fill(mr.begin(), mr.end(), 0.f);
            std::fill(mi.begin(), mi.end(), 0.f);
            for (int b = 0; b < rt; b++) {
                const float g = Bt[(size_t)(3 * t + sub) * rt + b].real();
                const cf* x = &from[(size_t)b * rf];
                for (int a = 0; a < rf; a++) { mr[a] += x[a].real() * g; mi[a] += x[a].imag() * g; }
            }
            sumOfRows(Fr.data(), Fi.data(), K, rf, K, mr.data(), mi.data(), Hr.data() + (size_t)t * K, Hi.data() + (size_t)t * K);
        }
    };
    std::vector<float> xr((size_t)K), xi((size_t)K);
    auto adjoint = [&](const std::vector<float>& vr, const std::vector<float>& vi, std::vector<cf>& to) {   // of W v
        to.assign(n, cf(0, 0));
        for (int t = 0; t <= T; t++) {
            const float* wt = &W[(size_t)t * K];
            const float* pr = &vr[(size_t)t * K];
            const float* pi = &vi[(size_t)t * K];
            for (int k = 0; k < K; k++) { xr[k] = pr[k] * wt[k]; xi[k] = pi[k] * wt[k]; }
            sumOfKnown(Gr.data(), Gi.data(), rf, known[t], xr.data(), xi.data(), mr.data(), mi.data());
            for (int b = 0; b < rt; b++) {
                const float g = Bt[(size_t)(3 * t) * rt + b].real();
                cf* o = &to[(size_t)b * rf];
                for (int a = 0; a < rf; a++) o[a] += cf(mr[a] * g, mi[a] * g);
            }
        }
    };
    std::vector<cf> r, q;
    {
        std::vector<float> yr(cellsAll), yi(cellsAll);
        for (int t = 0; t <= T; t++) for (int k = 0; k < K; k++) { yr[(size_t)t * K + k] = y[t][k].real(); yi[(size_t)t * K + k] = y[t][k].imag(); }
        adjoint(yr, yi, r);
    }
    if (z.size() != n) z.assign(n, cf(0, 0));
    cells(z, 0);
    adjoint(Hr, Hi, q);
    double rr = 0, start = 0, sum = 0;
    for (size_t i = 0; i < n; i++) { start += std::norm(r[i]); r[i] -= q[i] + reg * z[i]; rr += std::norm(r[i]); }
    std::vector<cf> p = r;
    for (int it = 0; it < 60 && rr > 1e-6 * start; it++) {
        cells(p, 0);
        adjoint(Hr, Hi, q);
        double pq = 0;
        for (size_t i = 0; i < n; i++) { q[i] += reg * p[i]; pq += (std::conj(p[i]) * q[i]).real(); }
        if (!(pq > 0)) break;
        const float a = (float)(rr / pq);
        double next = 0;
        for (size_t i = 0; i < n; i++) { z[i] += a * p[i]; r[i] -= a * q[i]; next += std::norm(r[i]); }
        const float b = (float)(next / rr);
        rr = next;
        for (size_t i = 0; i < n; i++) p[i] = r[i] + b * p[i];
    }
    auto rows = [&](std::vector<std::vector<cf>>& o) {
        o.resize((size_t)T + 1);
        for (int t = 0; t <= T; t++) {
            o[t].resize((size_t)K);
            for (int k = 0; k < K; k++) o[t][k] = cf(Hr[(size_t)t * K + k], Hi[(size_t)t * K + k]);
        }
    };
    cells(z, 0);
    rows(H);
    cells(z, 1);
    rows(dH);
    for (int t = 0; t <= T; t++) for (int k = 0; k < K; k++) dH[t][k] = (dH[t][k] - H[t][k]) * 3.f;
    for (const auto& row : w) for (float v : row) sum += v;
    error = noise * std::min(1.0, freedom / std::max(sum, 1.0));
}

}  // namespace dect2::kaalm
