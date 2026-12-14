// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/known.h"
#include "dect2/kaalm/m2.h"
#include <algorithm>
#include <cmath>
#include <tuple>

namespace dect2::kaalm {
namespace {
constexpr float kSure = 1000.f;        // soft bit of a known bit
constexpr size_t kCounters = 7, kFixed2 = 15, kMeta = 45, kRate = 81, kCheck = 84;   // the control block's parts (ControlBlock::pack)
constexpr size_t kWorthIt = 32;        // known bytes below which another decode gains nothing
// How much the soft bits must speak for a part, in standard deviations of what any other content gives.
constexpr float kManyCandidates = 6.f, kOneCandidate = 4.f, kCounterBytes = 1.5f;

uint32_t get32(const uint8_t* d) { return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]; }
void put32(uint8_t* d, uint32_t v) { for (int i = 0; i < 4; i++) d[i] = (uint8_t)(v >> (24 - 8 * i)); }

// The soft bits of a stretch of bytes; those of code blocks that decoded are certain.
struct Soft {
    std::vector<float> s;         // positive = bit 0
    std::vector<uint8_t> value, sure;   // per byte: the bits that are certain
    float norm = 0;
    Soft(const MultilevelMapper& m, const std::vector<float>& llr, const MultilevelMapper::LevelDecode& d, size_t from, size_t bytes) : s(bytes * 8, 0.f), value(bytes, 0), sure(bytes, 0) {
        const size_t n = (size_t)m.levels()[0].n;
        double e = 0;
        for (size_t i = 0; i < bytes * 8; i++) {
            const size_t at = m.codedPosition(0, from * 8 + i);
            const uint8_t bit = (uint8_t)(0x80 >> (i & 7));
            if (d.wordOk[at / n]) { sure[i >> 3] |= bit; if (d.hardBits[at]) value[i >> 3] |= bit; continue; }
            s[i] = llr[at];
            e += (double)s[i] * s[i];
        }
        norm = (float)std::sqrt(e);
    }
    // How much speaks for these bytes, in standard deviations; below 0 when a decoded block says otherwise.
    float score(const uint8_t* c) const {
        for (size_t b = 0; b < sure.size(); b++) if ((c[b] ^ value[b]) & sure[b]) return -1.f;
        if (norm <= 0) return 0.f;
        float sum = 0;
        for (size_t b = 0; b < sure.size(); b++)
            for (int i = 0; i < 8; i++) sum += (c[b] >> (7 - i)) & 1 ? -s[b * 8 + (size_t)i] : s[b * 8 + (size_t)i];
        return sum / norm;
    }
};
template <size_t N> void keep(std::vector<std::array<uint8_t, N>>& v, size_t& oldest, size_t most, const uint8_t* d) {
    std::array<uint8_t, N> a;
    std::copy_n(d, N, a.begin());
    if (std::find(v.begin(), v.end(), a) != v.end()) return;
    if (v.size() < most) { v.push_back(a); return; }
    v[oldest] = a;
    oldest = (oldest + 1) % most;
}
bool emptyRecord(const uint8_t* r) { return std::all_of(r, r + kPictureRecordBytes, [](uint8_t b) { return b == 0xFF; }); }
}  // namespace

void KnownBits::control(int slot, const uint8_t* block, double at) {
    Slot& s = slots_[slot];
    std::copy_n(block, kControlBytes, s.last.begin());
    s.at = at;
    keep(s.chunks, s.oldestChunk, kMaxChunks, block + kMeta);
}

void KnownBits::picture(const uint8_t* record) {
    PictureRecord r;
    if (parsePictureRecord(record, r)) keep(records_, oldestRecord_, kMaxRecords, record);
}

