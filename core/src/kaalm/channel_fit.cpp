// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "channel_fit.h"
#include <algorithm>
#include <cmath>
#include <functional>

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

constexpr double kRates[] = {0.0005, 0.003, 0.008, 0.016, 0.03, 0.05, 0.075, 0.11};   // turns per symbol (48 ms: 0.01 to 2.3 Hz)
constexpr double kWidths[] = {0.03, 0.1, 0.25, 0.5, 0.8, 1.2, 1.8};                    // half the spread of the delays, ms
constexpr double kPathWidths[] = {0.03, 0.1, 0.2};   // the same of each of several paths
constexpr size_t kMostPaths = 4;
constexpr int kMostTaps = 28;   // reference tones along the carriers looked at together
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
    for (double r : kRates)
        for (double db = -10; db <= 35; db += 3) {
            const double v = std::pow(10, -db / 10);
            double quad = 0, det = 0, num = 0;
            bool ok = true;
            for (const Group& g : groups) {
                Factor f;
                if (!(ok = timeFactor(g, r, v, f))) break;
                for (int i : g.who) {
                    const auto& a = kn[use[i]];
                    x.resize(a.size());
                    for (size_t j = 0; j < a.size(); j++) x[j] = cd(a[j].h);
                    f.forward(x.data());
                    for (const cd& c : x) quad += std::norm(c);
                }
                det += f.logDet * (double)g.who.size();
                num += (double)f.n * (double)g.who.size();
            }
            if (!ok || quad <= 0) continue;
            const double like = -num * std::log(quad / num) - det;
            if (like > best) { best = like; rate = r; nu = v; power = quad / num; }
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
    for (const Delays& d : tried) {
        double quad = 0, det = 0, num = 0;
        bool ok = true;
        for (int s = 0; ok && s + seg <= M; s += seg) {
            Factor f;
            if (!(ok = freqFactor(s, seg, d, f))) break;
            x.resize(seg);
            int rows = 0;
            for (int t = 1; t <= T; t += 2, rows++) {
                for (int i = 0; i < seg; i++) x[i] = A[t][s + i];
                f.forward(x.data());
                for (const cd& v : x) quad += std::norm(v);
            }
            det += f.logDet * rows;
            num += (double)rows * seg;
        }
        if (!ok || quad <= 0) continue;
        const double like = -num * std::log(quad / num) - det;
        if (like > best) { best = like; most = &d; }
    }
    // what the solver works with: the channel is Bf z Bt^T with independent z of the same power
    out.K = K;
    out.T = T;
    out.power = power;
    out.rf = lowRank(K, [&](int i, int j) { return corrF(*most, i - j); }, out.Bf);
    out.rt = lowRank(3 * (T + 1), [&](int i, int j) { return cd(corrT(rate, (i - j) / 3.0)); }, out.Bt);   // three places in every symbol, for the change within it
    // values the channel has room for, for the error of the estimate
    out.freedom = (double)most->at.size() * (2 * most->width * turnsPerMs * K + 1) * (4 * rate * T + 1);
    return true;
}

// Conjugate gradients for (A^H W A + noise) z = A^H W y, A from z to the cells with a weight.
void ChannelFit::solve(const std::vector<std::vector<cf>>& y, const std::vector<std::vector<float>>& w) {
    const size_t n = (size_t)rf * rt;
    const float reg = (float)(noise / power);
    std::vector<cf> mid((size_t)rf * (T + 1));
    auto cells = [&](const std::vector<cf>& z, int sub, std::vector<std::vector<cf>>& o) {
        o.assign(T + 1, std::vector<cf>(K, cf(0, 0)));
        for (int t = 0; t <= T; t++) {
            std::vector<cf> m(rf, cf(0, 0));
            for (int b = 0; b < rt; b++) { const float g = Bt[(size_t)(3 * t + sub) * rt + b].real(); for (int a = 0; a < rf; a++) m[a] += z[(size_t)b * rf + a] * g; }
            for (int k = 0; k < K; k++) {
                const cf* f = &Bf[(size_t)k * rf];
                float re = 0, im = 0;
                for (int a = 0; a < rf; a++) { re += f[a].real() * m[a].real() - f[a].imag() * m[a].imag(); im += f[a].real() * m[a].imag() + f[a].imag() * m[a].real(); }
                o[t][k] = cf(re, im);
            }
        }
    };
    auto adjoint = [&](const std::vector<std::vector<cf>>& v, std::vector<cf>& z) {   // of W v
        z.assign(n, cf(0, 0));
        for (int t = 0; t <= T; t++) {
            std::vector<cf> m(rf, cf(0, 0));
            for (int k = 0; k < K; k++) {
                if (w[t][k] <= 0) continue;
                const cf* f = &Bf[(size_t)k * rf];
                const float xr = v[t][k].real() * w[t][k], xi = v[t][k].imag() * w[t][k];
                for (int a = 0; a < rf; a++) m[a] += cf(f[a].real() * xr + f[a].imag() * xi, f[a].real() * xi - f[a].imag() * xr);
            }
            for (int b = 0; b < rt; b++) { const float g = Bt[(size_t)(3 * t) * rt + b].real(); for (int a = 0; a < rf; a++) z[(size_t)b * rf + a] += m[a] * g; }
        }
    };
    std::vector<cf> r, q;
    adjoint(y, r);
    if (z.size() != n) z.assign(n, cf(0, 0));
    cells(z, 0, H);
    adjoint(H, q);
    double rr = 0, start = 0, sum = 0;
    for (size_t i = 0; i < n; i++) { start += std::norm(r[i]); r[i] -= q[i] + reg * z[i]; rr += std::norm(r[i]); }
    std::vector<cf> p = r;
    for (int it = 0; it < 60 && rr > 1e-6 * start; it++) {
        cells(p, 0, H);
        adjoint(H, q);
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
    std::vector<std::vector<cf>> before;
    cells(z, 0, H);
    cells(z, 1, dH);
    for (int t = 0; t <= T; t++) for (int k = 0; k < K; k++) dH[t][k] = (dH[t][k] - H[t][k]) * 3.f;
    for (const auto& row : w) for (float v : row) sum += v;
    error = noise * std::min(1.0, freedom / std::max(sum, 1.0));
}

}  // namespace dect2::kaalm
