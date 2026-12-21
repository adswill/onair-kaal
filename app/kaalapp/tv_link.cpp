// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "tv_link.h"
#include <algorithm>
#include <cmath>

namespace kaalapp {

void fitPicture(const uint8_t* bgra, int sw, int sh, long stride, int rot, int w, int h, uint8_t* yuv) {
    const bool turned = rot == 90 || rot == 270;
    const int dw = turned ? sh : sw, dh = turned ? sw : sh;   // as seen
    std::vector<float> rgb((size_t)w * h * 3, 0.f);           // black bars
    if (bgra && dw > 0 && dh > 0) {
        const double sc = std::min((double)w / dw, (double)h / dh);
        const int pw = std::max(2, std::min(w, (int)std::lround(dw * sc))) & ~1, ph = std::max(2, std::min(h, (int)std::lround(dh * sc))) & ~1;
        const int x0 = ((w - pw) / 2) & ~1, y0 = ((h - ph) / 2) & ~1;
        const double sx = (double)dw / pw, sy = (double)dh / ph;   // seen pixels per output pixel
        const int tx = std::clamp((int)std::ceil(sx - 1e-9), 1, 3), ty = std::clamp((int)std::ceil(sy - 1e-9), 1, 3);   // samples across each
        const float inv = 1.f / (float)(tx * ty);
        for (int y = 0; y < ph; y++)
            for (int x = 0; x < pw; x++) {
                float r = 0, g = 0, b = 0;
                for (int j = 0; j < ty; j++)
                    for (int i = 0; i < tx; i++) {
                        const int X = std::min(dw - 1, (int)((x + (i + 0.5) / tx) * sx)), Y = std::min(dh - 1, (int)((y + (j + 0.5) / ty) * sy));
                        int px, py;   // in the picture as stored
                        switch (rot) {
                            case 90: px = Y; py = sh - 1 - X; break;
                            case 180: px = sw - 1 - X; py = sh - 1 - Y; break;
                            case 270: px = sw - 1 - Y; py = X; break;
                            default: px = X; py = Y;
                        }
                        const uint8_t* q = bgra + (long)py * stride + (long)px * 4;
                        b += q[0]; g += q[1]; r += q[2];
                    }
                float* o = &rgb[((size_t)(y0 + y) * w + (size_t)(x0 + x)) * 3];
                o[0] = r * inv; o[1] = g * inv; o[2] = b * inv;
            }
    }
    auto byte = [](float v) { return (uint8_t)std::clamp((int)std::lround(v), 0, 255); };
    for (size_t i = 0; i < (size_t)w * h; i++) yuv[i] = byte(0.2126f * rgb[3 * i] + 0.7152f * rgb[3 * i + 1] + 0.0722f * rgb[3 * i + 2]);
    const int cw = w / 2, ch = h / 2;
    uint8_t* u = yuv + (size_t)w * h;
    uint8_t* v = u + (size_t)cw * ch;
    for (int y = 0; y < ch; y++)
        for (int x = 0; x < cw; x++) {
            float r = 0, g = 0, b = 0;
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++) { const float* p = &rgb[((size_t)(2 * y + j) * w + (size_t)(2 * x + i)) * 3]; r += p[0]; g += p[1]; b += p[2]; }
            r *= 0.25f; g *= 0.25f; b *= 0.25f;
            const float Y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            u[(size_t)y * cw + x] = byte((b - Y) / 1.8556f + 128.f);
            v[(size_t)y * cw + x] = byte((r - Y) / 1.5748f + 128.f);
        }
}

void yuvToNv12(const uint8_t* yuv, int w, int h, std::vector<uint8_t>& nv12) {
    const size_t ys = (size_t)w * h, cs = ys / 4;
    nv12.resize(ys + 2 * cs);
    std::copy(yuv, yuv + ys, nv12.begin());
    for (size_t i = 0; i < cs; i++) { nv12[ys + 2 * i] = yuv[ys + i]; nv12[ys + 2 * i + 1] = yuv[ys + cs + i]; }
}

void TvDataCutter::add(const std::vector<uint8_t>& packet) {
    const size_t kRoom = room_;
    size_t o = 0;
    do {
        const size_t n = std::min(kRoom, packet.size() - o);
        std::vector<uint8_t> b{count_++, (uint8_t)((o == 0 ? 1 : 0) | (o + n >= packet.size() ? 2 : 0))};
        b.insert(b.end(), packet.begin() + (long)o, packet.begin() + (long)(o + n));
        blocks_.push_back(std::move(b));
        o += n;
    } while (o < packet.size());
}
std::vector<uint8_t> TvDataCutter::next() {
    if (blocks_.empty()) return {};
    std::vector<uint8_t> b = std::move(blocks_.front());
    blocks_.pop_front();
    return b;
}

bool TvDataJoiner::take(const std::vector<uint8_t>& block, std::vector<uint8_t>& packet) {
    if (block.size() < 2) return false;
    const bool follows = last_ >= 0 && (uint8_t)(last_ + 1) == block[0];
    last_ = block[0];
    if (block[1] & 1) { buf_.assign(block.begin() + 2, block.end()); open_ = true; }
    else if (open_ && follows) buf_.insert(buf_.end(), block.begin() + 2, block.end());
    else { open_ = false; return false; }
    if (!(block[1] & 2)) return false;
    open_ = false;
    packet = buf_;
    return true;
}

void TvFrames::push(const std::vector<uint8_t>& yuv, kaan::TvShape s, Clock::time_point now, int profile) {
    std::lock_guard<std::mutex> l(mx_);
    if (next_ < now - std::chrono::milliseconds(300) || (q_.empty() && next_ < now)) next_ = now + std::chrono::milliseconds(150);   // the first, or after a gap
    q_.push_back({yuv, s, next_, profile});
    next_ += std::chrono::milliseconds(50);
    while (q_.size() > 16) q_.pop_front();   // the window stopped asking: keep the newest
}
bool TvFrames::current(std::vector<uint8_t>& yuv, kaan::TvShape& s, uint64_t& seq, Clock::time_point now) {
    std::lock_guard<std::mutex> l(mx_);
    while (!q_.empty() && q_.front().due <= now) { shown_ = std::move(q_.front().yuv); shownShape_ = q_.front().s; shownProfile_ = q_.front().profile; q_.pop_front(); seq_++; }
    if (shown_.empty() || seq == seq_) return false;
    yuv = shown_;
    s = shownShape_;
    seq = seq_;
    return true;
}
void TvFrames::clear() {
    std::lock_guard<std::mutex> l(mx_);
    q_.clear(); shown_.clear(); next_ = {}; seq_++;
}

}  // namespace kaalapp
