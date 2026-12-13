// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "dect2/kaalhf/carousel.h"
#include <algorithm>
#include <cstring>

namespace dect2::kaalhf {

uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int b = 0; b < 8; b++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void put32(std::vector<uint8_t>& o, uint32_t v) { for (int s = 24; s >= 0; s -= 8) o.push_back((uint8_t)(v >> s)); }
static uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

std::vector<uint8_t> packItem(const Item& it) {
    std::vector<uint8_t> o;
    o.push_back((uint8_t)it.type);
    for (const std::string* s : {&it.callsign, &it.station, &it.name}) {
        const size_t n = std::min<size_t>(255, s->size());
        o.push_back((uint8_t)n);
        o.insert(o.end(), s->begin(), s->begin() + (long)n);
    }
    put32(o, (uint32_t)it.data.size());
    o.insert(o.end(), it.data.begin(), it.data.end());
    put32(o, crc32(o.data(), o.size()));
    o.resize((o.size() + kSymbolBytes - 1) / kSymbolBytes * kSymbolBytes);
    return o;
}

// The length of the packed item without its padding; 0: not an item.
static size_t packedSize(const std::vector<uint8_t>& b) {
    size_t at = 1;
    for (int i = 0; i < 3; i++) { if (at >= b.size()) return 0; at += 1 + (size_t)b[at]; }
    if (at + 4 > b.size()) return 0;
    const size_t n = get32(&b[at]);
    if (n > b.size() || at + 4 + n + 4 > b.size()) return 0;
    return at + 4 + n + 4;
}

bool unpackItem(const std::vector<uint8_t>& b, Item& out) {
    const size_t n = packedSize(b);
    if (n == 0 || b[0] > 1 || crc32(b.data(), n - 4) != get32(&b[n - 4])) return false;
    out.type = (Item::Type)b[0];
    size_t at = 1;
    for (std::string* s : {&out.callsign, &out.station, &out.name}) { s->assign(b.begin() + (long)at + 1, b.begin() + (long)at + 1 + b[at]); at += 1 + (size_t)b[at]; }
    out.data.assign(b.begin() + (long)at + 4, b.begin() + (long)n - 4);
    return true;
}

void symbolMix(uint16_t id, int K, int e, std::vector<uint64_t>& bits) {
    bits.assign((size_t)(K + 63) / 64, 0);
    if (e < K) { bits[(size_t)e / 64] = 1ull << (e % 64); return; }
    uint64_t s = (uint64_t)id << 32 | (uint64_t)(uint32_t)e << 16 ^ (uint64_t)K;
    uint64_t any = 0;
    for (size_t i = 0; i < bits.size(); i++) {   // splitmix64
        uint64_t z = (s += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        bits[i] = z ^ (z >> 31);
    }
    if (K % 64) bits.back() &= (1ull << (K % 64)) - 1;
    for (uint64_t v : bits) any |= v;
    if (!any) bits[0] = 1;
}

int symbolsPerFrame(Speed s) { return (framePayloadBytes(s) - kPacketHeader - 1) / kSymbolBytes; }

double frameSeconds(Speed s) {
    // net bit/s of a long burst (kaalhf.h) counts the payload without the modem's frame header and CRC
    static const double kNet[4] = {71, 364, 2277, 3654};
    return framePayloadBytes(s) * 8 / kNet[(int)s];
}

int burstFrames(Speed s) {
    static const int kFrames[4] = {4, 16, 20, 22};
    return kFrames[(int)s];
}

// ---------------------------------------------------------------- sender
void Carousel::set(const std::vector<Item>& items) {
    std::vector<One> n;
    for (const Item& it : items) {
        One o;
        o.bytes = packItem(it);
        if (o.bytes.size() > kMaxItemBytes) continue;
        o.K = (int)(o.bytes.size() / kSymbolBytes);
        const size_t len = packedSize(o.bytes);
        o.id = (uint16_t)get32(&o.bytes[len - 4]);
        for (const One& old : items_) if (old.id == o.id && old.bytes == o.bytes) o.next = old.next;
        n.push_back(std::move(o));
    }
    items_.swap(n);
}

std::vector<uint8_t> Carousel::packet(One& o, Speed s) {
    const int first = (int)(o.next & 0xffff);
    // numbers run 0 .. 65535 and start over; a packet never straddles the end
    const int n = std::min(symbolsPerFrame(s), 65536 - first);
    std::vector<uint8_t> p = {0x10, (uint8_t)(o.id >> 8), (uint8_t)o.id, (uint8_t)(o.K >> 8), (uint8_t)o.K, (uint8_t)(first >> 8), (uint8_t)first};
    std::vector<uint64_t> mix;
    for (int j = 0; j < n; j++) {
        uint8_t sym[kSymbolBytes] = {};
        symbolMix(o.id, o.K, first + j, mix);
        for (int k = 0; k < o.K; k++)
            if (mix[(size_t)k / 64] >> (k % 64) & 1)
                for (int i = 0; i < kSymbolBytes; i++) sym[i] ^= o.bytes[(size_t)(k * kSymbolBytes + i)];
        p.insert(p.end(), sym, sym + kSymbolBytes);
    }
    o.next += (uint64_t)n;
    return p;
}

std::vector<uint8_t> Carousel::burst(Speed s, int frames) {
    std::vector<uint8_t> out;
    if (items_.empty()) return out;
    const size_t pay = (size_t)framePayloadBytes(s);
    for (int f = 0; f < frames; f++, frame_++) {
        size_t i = 0;
        if (items_.size() > 1 && items_[0].next >= (uint64_t)items_[0].K + 2 && frame_ % 4 != 0) i = 1 + frame_ % (items_.size() - 1);
        out.resize((size_t)f * pay);
        const std::vector<uint8_t> p = packet(items_[i], s);
        out.insert(out.end(), p.begin(), p.end());
    }
    return out;
}

// ---------------------------------------------------------------- receiver
// Gaussian elimination as the symbols come: a new one is reduced by the rows held, and kept as the row of its first piece left.
struct Collector::Work {
    uint16_t id = 0;
    int K = 0, have = 0;
    bool done = false;
    uint64_t lastSeen = 0;
    struct Row { std::vector<uint64_t> mix; uint8_t sym[kSymbolBytes]; };
    std::vector<std::unique_ptr<Row>> row;

    void add(int e, const uint8_t* sym) {
        auto r = std::make_unique<Row>();
        symbolMix(id, K, e, r->mix);
        std::memcpy(r->sym, sym, kSymbolBytes);
        for (size_t w = 0; w < r->mix.size(); w++)
            while (r->mix[w]) {
                int b = 0;
                while (!(r->mix[w] >> b & 1)) b++;
                const size_t k = w * 64 + (size_t)b;
                if (!row[k]) { row[k] = std::move(r); have++; return; }
                const Row& h = *row[k];
                for (size_t i = w; i < r->mix.size(); i++) r->mix[i] ^= h.mix[i];
                for (int i = 0; i < kSymbolBytes; i++) r->sym[i] ^= h.sym[i];
            }
    }
    std::vector<uint8_t> solve() {   // back substitution, last piece first: every later piece is known by then
        std::vector<uint8_t> o((size_t)K * kSymbolBytes);
        for (int k = K - 1; k >= 0; k--) {
            uint8_t* d = &o[(size_t)k * kSymbolBytes];
            std::memcpy(d, row[(size_t)k]->sym, kSymbolBytes);
            for (int j = k + 1; j < K; j++)
                if (row[(size_t)k]->mix[(size_t)j / 64] >> (j % 64) & 1)
                    for (int i = 0; i < kSymbolBytes; i++) d[i] ^= o[(size_t)(j * kSymbolBytes + i)];
        }
        return o;
    }
    void reset() { row.clear(); row.resize((size_t)K); have = 0; }
};

Collector::Collector() = default;
Collector::~Collector() = default;
void Collector::clear() { work_.clear(); }

bool Collector::add(const std::vector<uint8_t>& p, std::shared_ptr<const Item>& done) {
    done.reset();
    if (p.size() < (size_t)(kPacketHeader + kSymbolBytes) || p[0] != 0x10) return false;
    const uint16_t id = (uint16_t)(p[1] << 8 | p[2]);
    const int K = p[3] << 8 | p[4], first = p[5] << 8 | p[6];
    if (K < 1 || (size_t)K * kSymbolBytes > kMaxItemBytes) return false;
    count_++;
    auto it = std::find_if(work_.begin(), work_.end(), [&](const std::unique_ptr<Work>& w) { return w->id == id && w->K == K; });
    if (it == work_.end()) {
        auto w = std::make_unique<Work>();
        w->id = id; w->K = K; w->reset();
        work_.insert(work_.begin(), std::move(w));
    } else {
        std::rotate(work_.begin(), it, it + 1);
    }
    if (work_.size() > kKeep) work_.pop_back();
    Work& w = *work_.front();
    w.lastSeen = count_;
    if (w.done) return true;
    const int n = (int)((p.size() - kPacketHeader) / kSymbolBytes);
    for (int j = 0; j < n && w.have < K && first + j < 65536; j++) w.add(first + j, &p[(size_t)(kPacketHeader + j * kSymbolBytes)]);
    if (w.have < K) return true;
    auto item = std::make_shared<Item>();
    if (unpackItem(w.solve(), *item)) {
        w.done = true;
        w.row.clear();
        done = item;
    } else {
        w.reset();   // a wrong packet got in: start over
    }
    return true;
}

std::vector<Collector::Progress> Collector::progress() const {
    std::vector<Progress> o;
    for (const auto& w : work_) o.push_back({w->id, w->done ? w->K : w->have, w->K, w->done, w->lastSeen});
    return o;
}

}  // namespace dect2::kaalhf