KnownBits::Guess KnownBits::guess(const MultilevelMapper& m, const std::vector<float>& llr, const Places& w, int slot, double at, const MultilevelMapper::LevelDecode& d, bool everything) const {
    Guess g;
    g.value.assign(m.levels()[0].infoBytes, 0);
    g.mask.assign(g.value.size(), 0);
    const auto set = [&](size_t from, const uint8_t* v, size_t n) { std::copy_n(v, n, g.value.begin() + (long)from); std::fill_n(g.mask.begin() + (long)from, n, (uint8_t)0xFF); };
    if (const auto it = slots_.find(slot); w.control && it != slots_.end()) {
        const Slot& s = it->second;
        std::array<uint8_t, kControlBytes> c = s.last;
        const auto speaksFor = [&](size_t from, size_t to, float need) { return Soft(m, llr, d, from, to - from).score(&c[from]) >= need; };
        bool all = true;
        for (const auto& [from, to, need] : {std::tuple{(size_t)0, kCounters, kCounterBytes}, {kFixed2, kMeta, kOneCandidate}, {kRate, kCheck, 0.f}})
            if (speaksFor(from, to, need)) set(from, &c[from], to - from); else all = false;
        if (everything) {
            const uint32_t before = get32(&c[kCounters]), sf = before + (uint32_t)std::llround(at - s.at);
            const auto clock = [&](uint32_t n) { return (int64_t)std::floor(((double)n + lead_) * seconds_); };
            put32(&c[kCounters], sf);
            put32(&c[kCounters + 4], get32(&c[kCounters + 4]) + (uint32_t)(clock(sf) - clock(before)));
            if (speaksFor(kCounters, kFixed2, kCounterBytes)) set(kCounters, &c[kCounters], kFixed2 - kCounters); else all = false;
            const Soft soft(m, llr, d, kMeta, kChunk);
            const Chunk* best = nullptr;
            float most = kManyCandidates;
            for (const Chunk& k : s.chunks) if (const float v = soft.score(k.data()); v >= most) { most = v; best = &k; }
            if (best) { std::copy(best->begin(), best->end(), c.begin() + kMeta); set(kMeta, best->data(), kChunk); } else all = false;
        }
    }
    static const Record none = [] { Record r; r.fill(0xFF); return r; }();
    for (const size_t o : w.pictures) {
        const Soft soft(m, llr, d, o, kPictureRecordBytes);
        const Record* best = nullptr;
        float most = kManyCandidates;
        if (const float v = soft.score(none.data()); v >= most) { most = v; best = &none; }
        for (const Record& r : records_) if (const float v = soft.score(r.data()); v >= most) { most = v; best = &r; }
        if (best) set(o, best->data(), best->size());
    }
    if (w.zerosTo > w.zerosFrom) { const std::vector<uint8_t> zero(w.zerosTo - w.zerosFrom, 0); set(w.zerosFrom, zero.data(), zero.size()); }
    return g;
}

bool KnownBits::open(const Places& w, std::vector<uint8_t>& b) {
    if (!w.sealAt || (w.zeros && std::all_of(b.begin(), b.end(), [](uint8_t v) { return v == 0; }))) return true;
    const size_t n = w.bytes ? std::min(w.bytes, b.size()) : b.size();
    if (std::any_of(b.begin() + (long)n, b.end(), [](uint8_t v) { return v != 0; }) || !openPiece(b.data(), n, w.sealAt)) return false;
    if (!w.control) b[w.sealAt] = b[w.sealAt + 1] = 0;   // spare bytes
    return true;
}

bool KnownBits::decode(const MultilevelMapper& m, const std::vector<float>& llr, const Places& w, int slot, double at, MultilevelMapper::LevelDecode& d) const {
    MultilevelMapper::LevelDecode r = d;
    std::vector<uint8_t> tried;
    for (int t = 0; t < kMaxGuesses && !r.allOk(); t++) {
        const Guess g = guess(m, llr, w, slot, at, r, t == 0);
        if ((size_t)std::count(g.mask.begin(), g.mask.end(), 0xFF) < kWorthIt || g.mask == tried) continue;
        tried = g.mask;
        std::vector<float> l = llr;
        for (size_t i = 0; i < g.mask.size() * 8; i++)
            if ((g.mask[i >> 3] >> (7 - (i & 7))) & 1) l[m.codedPosition(0, i)] = (g.value[i >> 3] >> (7 - (i & 7))) & 1 ? -kSure : kSure;
        m.decodeFailed(0, l, r);
    }
    if (!r.allOk()) return false;
    ControlBlock cb;
    std::vector<uint8_t> head = r.infoBytes;
    if (!open(w, head)) return false;
    if (w.control && !ControlBlock::unpack(head.data(), cb)) return false;
    PictureRecord pr;
    for (const size_t o : w.pictures) if (!emptyRecord(&head[o]) && !parsePictureRecord(&head[o], pr)) return false;
    for (size_t i = w.zerosFrom; i < w.zerosTo; i++) if (head[i]) return false;
    d = std::move(r);
    d.infoBytes = std::move(head);
    return true;
}

}  // namespace dect2::kaalm
