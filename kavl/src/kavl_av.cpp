// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL audio/video layer (kavl/include/kavl/kavl_av.h).
#include "kavl/kavl_av.h"
#include "kavl/kavl_fec.h"
#include <algorithm>

namespace kavl::av {

namespace {
// Header read: 1 = whole header at h (hdr bytes, data length len), 0 = more bytes needed, -1 = not a header.
int readHeader(const uint8_t* h, size_t avail, size_t& hdr, size_t& len, bool& full) {
    if (avail < 3) return 0;
    full = (h[2] & kFlagFullPts) != 0;
    size_t at = 3 + (full ? 4 : 2);
    len = 0;
    for (int i = 0; i < 4; i++) {
        if (at >= avail) return 0;
        const uint8_t v = h[at++];
        len |= static_cast<size_t>(v & 0x7F) << (7 * i);
        if (!(v & 0x80)) break;
        if (i == 3) return -1;
    }
    hdr = at;
    return len > kMaxPacket ? -1 : 1;
}
}  // namespace

bool fullPts(uint8_t type) { return type != kVideo && type != kAudio; }

std::vector<uint8_t> serialize(const Packet& p) {
    std::vector<uint8_t> b;
    const size_t n = std::min(p.data.size(), kMaxPacket);
    const bool full = fullPts(p.type);
    b.reserve(n + kOverhead);
    b.push_back(p.type);
    b.push_back(p.stream);
    b.push_back(static_cast<uint8_t>((p.key ? kFlagKey : 0) | (full ? kFlagFullPts : 0)));
    for (int i = full ? 3 : 1; i >= 0; i--) b.push_back(static_cast<uint8_t>(p.ptsMs >> (8 * i)));
    for (size_t v = n;; v >>= 7) {   // length: 7 bits per byte, the high bit says more follow
        b.push_back(static_cast<uint8_t>((v & 0x7F) | (v >> 7 ? 0x80 : 0)));
        if (!(v >> 7)) break;
    }
    b.insert(b.end(), p.data.begin(), p.data.begin() + static_cast<long>(n));
    const uint16_t c = crc16(b.data(), b.size());
    b.push_back(static_cast<uint8_t>(c >> 8));
    b.push_back(static_cast<uint8_t>(c));
    return b;
}

Packet clockPacket(uint32_t ptsMs, int64_t wallMs) {
    Packet p;
    p.type = kClock;
    p.ptsMs = ptsMs;
    for (int i = 5; i >= 0; i--) p.data.push_back(static_cast<uint8_t>(static_cast<uint64_t>(wallMs) >> (8 * i)));
    return p;
}

bool readClock(const Packet& p, int64_t& wallMs) {
    if (p.type != kClock || p.data.size() < 6) return false;
    uint64_t v = 0;
    for (int i = 0; i < 6; i++) v = (v << 8) | p.data[static_cast<size_t>(i)];
    wallMs = static_cast<int64_t>(v);
    return true;
}

void Muxer::push(const Packet& p) {
    const auto b = serialize(p);
    starts_.push_back(pos_ + q_.size());
    q_.insert(q_.end(), b.begin(), b.end());
}

std::vector<uint8_t> Muxer::dataCell(bool flush) {
    (void)flush;
    const size_t cap = static_cast<size_t>(m_.payloadBytes - 2);
    std::vector<uint8_t> cw(static_cast<size_t>(m_.payloadBytes), 0);
    while (!starts_.empty() && starts_.front() < pos_) starts_.pop_front();
    const size_t take = std::min(cap, q_.size());
    uint16_t off = 0xFFFF;
    if (!starts_.empty() && starts_.front() < pos_ + take) off = static_cast<uint16_t>(starts_.front() - pos_);
    cw[0] = static_cast<uint8_t>(off >> 8);
    cw[1] = static_cast<uint8_t>(off);
    std::copy(q_.begin(), q_.begin() + static_cast<long>(take), cw.begin() + 2);   // the rest stays 0 = padding
    q_.erase(q_.begin(), q_.begin() + static_cast<long>(take));
    pos_ += take;
    if (take < cap) {   // padded: the next code word begins at a packet boundary (nothing is left, or the next packet starts there)
        while (!starts_.empty() && starts_.front() < pos_) starts_.pop_front();
    }
    return cw;
}

void Muxer::addData(std::vector<uint8_t> cw) {
    const fec::Profile fp = fec::profile(fec_, m_.blocks);
    if (fp.parity > 0) group_.push_back(cw);
    cwq_.push_back(std::move(cw));
    if (fp.parity > 0 && static_cast<int>(group_.size()) == fp.data) {
        for (auto& par : fec::encode(fp, group_)) cwq_.push_back(std::move(par));
        group_.clear();
    }
}

void Muxer::fill() {
    const size_t cap = static_cast<size_t>(m_.payloadBytes - 2);
    while (q_.size() >= cap && cwq_.size() < static_cast<size_t>(4 * m_.blocks)) addData(dataCell(false));
}

bool Muxer::frameReady() {
    fill();
    return cwq_.size() >= static_cast<size_t>(m_.blocks);
}

std::vector<uint8_t> Muxer::takeFrame(bool flush) {
    (void)flush;   // a frame is always full: padded data code words when nothing more is waiting
    fill();
    while (cwq_.size() < static_cast<size_t>(m_.blocks)) addData(dataCell(true));
    std::vector<uint8_t> out;
    out.reserve(static_cast<size_t>(framePayloadBytes(m_)));
    for (int c = 0; c < m_.blocks; c++) {
        out.insert(out.end(), cwq_.front().begin(), cwq_.front().end());
        cwq_.pop_front();
    }
    return out;
}

void Demuxer::pushFrame(const RxFrame& f) {
    if (!f.mc) return;
    const fec::Profile fp = fec::profile(f.hdr.fec, static_cast<int>(f.blocks.size()));
    if (fp.parity > 0) {   // protected: gather the group, then hand its data on
        const int n = fp.n(), blocks = static_cast<int>(f.blocks.size());
        for (int b = 0; b < blocks; b++) {
            const long cnt = static_cast<long>(f.hdr.seq) * blocks + b;
            const long grp = cnt / n;
            const int pos = static_cast<int>(cnt % n);
            if (grp != group_ || f.hdr.fec != groupFec_) {
                finishGroup();
                group_ = grp;
                groupFec_ = f.hdr.fec;
                groupBlocks_ = blocks;
                cellSize_ = f.blocks[static_cast<size_t>(b)].bytes.size() ? f.blocks[static_cast<size_t>(b)].bytes.size() : static_cast<size_t>(f.mc->payloadBytes);
                cells_.assign(static_cast<size_t>(n), {});
            }
            const auto& blk = f.blocks[static_cast<size_t>(b)];
            if (blk.ok) cells_[static_cast<size_t>(pos)] = blk.bytes;
            lastPos_ = std::max(lastPos_, pos);
            if (pos == n - 1) finishGroup();
        }
        lastSeq_ = f.hdr.seq;
        return;
    }
    finishGroup();
    if (lastSeq_ >= 0 && ((lastSeq_ + 1) & 0xFFFF) != f.hdr.seq) {   // frames missing
        sync_ = false;
        cur_.clear();
    }
    lastSeq_ = f.hdr.seq;
    for (const auto& b : f.blocks) {
        st_.codeWords++;
        if (!b.ok) {
            st_.lost++;
            sync_ = false;
            cur_.clear();
            continue;
        }
        codeWord(b.bytes.data(), b.bytes.size());
    }
}

void Demuxer::finishGroup(bool atEnd) {
    if (group_ < 0) return;
    const fec::Profile fp = fec::profile(groupFec_, groupBlocks_);
    int missing = 0;
    for (int i = 0; i < fp.data; i++) missing += cells_[static_cast<size_t>(i)].size() == cellSize_ ? 0 : 1;
    if (missing > 0) {
        if (fec::recover(fp, cells_, cellSize_)) st_.recovered += missing;
    }
    // at the end of a recording the rest of the group was never sent: those places are not losses
    const int last = atEnd ? std::min(fp.data - 1, lastPos_) : fp.data - 1;
    for (int i = 0; i <= last; i++) {
        st_.codeWords++;
        const auto& c = cells_[static_cast<size_t>(i)];
        if (c.size() != cellSize_) {
            st_.lost++;
            sync_ = false;
            cur_.clear();
            continue;
        }
        codeWord(c.data(), c.size());
    }
    group_ = -1;
    lastPos_ = -1;
    cells_.clear();
}

void Demuxer::flush() {
    finishGroup(true);
    for (auto& q : held_) out_.push_back(std::move(q));   // no full time ever came: the short ones as they are
    held_.clear();
}

void Demuxer::codeWord(const uint8_t* d, size_t n) {
    if (n < 2) return;
    const unsigned off = (static_cast<unsigned>(d[0]) << 8) | d[1];
    const uint8_t* s = d + 2;
    const size_t len = n - 2;
    if (!sync_) {
        if (off == 0xFFFF || off >= len) return;
        sync_ = true;
        st_.resyncs++;
        cur_.assign(s + off, s + len);
    } else {
        // a packet never starts with 0: what is left over and starts with 0 is the padding at the end of the last code word (shorter than a
        // packet header, so parse() could not tell it yet). Drop it, then start at this code word's first packet.
        if (!cur_.empty() && cur_[0] == 0) cur_.clear();
        if (cur_.empty() && off != 0xFFFF && off < len) cur_.assign(s + off, s + len);
        else if (cur_.empty() && off == 0xFFFF) return;   // no packet starts here and nothing is in progress: padding
        else cur_.insert(cur_.end(), s, s + len);
    }
    parse();
}

// The short pts of a video or audio packet (the low 16 bits, ms) in the time line of the last full one: the value within 32.8 s of it.
uint32_t Demuxer::extendPts(uint32_t low) const {
    uint32_t v = (ptsRef_ & ~0xFFFFu) | low;
    if (v + 32768u < ptsRef_ && v <= 0xFFFFFFFFu - 65536u) v += 65536u;
    else if (v > ptsRef_ + 32768u && v >= 65536u) v -= 65536u;
    return v;
}

void Demuxer::parse() {
    size_t at = 0;
    while (cur_.size() - at >= 3) {
        const uint8_t* h = cur_.data() + at;
        if (h[0] == 0) {   // padding to the end of this code word: the next one starts with a packet
            at = cur_.size();
            break;
        }
        size_t hdr = 0, len = 0;
        bool full = false;
        const int r = h[0] > kMaxType ? -1 : readHeader(h, cur_.size() - at, hdr, len, full);
        if (r < 0) {   // not a packet header: lost sync
            st_.badPackets++;
            sync_ = false;
            cur_.clear();
            return;
        }
        if (r == 0 || cur_.size() - at < hdr + len + 2) break;
        const uint16_t c = static_cast<uint16_t>((h[hdr + len] << 8) | h[hdr + len + 1]);
        if (c != crc16(h, hdr + len)) {
            st_.badPackets++;
            sync_ = false;
            cur_.clear();
            return;
        }
        Packet p;
        p.type = h[0];
        p.stream = h[1];
        p.key = (h[2] & kFlagKey) != 0;
        uint32_t pts = 0;
        for (size_t i = 3; i < 3 + (full ? 4u : 2u); i++) pts = (pts << 8) | h[i];
        p.ptsMs = pts;
        p.data.assign(h + hdr, h + hdr + len);
        st_.packets++;
        at += hdr + len + 2;
        if (full && p.type != kAudioConfig && p.type != kClock) {   // station information: its pts is a revision, not a time
            out_.push_back(std::move(p));
        } else if (full) {   // the full time: also settles what came before it
            ptsRef_ = p.ptsMs;
            ptsKnown_ = true;
            for (auto& q : held_) {
                q.ptsMs = extendPts(q.ptsMs);
                out_.push_back(std::move(q));
            }
            held_.clear();
            out_.push_back(std::move(p));
        } else if (!ptsKnown_) {   // before the first full time: wait for it (the config comes every kConfigEveryMs; after twice that, go on without)
            held_.push_back(std::move(p));
            if (static_cast<uint16_t>(held_.back().ptsMs - held_.front().ptsMs) > 2 * kConfigEveryMs) {
                ptsRef_ = held_.front().ptsMs;
                ptsKnown_ = true;
                for (auto& q : held_) {
                    q.ptsMs = extendPts(q.ptsMs);
                    ptsRef_ = q.ptsMs;
                    out_.push_back(std::move(q));
                }
                held_.clear();
            }
        } else {
            p.ptsMs = extendPts(p.ptsMs);
            ptsRef_ = p.ptsMs;
            out_.push_back(std::move(p));
        }
    }
    cur_.erase(cur_.begin(), cur_.begin() + static_cast<long>(at));
}

std::vector<Packet> Demuxer::take() {
    std::vector<Packet> o;
    o.swap(out_);
    return o;
}

}  // namespace kavl::av
