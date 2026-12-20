// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA progressive picture: 8x8 DCT blocks in layers, chunks that decode on their own (docs/KASA.md).
#include "dect2/kasa/kasa.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace dect2::kasa {
namespace {

const uint8_t kZig[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                          35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
const uint8_t kQLuma[64] = {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
                            18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
const uint8_t kQChroma[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                              99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
const int kJpegQ[8] = {10, 20, 30, 40, 50, 62, 75, 88};
// zigzag ranges of the layers
const int kLo[6] = {0, 1, 6, 15, 0, 1}, kHi[6] = {1, 6, 15, 28, 1, 6};
const int kOrder[6] = {0, 4, 1, 5, 2, 3};   // sending order of the layers

struct Dct {
    float t[8][8];
    Dct() { for (int u = 0; u < 8; u++) for (int n = 0; n < 8; n++) t[u][n] = (float)(0.5 * (u == 0 ? 0.70710678118654752 : 1.0) * std::cos((2 * n + 1) * u * 3.14159265358979323846 / 16)); }
};
const Dct& dct() { static const Dct d; return d; }
void fdct(const float* in, float* out) {   // in 64 (row-major), out 64 natural order
    const Dct& d = dct();
    float tmp[64];
    for (int y = 0; y < 8; y++) for (int u = 0; u < 8; u++) { float a = 0; for (int x = 0; x < 8; x++) a += d.t[u][x] * in[y * 8 + x]; tmp[y * 8 + u] = a; }
    for (int v = 0; v < 8; v++) for (int u = 0; u < 8; u++) { float a = 0; for (int y = 0; y < 8; y++) a += d.t[v][y] * tmp[y * 8 + u]; out[v * 8 + u] = a; }
}
void idct(const float* in, float* out) {
    const Dct& d = dct();
    float tmp[64];
    for (int v = 0; v < 8; v++) for (int x = 0; x < 8; x++) { float a = 0; for (int u = 0; u < 8; u++) a += d.t[u][x] * in[v * 8 + u]; tmp[v * 8 + x] = a; }
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { float a = 0; for (int v = 0; v < 8; v++) a += d.t[v][y] * tmp[v * 8 + x]; out[y * 8 + x] = a; }
}
int stepOf(int quality, bool chroma, int natural) {
    const int q = kJpegQ[std::clamp(quality, 0, 7)];
    const int s = q < 50 ? 5000 / q : 200 - 2 * q;
    return std::clamp(((chroma ? kQChroma : kQLuma)[natural] * s + 50) / 100, 1, 255);
}

struct BitW {
    std::vector<uint8_t> b;
    size_t n = 0;
    void bit(int v) { if (n % 8 == 0) b.push_back(0); if (v) b.back() |= (uint8_t)(0x80 >> (n % 8)); n++; }
    void bits(uint32_t v, int k) { for (int i = k - 1; i >= 0; i--) bit((int)((v >> i) & 1)); }
    void ue(uint32_t v) { const uint32_t w = v + 1; int k = 0; while ((w >> k) > 1) k++; for (int i = 0; i < k; i++) bit(0); bits(w, k + 1); }
    void se(int v) { ue(v > 0 ? (uint32_t)(2 * v - 1) : (uint32_t)(-2 * v)); }
    void append(const BitW& o) { for (size_t i = 0; i < o.n; i++) bit((o.b[i / 8] >> (7 - i % 8)) & 1); }
};
struct BitR {
    const uint8_t* d; size_t n, pos = 0; bool bad = false;
    BitR(const uint8_t* p, size_t bytes) : d(p), n(bytes * 8) {}
    int bit() { if (pos >= n) { bad = true; return 0; } const int v = (d[pos / 8] >> (7 - pos % 8)) & 1; pos++; return v; }
    uint32_t bits(int k) { uint32_t v = 0; for (int i = 0; i < k; i++) v = (v << 1) | (uint32_t)bit(); return v; }
    uint32_t ue() { int k = 0; while (!bit() && !bad) { if (++k > 20) { bad = true; return 0; } } return ((1u << k) | (k ? bits(k) : 0)) - 1; }
    int se() { const uint32_t u = ue(); return (u & 1) ? (int)((u + 1) / 2) : -(int)(u / 2); }
};

struct PlaneGeom { int bw, bh; };
PlaneGeom geom(const PictureParams& pp, int plane) { return plane == 0 ? PlaneGeom{pp.w8, pp.h8} : PlaneGeom{(pp.w8 + 1) / 2, (pp.h8 + 1) / 2}; }
int layerBlocks(const PictureParams& pp, int layer) { const PlaneGeom g = geom(pp, layer >= 4 ? 1 : 0); return g.bw * g.bh; }
bool layerValid(const PictureParams& pp, int layer) { return layer >= 0 && layer < 6 && (layer < 4 || pp.colour); }

// writes one block's record of a layer; q: quantised zigzag coefficients of the plane(s) (64 per block)
void writeRecord(BitW& w, int layer, const std::vector<int16_t>* planes, int blk, int& prevDc) {
    for (int pl = layer >= 4 ? 1 : 0; pl <= (layer >= 4 ? 2 : 0); pl++) {
        const int16_t* c = &planes[pl][(size_t)blk * 64];
        if (kLo[layer] == 0) { w.se(c[0] - prevDc); prevDc = c[0]; continue; }
        std::vector<std::pair<int, int>> pr;
        int run = 0;
        for (int z = kLo[layer]; z < kHi[layer]; z++) { if (c[z] == 0) run++; else { pr.push_back({run, c[z]}); run = 0; } }
        w.ue((uint32_t)pr.size());
        for (const auto& p : pr) { w.ue((uint32_t)p.first); w.ue(p.second > 0 ? (uint32_t)(2 * p.second - 2) : (uint32_t)(-2 * p.second - 1)); }
    }
}
bool readRecord(BitR& r, int layer, std::vector<int16_t>* planes, int blk, int& prevDc) {
    for (int pl = layer >= 4 ? 1 : 0; pl <= (layer >= 4 ? 2 : 0); pl++) {
        int16_t* c = &planes[pl][(size_t)blk * 64];
        if (kLo[layer] == 0) { prevDc += r.se(); c[0] = (int16_t)std::clamp(prevDc, -2000, 2000); prevDc = c[0]; continue; }
        const uint32_t np = r.ue();
        int z = kLo[layer];
        for (uint32_t i = 0; i < np && !r.bad; i++) {
            z += (int)r.ue();
            const uint32_t u = r.ue();
            if (z >= kHi[layer]) return false;
            c[z++] = (int16_t)((u & 1) ? -(int)((u + 1) / 2) : (int)(u / 2) + 1);
        }
    }
    return !r.bad;
}

}  // namespace

size_t EncodedPicture::bytes() const { size_t n = 0; for (const auto& c : chunks) n += c.data.size(); return n; }

static EncodedPicture encodeOnce(const uint8_t* rgb, const PictureParams& pp, int chunkBytes, uint8_t pid) {
    EncodedPicture ep;
    ep.pp = pp; ep.pid = pid & 15;
    const int W = pp.width(), H = pp.height();
    const int nPl = pp.colour ? 3 : 1;
    // planes: Y, Cb, Cr (chroma half size, box filtered)
    std::vector<float> Y((size_t)W * H), Cb, Cr;
    for (int i = 0; i < W * H; i++) { const float r = rgb[3 * i], g = rgb[3 * i + 1], b = rgb[3 * i + 2]; Y[(size_t)i] = 0.299f * r + 0.587f * g + 0.114f * b; }
    const int cw = W / 2, ch = H / 2;
    if (pp.colour) {
        Cb.resize((size_t)cw * ch); Cr.resize((size_t)cw * ch);
        for (int y = 0; y < ch; y++) for (int x = 0; x < cw; x++) {
            float r = 0, g = 0, b = 0;
            for (int k = 0; k < 4; k++) { const uint8_t* p = rgb + 3 * ((2 * y + k / 2) * W + 2 * x + k % 2); r += p[0]; g += p[1]; b += p[2]; }
            r /= 4; g /= 4; b /= 4;
            Cb[(size_t)y * cw + x] = -0.168736f * r - 0.331264f * g + 0.5f * b;
            Cr[(size_t)y * cw + x] = 0.5f * r - 0.418688f * g - 0.081312f * b;
        }
    }
    std::vector<int16_t> q[3];
    for (int pl = 0; pl < nPl; pl++) {
        const PlaneGeom g = geom(pp, pl);
        const std::vector<float>& src = pl == 0 ? Y : pl == 1 ? Cb : Cr;
        const int sw = pl == 0 ? W : cw, sh = pl == 0 ? H : ch;
        q[pl].assign((size_t)g.bw * g.bh * 64, 0);
        for (int by = 0; by < g.bh; by++) for (int bx = 0; bx < g.bw; bx++) {
            float in[64], out[64];
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) in[y * 8 + x] = src[(size_t)std::min(by * 8 + y, sh - 1) * sw + std::min(bx * 8 + x, sw - 1)] - (pl == 0 ? 128.f : 0.f);
            fdct(in, out);
            int16_t* c = &q[pl][(size_t)(by * g.bw + bx) * 64];
            for (int z = 0; z < 64; z++) c[z] = (int16_t)std::lround(out[kZig[z]] / stepOf(pp.quality, pl > 0, kZig[z]));
        }
    }
    for (int oi = 0; oi < 6; oi++) {
        const int layer = kOrder[oi];
        if (!layerValid(pp, layer)) continue;
        const int nb = layerBlocks(pp, layer);
        int b0 = 0;
        while (b0 < nb) {
            BitW cur;
            int prev = 0, cnt = 0;
            while (b0 + cnt < nb && cnt < 127) {
                BitW rec; int p2 = prev;
                writeRecord(rec, layer, q, b0 + cnt, p2);
                if (cur.n + rec.n > (size_t)chunkBytes * 8) {
                    if (cnt > 0) break;
                    // a single block too large for a chunk: drop its highest coefficients until it fits
                    for (int z = kHi[layer] - 1; z >= kLo[layer] && rec.n > (size_t)chunkBytes * 8; z--) {
                        for (int pl = layer >= 4 ? 1 : 0; pl <= (layer >= 4 ? 2 : 0); pl++) q[pl][(size_t)(b0 + cnt) * 64 + (size_t)z] = 0;
                        rec = BitW(); p2 = prev;
                        writeRecord(rec, layer, q, b0 + cnt, p2);
                    }
                }
                cur.append(rec); prev = p2; cnt++;
            }
            Chunk c;
            c.pid = ep.pid; c.pp = pp; c.layer = (uint8_t)layer; c.start = (uint16_t)b0; c.count = (uint8_t)cnt; c.data = cur.b;
            ep.chunks.push_back(std::move(c));
            b0 += cnt;
        }
    }
    for (size_t i = 0; i < ep.chunks.size(); i++) { ep.chunks[i].idx = (uint8_t)i; ep.chunks[i].total = (uint8_t)std::min<size_t>(ep.chunks.size(), kMaxChunks); }
    if (ep.chunks.size() > (size_t)kMaxChunks) ep.chunks.resize((size_t)kMaxChunks);
    return ep;
}

EncodedPicture encodePicture(const uint8_t* rgb, PictureParams pp, int chunkBytes, uint8_t pid) {
    pp.w8 = std::clamp(pp.w8, 1, kMaxBlocks8); pp.h8 = std::clamp(pp.h8, 1, kMaxBlocks8); pp.quality = std::clamp(pp.quality, 0, 7);
    chunkBytes = std::max(24, chunkBytes);
    for (;;) {
        EncodedPicture ep = encodeOnce(rgb, pp, chunkBytes, pid);
        if (ep.chunks.size() <= (size_t)kMaxChunks || pp.quality == 0) return ep;
        pp.quality--;
    }
}

// ---- assembler
void PictureAssembler::reset() { *this = PictureAssembler(); }

bool PictureAssembler::add(const Chunk& c) {
    const PictureParams& pp = c.pp;
    if (pp.w8 < 1 || pp.w8 > kMaxBlocks8 || pp.h8 < 1 || pp.h8 > kMaxBlocks8 || c.total < 1 || c.idx >= c.total || !layerValid(pp, c.layer)) return false;
    const int nb = layerBlocks(pp, c.layer);
    if (c.count == 0 || c.start + c.count > nb) return false;
    if (pid_ != c.pid || !(pp_ == pp) || total_ != c.total) {
        reset();
        pid_ = c.pid; pp_ = pp; total_ = c.total;
        map_.assign((size_t)total_, 0);
        for (int pl = 0; pl < (pp.colour ? 3 : 1); pl++) {
            const PlaneGeom g = geom(pp, pl);
            pl_[pl].bw = g.bw; pl_[pl].bh = g.bh;
            pl_[pl].q.assign((size_t)g.bw * g.bh * 64, 0);
            pl_[pl].has.assign((size_t)g.bw * g.bh, 0);
        }
    }
    if (map_[c.idx]) return false;
    std::vector<int16_t> sandbox[3];
    std::vector<int16_t>* pls = sandbox;
    // decode into the planes through a scratch copy of only the touched blocks, so a damaged chunk changes nothing
    for (int pl = 0; pl < 3; pl++) sandbox[pl].assign((size_t)nb * 64 * 0 + (pl < (pp.colour ? 3 : 1) ? pl_[pl].q.size() : 0), 0);
    BitR r(c.data.data(), c.data.size());
    int prev = 0;
    for (int i = 0; i < c.count; i++) if (!readRecord(r, c.layer, pls, c.start + i, prev)) return false;
    for (int i = 0; i < c.count; i++) {
        const int blk = c.start + i;
        for (int pl = c.layer >= 4 ? 1 : 0; pl <= (c.layer >= 4 ? 2 : 0); pl++) {
            for (int z = kLo[c.layer]; z < kHi[c.layer]; z++) pl_[pl].q[(size_t)blk * 64 + (size_t)z] = sandbox[pl][(size_t)blk * 64 + (size_t)z];
            pl_[pl].has[(size_t)blk] |= (uint8_t)(1 << c.layer);
        }
    }
    map_[c.idx] = 1; have_++;
    return true;
}

std::vector<uint8_t> PictureAssembler::render() const {
    if (total_ <= 0) return {};
    const int W = pp_.width(), H = pp_.height();
    const int nPl = pp_.colour ? 3 : 1;
    std::vector<float> img[3];
    for (int pl = 0; pl < nPl; pl++) {
        const Plane& P = pl_[pl];
        const int dcBit = pl == 0 ? 0 : 4, acBit = pl == 0 ? 1 : 5;
        const int bw = P.bw, bh = P.bh, pw = bw * 8;
        // DC grid (block means), holes filled from the neighbours
        std::vector<float> dc((size_t)bw * bh, 0.f);
        std::vector<uint8_t> known((size_t)bw * bh, 0);
        bool anyDc = false;
        for (int i = 0; i < bw * bh; i++) if (P.has[(size_t)i] & (1 << dcBit)) { dc[(size_t)i] = P.q[(size_t)i * 64] * (float)stepOf(pp_.quality, pl > 0, 0) / 8.f; known[(size_t)i] = 1; anyDc = true; }
        if (anyDc) {
            for (int it = 0; it < bw + bh; it++) {
                bool hole = false;
                std::vector<float> nd = dc; std::vector<uint8_t> nk = known;
                for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) {
                    if (known[(size_t)by * bw + bx]) continue;
                    float s = 0; int n = 0;
                    for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
                        const int x = bx + dx, y = by + dy;
                        if (x < 0 || y < 0 || x >= bw || y >= bh || !known[(size_t)y * bw + x]) continue;
                        s += dc[(size_t)y * bw + x]; n++;
                    }
                    if (n) { nd[(size_t)by * bw + bx] = s / n; nk[(size_t)by * bw + bx] = 1; } else hole = true;
                }
                dc = nd; known = nk;
                if (!hole) break;
            }
        }
        const float base = pl == 0 ? 128.f : 0.f;
        std::vector<float>& out = img[pl];
        out.assign((size_t)pw * bh * 8, base);
        // smooth thumbnail: bilinear between block centres
        for (int y = 0; y < bh * 8; y++) for (int x = 0; x < pw; x++) {
            const float gx = std::clamp((x - 3.5f) / 8.f, 0.f, (float)(bw - 1)), gy = std::clamp((y - 3.5f) / 8.f, 0.f, (float)(bh - 1));
            const int x0 = (int)gx, y0 = (int)gy, x1 = std::min(x0 + 1, bw - 1), y1 = std::min(y0 + 1, bh - 1);
            const float fx = gx - x0, fy = gy - y0;
            const float v = (dc[(size_t)y0 * bw + x0] * (1 - fx) + dc[(size_t)y0 * bw + x1] * fx) * (1 - fy) + (dc[(size_t)y1 * bw + x0] * (1 - fx) + dc[(size_t)y1 * bw + x1] * fx) * fy;
            out[(size_t)y * pw + x] = base + v;
        }
        // blocks with detail: the exact inverse transform (the block mean is the DC, so the detail adds on a flat block)
        for (int by = 0; by < bh; by++) for (int bx = 0; bx < bw; bx++) {
            const size_t bi = (size_t)by * bw + bx;
            if (!(P.has[bi] & (1 << acBit))) continue;
            float co[64] = {0}, o[64];
            for (int z = 0; z < 64; z++) { const int v = P.q[bi * 64 + (size_t)z]; if (v) co[kZig[z]] = v * (float)stepOf(pp_.quality, pl > 0, kZig[z]); }
            co[0] = dc[bi] * 8.f;
            idct(co, o);
            for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) out[(size_t)(by * 8 + y) * pw + bx * 8 + x] = base + o[y * 8 + x];
        }
    }
    std::vector<uint8_t> rgb((size_t)W * H * 3);
    const int cpw = pp_.colour ? pl_[1].bw * 8 : 0, cph = pp_.colour ? pl_[1].bh * 8 : 0;
    auto samp = [&](const std::vector<float>& p, int x, int y) {
        const float fx = std::clamp((x + 0.5f) / 2.f - 0.5f, 0.f, (float)(cpw - 1)), fy = std::clamp((y + 0.5f) / 2.f - 0.5f, 0.f, (float)(cph - 1));
        const int x0 = (int)fx, y0 = (int)fy, x1 = std::min(x0 + 1, cpw - 1), y1 = std::min(y0 + 1, cph - 1);
        const float ax = fx - x0, ay = fy - y0;
        return (p[(size_t)y0 * cpw + x0] * (1 - ax) + p[(size_t)y0 * cpw + x1] * ax) * (1 - ay) + (p[(size_t)y1 * cpw + x0] * (1 - ax) + p[(size_t)y1 * cpw + x1] * ax) * ay;
    };
    const int ypw = pl_[0].bw * 8;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        const float Y = img[0][(size_t)y * ypw + x];
        float cb = 0, cr = 0;
        if (pp_.colour) { cb = samp(img[1], x, y); cr = samp(img[2], x, y); }
        const float r = Y + 1.402f * cr, g = Y - 0.344136f * cb - 0.714136f * cr, b = Y + 1.772f * cb;
        uint8_t* o = &rgb[(size_t)(y * W + x) * 3];
        o[0] = (uint8_t)std::clamp((int)std::lround(r), 0, 255); o[1] = (uint8_t)std::clamp((int)std::lround(g), 0, 255); o[2] = (uint8_t)std::clamp((int)std::lround(b), 0, 255);
    }
    return rgb;
}

}  // namespace dect2::kasa
