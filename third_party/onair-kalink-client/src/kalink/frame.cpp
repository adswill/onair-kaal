// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA Link frames (docs/KA-LINK.md section 2): u32 LE length of the rest, u8 kind, u32 LE channel, payload.
#include "dect2/kalink/kalink.h"
#include <cstring>

namespace dect2::kalink {

static void putU32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; i++) v.push_back(uint8_t(x >> (8 * i))); }
static uint32_t getU32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

std::vector<uint8_t> encodeFrame(uint8_t kind, uint32_t channel, const uint8_t* payload, size_t n) {
    if (n > size_t(kMaxFrameBytes) - 5) return {};
    std::vector<uint8_t> v;
    v.reserve(9 + n);
    putU32(v, uint32_t(5 + n));
    v.push_back(kind);
    putU32(v, channel);
    if (n) v.insert(v.end(), payload, payload + n);
    return v;
}

std::vector<uint8_t> encodeControl(const mcp::Json& msg, uint32_t channel) {
    std::string s = msg.dump();
    return encodeFrame(KindControl, channel, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

void FrameParser::feed(const uint8_t* p, size_t n) {
    if (failed_ || !n) return;
    if (pos_ > (1u << 20) && pos_ * 2 > buf_.size()) { buf_.erase(buf_.begin(), buf_.begin() + long(pos_)); pos_ = 0; }   // keep the buffer from growing without bound
    buf_.insert(buf_.end(), p, p + n);
}

bool FrameParser::next(Frame& out) {
    if (failed_) return false;
    size_t have = buf_.size() - pos_;
    if (have < 4) return false;
    uint32_t len = getU32(buf_.data() + pos_);
    if (len > kMaxFrameBytes || len < 5) { failed_ = true; return false; }   // too big, or too short to hold kind + channel
    if (have < 4 + size_t(len)) return false;
    const uint8_t* b = buf_.data() + pos_ + 4;
    out.kind = b[0];
    out.channel = getU32(b + 1);
    out.payload.assign(b + 5, b + len);
    pos_ += 4 + size_t(len);
    if (pos_ == buf_.size()) { buf_.clear(); pos_ = 0; }
    return true;
}

}  // namespace dect2::kalink
