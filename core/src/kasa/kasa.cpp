// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KASA packets and the sending carousel (docs/KASA.md).
#include "dect2/kasa/kasa.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace dect2::kasa {
namespace {
const char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -/.+%*#()_?!:=@,";   // 64 entries with the padding below
int code6(char c) {
    if (c >= 'a' && c <= 'z') c = (char)(c - 32);
    const char* p = std::strchr(kAlpha, c);
    return (p && c) ? (int)(p - kAlpha) : 36;   // anything else: a space
}
}  // namespace

std::string cleanText(const std::string& s, size_t maxChars) {
    std::string o;
    for (char c : s) { if (o.size() >= maxChars) break; o += kAlpha[code6(c)]; }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}
void packText(const std::string& s, int chars, uint8_t* out) {
    std::memset(out, 0, (size_t)(chars * 6 / 8));
    for (int i = 0; i < chars; i++) {
        const int v = i < (int)s.size() ? code6(s[(size_t)i]) : 36;
        for (int b = 0; b < 6; b++) if ((v >> (5 - b)) & 1) out[(i * 6 + b) / 8] |= (uint8_t)(0x80 >> ((i * 6 + b) % 8));
    }
}
std::string unpackText(const uint8_t* in, int chars) {
    std::string o;
    for (int i = 0; i < chars; i++) {
        int v = 0;
        for (int b = 0; b < 6; b++) v = (v << 1) | ((in[(i * 6 + b) / 8] >> (7 - (i * 6 + b) % 8)) & 1);
        o += v < 53 ? kAlpha[v] : ' ';
    }
    while (!o.empty() && o.back() == ' ') o.pop_back();
    return o;
}

ChannelInfo channelInfo(int id) {
    static const struct { const char* n; const char* u; float s; } t[16] = {
        {"Battery", "V", 0.001f}, {"Solar", "V", 0.001f}, {"Current", "mA", 1.f}, {"Temp inside", "C", 0.01f}, {"Temp outside", "C", 0.01f}, {"Altitude", "m", 2.f},
        {"Pressure", "hPa", 0.1f}, {"Speed", "km/h", 0.1f}, {"Satellites", "", 1.f}, {"Humidity", "%", 0.01f}, {"Latitude", "deg", 0.001f}, {"Longitude", "deg", 0.01f},
        {"Radio temp", "C", 0.01f}, {"Uptime", "min", 1.f}, {"Reboots", "", 1.f}, {"Signal", "dB", 0.1f}};
    if (id >= 0 && id < 16) return {t[id].n, t[id].u, t[id].s};
    if (id >= 16 && id < 32) return {"User " + std::to_string(id - 15), "", 0.01f};
    return {"Channel " + std::to_string(id), "", 0.01f};
}

std::vector<uint8_t> pack(const Packet& p) {
    std::vector<uint8_t> o;
    const bool tm = !p.tm.empty(), lb = !p.labels.empty();
    o.push_back((uint8_t)((tm ? 0x80 : 0) | (lb ? 0x40 : 0) | (p.hasChunk ? 0x20 : 0) | 0x10 | (p.seq & 15)));
    uint8_t call[6]; packText(p.callsign, kCallChars, call); o.insert(o.end(), call, call + 6);
    if (tm) {
        o.push_back((uint8_t)std::min<size_t>(p.tm.size(), 255));
        for (size_t i = 0; i < p.tm.size() && i < 255; i++) {
            const Channel& c = p.tm[i];
            const int raw = (int)std::clamp(std::lround(c.value / channelInfo(c.id).scale), -32768L, 32767L);
            o.push_back(c.id); o.push_back((uint8_t)((raw >> 8) & 255)); o.push_back((uint8_t)(raw & 255));
        }
    }
    if (lb) { o.push_back(p.labels[0].id); uint8_t t[6]; packText(p.labels[0].name, kLabelChars, t); o.insert(o.end(), t, t + 6); }
    if (p.hasChunk) {
        const Chunk& c = p.chunk;
        uint64_t h = 0; int n = 0;
        auto put = [&](uint32_t v, int bits) { h = (h << bits) | (v & ((1u << bits) - 1)); n += bits; };
        put(c.pid, 4); put(c.idx, 8); put(c.total, 8); put((uint32_t)c.pp.w8 - 1, 5); put((uint32_t)c.pp.h8 - 1, 5); put((uint32_t)c.pp.quality, 3); put(c.pp.colour, 1);
        put(c.layer, 3); put(c.start, 10); put(c.count, 7); put(0, 2);
        for (int i = 0; i < 7; i++) o.push_back((uint8_t)((h >> (48 - 8 * i)) & 255));
        o.insert(o.end(), c.data.begin(), c.data.end());
    }
    return o;
}

