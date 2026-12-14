// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/m2.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace dect2::kaalm {

namespace {
constexpr uint32_t kM2Seed = 0x4b414d32u;   // "KAM2": pilots and outer preamble carriers. Part of the signal format.

// The strong family's 16 kbit/s row with the carriers of M2 and the code of one part.
BroadcastProfile part(const M2Profile& m, const LevelSpec& code) {
    BroadcastProfile p = profileWithFamily(widthProfileId(1, 3, SignalVariant::Strong), CodeFamily::Strong);
    p.name = m.name;
    p.levels[0] = code;
    p.shaped64 = code.axisBits == 3;
    p.numCarriers = m.numCarriers;
    p.firstCarrier = m.firstCarrier;
    p.sampleRate = variantSampleRate(m.numCarriers);
    p.preambleWord = m.preambleWord;
    return p;
}
}  // namespace

OfdmConfig m2OfdmConfig(const M2Profile& m) {
    OfdmConfig c = ofdmConfigFor(part(m, m.full));
    c.seed = kM2Seed;
    c.robustCells = m.backupCells;
    return c;
}

M2Format::M2Format(const M2Profile& p)
    : p_(p), layout_(m2OfdmConfig(p)), full_(part(p, p.full), layout_, false), backup_(part(p, p.backup), layout_, true) {
    if (p.spread < 1 || p.spread > kM2MaxSpread) throw std::invalid_argument("kaalm: spread");
    delay_.assign(layout_.bitsPerFrame(), (uint8_t)(p.spread - 1));   // the backup
    // Full part: inside every code column of every codeword the bits are shuffled and take the delays in turn. A column sits on one label bit position.
    const LevelPlan& lp = full_.levels()[0];
    std::vector<uint8_t> coded(lp.bitsAvail, 0);   // by code bit; the filler bits are not spread
    std::vector<uint32_t> o((size_t)lp.Z);
    uint64_t x = 0x4B414D3253505244ull;   // xorshift stream, fixed
    for (int c = 0; c < lp.codewords; c++)
        for (int k = 0; k < 24; k++) {
            std::iota(o.begin(), o.end(), 0u);
            for (int i = lp.Z - 1; i > 0; i--) {
                x ^= x << 13; x ^= x >> 7; x ^= x << 17;
                std::swap(o[(size_t)i], o[(size_t)((x >> 20) % (uint64_t)(i + 1))]);
            }
            for (int i = 0; i < lp.Z; i++) coded[(size_t)c * lp.n + (size_t)k * lp.Z + o[(size_t)i]] = (uint8_t)((i + k + c) % p.spread);
        }
    full_.placeLevel(0, coded, delay_);
}

std::vector<uint8_t> M2Sender::next(const std::vector<uint8_t>& full, const std::vector<uint8_t>& backup) {
    const size_t S = (size_t)f_.profile().spread, bits = f_.layout().bitsPerFrame();
    auto code = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
        std::vector<uint8_t> r(bits);
        f_.full().encode({a}, r);
        f_.backup().encode({b}, r);
        return r;
    };
    if (pieces_.empty()) pieces_.assign(S, code({}, {}));
    pieces_.pop_back();
    pieces_.push_front(code(full, backup));
    std::vector<uint8_t> out(bits);
    for (size_t i = 0; i < bits; i++) out[i] = pieces_[f_.delays()[i]][i];
    return out;
}

M2Piece M2Decoder::push(const std::vector<float>& frameLlr) {
    const size_t S = (size_t)f_.profile().spread, bits = f_.layout().bitsPerFrame();
    if (!frameLlr.empty() && frameLlr.size() != bits) throw std::invalid_argument("kaalm: soft bits of another signal");
    heard_.push_front(frameLlr);
    if (heard_.size() > S) heard_.pop_back();
    // Digital silence has no soft bits (0 / 0). A frame without any is a missing one: to the code, nothing but zeros is a valid codeword.
    bool any = false;
    for (float& v : heard_.front()) {
        if (!std::isfinite(v)) v = 0.f;
        any = any || v != 0.f;
    }
    if (!any) heard_.front().clear();

    M2Piece r;
    r.index = frames_++ - (int64_t)(S - 1);
    for (const auto& h : heard_) r.framesHeard += !h.empty();
    const int kb = f_.full().levels()[0].kb;
    if (r.framesHeard * 24 >= kb * (int)S) {   // with a smaller part than the code's rate there is nothing to decode
        std::vector<float> llr(bits, 0.f);
        for (size_t i = 0; i < bits; i++) {
            const size_t ago = S - 1 - f_.delays()[i];
            if (ago < heard_.size() && !heard_[ago].empty()) llr[i] = heard_[ago][i];
        }
        auto d = f_.full().decodeLevel(0, f_.full().levelLlrFromFrame(0, llr));
        r.fullOk = d.allOk();
        r.full = std::move(d.infoBytes);
    }
    if (any) {
        auto d = f_.backup().decodeLevel(0, f_.backup().levelLlrFromFrame(0, heard_.front()));
        r.backupOk = d.allOk();
        r.backup = std::move(d.infoBytes);
    }
    return r;
}

}  // namespace dect2::kaalm
