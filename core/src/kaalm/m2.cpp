// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/framing.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace dect2::kaalm {

namespace {
// The strong family's 16 kbit/s row with the carriers of M2 and the code of one part.
BroadcastProfile part(const M2Profile& m, const LevelSpec& code) {
    BroadcastProfile p = profileWithFamily(widthProfileId(1, shareRateIndex(m.kbps), SignalVariant::Strong), CodeFamily::Strong);
    p.name = m.name;
    p.levels[0] = code;
    p.shaped64 = code.axisBits == 3;
    p.numCarriers = m.numCarriers;
    p.firstCarrier = m.firstCarrier;
    p.sampleRate = variantSampleRate(m.numCarriers);
    p.preambleWord = m.preambleWord;
    return p;
}
// A frame's soft bits with those that are no numbers as 0. Empty when there are none: digital silence (0 / 0) is a missing frame, as to the code nothing but
// zeros is a valid codeword.
std::vector<float> usable(const std::vector<float>& llr, size_t bits) {
    if (!llr.empty() && llr.size() != bits) throw std::invalid_argument("kaalm: soft bits of another signal");
    std::vector<float> v = llr;
    bool any = false;
    for (float& x : v) {
        if (!std::isfinite(x)) x = 0.f;
        any = any || x != 0.f;
    }
    if (!any) v.clear();
    return v;
}
}  // namespace

const std::vector<M2Profile>& m2Profiles() {
    static const std::vector<M2Profile> all = [] {
        std::vector<M2Profile> v(4);
        auto set = [&](size_t i, const char* name, int kbps, ProtectionLevel level, int word, int carriers, LevelSpec full, LevelSpec backup, int backupCells, double fullDb, double backupDb) {
            M2Profile& p = v[i];
            p.name = name; p.kbps = kbps; p.level = level; p.preambleWord = word; p.numCarriers = carriers;
            p.full = full; p.backup = backup; p.backupCells = backupCells; p.fullNeedDb = fullDb; p.backupNeedDb = backupDb;
        };
        // part of the signal format, but for the last two
        set(1, "16 kbit/s, medium signal, with backup", 16, ProtectionLevel::MediumBackup, 5, 390, {2, 18}, {1, 14}, 2928, 11.0, 2.5);
        set(2, "16 kbit/s, weak signal, with backup", 16, ProtectionLevel::WeakBackup, 6, 549, {2, 12}, {1, 12}, 3408, 7.0, 1.5);
        set(3, "32 kbit/s, strong signal, with backup", 32, ProtectionLevel::StrongBackup, 4, 441, {3, 18}, {2, 12}, 1704, 16.0, 7.0);
        return v;
    }();
    return all;
}

const M2Profile& m2ProfileOf(const BroadcastProfile& p) {
    for (const M2Profile& m : m2Profiles()) if (m.kbps == p.netKbps && m.level == p.level) return m;
    throw std::invalid_argument("kaalm: not a signal with a backup");
}

BroadcastProfile m2BroadcastProfile(const M2Profile& m) {
    BroadcastProfile p = part(m, m.full);
    p.level = m.level;
    p.baseThresholdDb = p.fullThresholdDb = p.fadingDb = 0;   // those of another row
    return p;
}

OfdmConfig m2OfdmConfig(const M2Profile& m) {
    OfdmConfig c = ofdmConfigFor(part(m, m.full));
    c.seed = m.seed();
    c.robustCells = m.backupCells;
    c.robustBits = 2 * m.backup.axisBits;
    return c;
}

M2Format::M2Format(const M2Profile& p)
    : p_(p), layout_(m2OfdmConfig(p)), full_(part(p, p.full), layout_, false, {{p.pictureAt(0), SIZE_MAX}}),   // the records and the zeros after them
      backup_(part(p, p.backup), layout_, true, {{0, kControlBytes}}) {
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

static uint16_t pieceCrc(const uint8_t* d, size_t n, size_t at) { return crc16(d + at + 2, n - at - 2, crc16(d, at)); }
static void putCrc(uint8_t* d, size_t at, uint16_t v) { d[at] = (uint8_t)(v >> 8); d[at + 1] = (uint8_t)v; }

void sealPiece(uint8_t* d, size_t n, size_t at) { putCrc(d, at, pieceCrc(d, n, at)); }

bool openPiece(uint8_t* d, size_t n, size_t at) {
    if (pieceCrc(d, n, at) != (uint16_t)(d[at] << 8 | d[at + 1])) return false;
    putCrc(d, at, crc16(d, at));
    return true;
}

void sealM2Backup(uint8_t* d) { sealPiece(d, kM2BackupBytes, kControlBytes - 2); }

bool openM2Backup(uint8_t* d) {
    if (std::all_of(d, d + kM2BackupBytes, [](uint8_t b) { return b == 0; })) return true;
    return openPiece(d, kM2BackupBytes, kControlBytes - 2);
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

void M2Sender::setState(const State& s) {
    if (!s.empty() && (s.size() != (size_t)f_.profile().spread || s.front().size() != f_.layout().bitsPerFrame())) throw std::invalid_argument("kaalm: pieces of another signal");
    pieces_ = s;
}

MultilevelMapper::LevelDecode M2Decoder::decode(const MultilevelMapper& m, bool backup, const std::vector<float>& frameLlr) const {
    const std::vector<float> llr = m.levelLlrFromFrame(0, frameLlr);
    auto d = m.decodeLevel(0, llr);
    if (again_) again_(m, backup, llr, d);
    return d;
}

M2Piece M2Decoder::backupOf(const std::vector<float>& frameLlr) const {
    M2Piece r;
    const std::vector<float> llr = usable(frameLlr, f_.layout().bitsPerFrame());
    if (llr.empty()) return r;
    auto d = decode(f_.backup(), true, llr);
    r.backupOk = d.allOk();
    r.backup = std::move(d.infoBytes);
    r.backup.resize(kM2BackupBytes);   // the code may hold a byte more
    return r;
}

M2Piece M2Decoder::push(const std::vector<float>& frameLlr, const M2Piece* backup) {
    const size_t S = (size_t)f_.profile().spread, bits = f_.layout().bitsPerFrame();
    M2Piece r = backup ? *backup : backupOf(frameLlr);
    heard_.push_front(usable(frameLlr, bits));
    if (heard_.size() > S) heard_.pop_back();
    r.index = frames_++ - (int64_t)(S - 1);
    for (const auto& h : heard_) r.framesHeard += !h.empty();
    const int kb = f_.full().levels()[0].kb;
    if (r.framesHeard * 24 >= kb * (int)S) {   // with a smaller part than the code's rate there is nothing to decode
        std::vector<float> llr(bits, 0.f);
        for (size_t i = 0; i < bits; i++) {
            const size_t ago = S - 1 - f_.delays()[i];
            if (ago < heard_.size() && !heard_[ago].empty()) llr[i] = heard_[ago][i];
        }
        auto d = decode(f_.full(), false, llr);
        r.fullOk = d.allOk();
        r.full = std::move(d.infoBytes);
    }
    return r;
}

}  // namespace dect2::kaalm