bool unpack(const uint8_t* d, size_t n, Packet& p) {
    p = Packet();
    if (n < 7 || !(d[0] & 0x10)) return false;
    p.seq = d[0] & 15;
    p.callsign = unpackText(d + 1, kCallChars);
    size_t at = 7;
    if (d[0] & 0x80) {
        if (at >= n) return false;
        const size_t cnt = d[at++];
        if (at + 3 * cnt > n) return false;
        for (size_t i = 0; i < cnt; i++, at += 3) {
            Channel c; c.id = d[at];
            c.value = (float)(int16_t)((d[at + 1] << 8) | d[at + 2]) * channelInfo(c.id).scale;
            p.tm.push_back(c);
        }
    }
    if (d[0] & 0x40) {
        if (at + 7 > n) return false;
        p.labels.push_back({d[at], unpackText(d + at + 1, kLabelChars)});
        at += 7;
    }
    if (d[0] & 0x20) {
        if (at + 7 > n) return false;
        uint64_t h = 0;
        for (int i = 0; i < 7; i++) h = (h << 8) | d[at + (size_t)i];
        int left = 56;
        auto get = [&](int bits) { left -= bits; return (uint32_t)((h >> left) & ((1u << bits) - 1)); };
        Chunk& c = p.chunk;
        c.pid = (uint8_t)get(4); c.idx = (uint8_t)get(8); c.total = (uint8_t)get(8); c.pp.w8 = (int)get(5) + 1; c.pp.h8 = (int)get(5) + 1; c.pp.quality = (int)get(3); c.pp.colour = get(1) != 0;
        c.layer = (uint8_t)get(3); c.start = (uint16_t)get(10); c.count = (uint8_t)get(7);
        c.data.assign(d + at + 7, d + n);
        p.hasChunk = true;
    }
    return true;
}

int packetBytes(Profile p, int frames) { return frames * narrow::framePayloadBytes(p) - 1; }

Sender::Sender(Profile p, int frames) : p_(p), frames_(frames > 0 ? frames : (p == Profile::Fast ? 1 : 2)) {
    chunkBytes_ = std::max(24, packetBytes(p_, frames_) - 7 - 7);
}
void Sender::setChannel(int id, float value) {
    for (auto& c : tm_) if (c.id == id) { c.value = value; return; }
    tm_.push_back({(uint8_t)id, value});
}
bool Sender::setPicture(const uint8_t* rgb, PictureParams pp) {
    pid_ = (uint8_t)((pid_ + 1) & 15);
    pic_ = encodePicture(rgb, pp, chunkBytes_, pid_);
    cursor_ = 0;
    return !pic_.empty();
}
std::vector<uint8_t> Sender::nextPacket() {
    Packet pk;
    pk.callsign = call_; pk.seq = (uint8_t)(seq_++ & 15);
    const size_t room = (size_t)packetBytes(p_, frames_);
    if (pic_.empty() || sinceTm_ >= tmEvery) {
        sinceTm_ = 0;
        std::vector<int> withLabel;
        for (const auto& l : labels_) for (const auto& c : tm_) if (c.id == l.first) withLabel.push_back(l.first);
        const bool lab = !withLabel.empty();
        const size_t maxTm = (room - 7 - 1 - (lab ? 7 : 0)) / 3;
        const size_t n = std::min(tm_.size(), maxTm);
        for (size_t i = 0; i < n; i++) pk.tm.push_back(tm_[(tmCursor_ + i) % tm_.size()]);
        if (!tm_.empty()) tmCursor_ = (tmCursor_ + n) % tm_.size();
        if (lab) { const int id = withLabel[labelCursor_++ % withLabel.size()]; pk.labels.push_back({(uint8_t)id, labels_[id]}); }
    } else {
        sinceTm_++;
        pk.hasChunk = true;
        pk.chunk = pic_.chunks[cursor_++ % pic_.chunks.size()];
    }
    return pack(pk);
}
double Sender::burstSeconds() const {
    return burst(p_, std::vector<uint8_t>((size_t)packetBytes(p_, frames_), 1)).size() / narrow::kFsAir;
}
double Sender::picturePassSeconds() const {
    if (pic_.empty()) return 0;
    const double n = (double)pic_.chunks.size();
    return burstSeconds() * (n + n / std::max(1, tmEvery));
}

}  // namespace dect2::kasa
