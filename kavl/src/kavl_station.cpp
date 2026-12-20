// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL station information (kavl/include/kavl/kavl_station.h).
#include "kavl/kavl_station.h"
#include <algorithm>

namespace kavl::station {
namespace {

void put8(std::vector<uint8_t>& b, size_t v) { b.push_back(static_cast<uint8_t>(v)); }
void put16(std::vector<uint8_t>& b, size_t v) {
    b.push_back(static_cast<uint8_t>(v >> 8));
    b.push_back(static_cast<uint8_t>(v));
}
void putStr(std::vector<uint8_t>& b, const std::string& s, size_t maxLen, bool wide) {
    const size_t n = std::min(s.size(), maxLen);
    if (wide) put16(b, n);
    else put8(b, n);
    b.insert(b.end(), s.begin(), s.begin() + static_cast<long>(n));
}
struct Reader {
    const std::vector<uint8_t>& d;
    size_t at = 0;
    bool bad = false;
    size_t u8() {
        if (at + 1 > d.size()) { bad = true; return 0; }
        return d[at++];
    }
    size_t u16() {
        const size_t h = u8();
        return (h << 8) | u8();
    }
    std::string str(bool wide) {
        const size_t n = wide ? u16() : u8();
        if (bad || at + n > d.size()) { bad = true; return {}; }
        std::string s(d.begin() + static_cast<long>(at), d.begin() + static_cast<long>(at + n));
        at += n;
        return s;
    }
};
uint32_t revOf(const std::vector<uint8_t>& b) { return crc32(b.data(), b.size()); }

std::vector<uint8_t> entityBody(const Entity& e) {
    std::vector<uint8_t> b;
    put8(b, e.image.empty() ? 0 : 1);
    putStr(b, e.name, kMaxName, false);
    putStr(b, e.bio, kMaxBio, true);
    return b;
}

av::Packet make(uint8_t type, uint8_t service, uint32_t rev, std::vector<uint8_t> data) {
    av::Packet p;
    p.type = type;
    p.stream = service;
    p.ptsMs = rev;
    p.data = std::move(data);
    return p;
}

}  // namespace

Announcer::Announcer(StationInfo info) : s_(std::move(info)) {
    if (s_.services.size() > static_cast<size_t>(kMaxServices)) s_.services.resize(kMaxServices);
    if (!s_.image.empty()) {
        s_.imageRev = revOf(s_.image);
        imgs_.push_back({0, 0, false});
    }
    for (size_t i = 0; i < s_.services.size(); i++) {
        auto& sv = s_.services[i];
        if (!sv.image.empty()) {
            sv.imageRev = revOf(sv.image);
            imgs_.push_back({static_cast<int>(i) + 1, 0, false});
        }
    }
    imagesDone_ = imgs_.empty();
}

std::vector<av::Packet> Announcer::poll(int64_t nowMs) {
    std::vector<av::Packet> out;
    if (nowMs >= nextInfo_) {
        nextInfo_ = nowMs + 30000;
        std::vector<uint8_t> b;
        put8(b, s_.services.size());
        const auto body = entityBody(s_);
        b.insert(b.end(), body.begin(), body.end());
        out.push_back(make(av::kStation, av::kStationService, revOf(b), b));
        for (size_t i = 0; i < s_.services.size(); i++) {
            auto sb = entityBody(s_.services[i]);
            out.push_back(make(av::kService, static_cast<uint8_t>(i), revOf(sb), sb));
        }
    }
    if (nowMs >= nextGuide_) {
        nextGuide_ = nowMs + 10000;
        for (size_t i = 0; i < s_.services.size(); i++) {
            const auto& g = s_.services[i].guide;
            uint64_t total = 0;
            for (const auto& it : g) total += it.lengthSec;
            if (g.empty() || total == 0) continue;
            const uint64_t t = static_cast<uint64_t>(nowMs / 1000) % total;
            uint64_t acc = 0;
            size_t cur = 0;
            while (cur + 1 < g.size() && acc + g[cur].lengthSec <= t) acc += g[cur++].lengthSec;
            std::vector<uint8_t> b;
            const size_t count = std::min(kMaxGuide, g.size());
            put8(b, count);
            put16(b, static_cast<size_t>(std::min<uint64_t>(t - acc, 0xFFFF)));
            for (size_t k = 0; k < count; k++) {
                const auto& it = g[(cur + k) % g.size()];
                put16(b, std::min<uint64_t>(it.lengthSec, 0xFFFF));
                putStr(b, it.title, kMaxTitle, false);
            }
            out.push_back(make(av::kGuide, static_cast<uint8_t>(i), 0, b));
        }
    }
    if (!imgs_.empty() && nowMs >= nextImage_) {
        nextImage_ = nowMs + (imagesDone_ ? 4000 : 1000);
        Img& im = imgs_[imgCursor_ % imgs_.size()];
        const Entity& e = im.owner == 0 ? static_cast<const Entity&>(s_) : static_cast<const Entity&>(s_.services[static_cast<size_t>(im.owner) - 1]);
        const size_t total = std::min(e.image.size(), kMaxImage);
        const size_t n = std::min(kImageChunk, total - im.pos);
        std::vector<uint8_t> b;
        put16(b, total);
        put16(b, im.pos);
        b.insert(b.end(), e.image.begin() + static_cast<long>(im.pos), e.image.begin() + static_cast<long>(im.pos + n));
        out.push_back(make(av::kImage, im.owner == 0 ? av::kStationService : static_cast<uint8_t>(im.owner - 1), e.imageRev, b));
        im.pos += n;
        if (im.pos >= total) {
            im.pos = 0;
            im.sent = true;
        }
        imgCursor_++;
        if (!imagesDone_) {   // until every image has gone out whole once: a piece a second, so the set lands quickly
            imagesDone_ = std::all_of(imgs_.begin(), imgs_.end(), [](const Img& x) { return x.sent; });
        }
    }
    return out;
}

void Collector::ensure(int service) {
    if (service < 0 || service >= kMaxServices) return;
    if (static_cast<int>(info_.services.size()) <= service) info_.services.resize(static_cast<size_t>(service) + 1);
    if (guides_.size() < info_.services.size()) guides_.resize(info_.services.size());
    if (serviceRev_.size() < info_.services.size()) serviceRev_.resize(info_.services.size(), 0);
    if (parts_.size() < info_.services.size() + 1) parts_.resize(info_.services.size() + 1);
}

void Collector::push(const av::Packet& p, int64_t nowMs) {
    if (p.type < av::kStation || p.type > av::kImage) return;
    Reader r{p.data};
    const int svc = p.stream == av::kStationService ? -1 : p.stream;
    if (svc >= kMaxServices) return;
    if (p.type == av::kStation) {
        const size_t n = r.u8();
        r.u8();
        std::string name = r.str(false), bio = r.str(true);
        if (r.bad || n > static_cast<size_t>(kMaxServices) || svc != -1) return;
        have_ = true;
        // The station says how many services it has: a smaller count drops the old station's extra services.
        if (n < info_.services.size()) {
            info_.services.resize(n);
            guides_.resize(n);
            serviceRev_.resize(n);
            parts_.resize(n + 1);
        }
        if (n > 0) ensure(static_cast<int>(n) - 1);
        info_.name = std::move(name);
        info_.bio = std::move(bio);
        stationRev_ = p.ptsMs;
    } else if (p.type == av::kService) {
        r.u8();
        std::string name = r.str(false), bio = r.str(true);
        if (r.bad || svc < 0) return;
        have_ = true;
        ensure(svc);
        info_.services[static_cast<size_t>(svc)].name = std::move(name);
        info_.services[static_cast<size_t>(svc)].bio = std::move(bio);
        serviceRev_[static_cast<size_t>(svc)] = p.ptsMs;
    } else if (p.type == av::kGuide) {
        if (svc < 0) return;
        const size_t count = r.u8(), elapsed = r.u16();
        std::vector<GuideItem> items;
        for (size_t i = 0; i < count && !r.bad; i++) {
            GuideItem it;
            it.lengthSec = static_cast<uint32_t>(r.u16());
            it.title = r.str(false);
            items.push_back(std::move(it));
        }
        if (r.bad || items.empty()) return;
        have_ = true;
        ensure(svc);
        auto& g = guides_[static_cast<size_t>(svc)];
        g.items = items;
        g.elapsedSec = static_cast<uint32_t>(elapsed);
        g.rxMs = nowMs;
        g.have = true;
        info_.services[static_cast<size_t>(svc)].guide = std::move(items);
    } else if (p.type == av::kImage) {
        const size_t total = r.u16(), off = r.u16();
        if (r.bad || total == 0 || total > kMaxImage || off >= total) return;
        const size_t n = std::min(p.data.size() - r.at, total - off);
        if (svc >= 0) ensure(svc);
        else if (parts_.empty()) parts_.resize(1);
        Part& pt = parts_[static_cast<size_t>(svc + 1)];
        if (pt.rev != p.ptsMs || pt.total != total) {   // another image (or the first piece): start afresh
            pt = Part();
            pt.rev = p.ptsMs;
            pt.total = static_cast<uint16_t>(total);
            pt.bytes.assign(total, 0);
            pt.got.assign(total, false);
        }
        for (size_t i = 0; i < n; i++) {
            pt.bytes[off + i] = p.data[r.at + i];
            pt.got[off + i] = true;
        }
        Entity& e = svc < 0 ? static_cast<Entity&>(info_) : static_cast<Entity&>(info_.services[static_cast<size_t>(svc)]);
        if (e.imageRev != pt.rev && std::all_of(pt.got.begin(), pt.got.end(), [](bool g) { return g; }) && revOf(pt.bytes) == pt.rev) {
            e.image = pt.bytes;
            e.imageRev = pt.rev;
            have_ = true;
        }
    }
}

bool Collector::nowNext(int service, int64_t nowMs, NowNext& out) const {
    if (service < 0 || service >= static_cast<int>(guides_.size()) || !guides_[static_cast<size_t>(service)].have) return false;
    const Guide& g = guides_[static_cast<size_t>(service)];
    double t = g.elapsedSec + static_cast<double>(nowMs - g.rxMs) / 1000.0;
    size_t cur = 0;
    while (cur + 1 < g.items.size() && t >= g.items[cur].lengthSec) t -= g.items[cur++].lengthSec;   // moved on since it came
    t = std::clamp(t, 0.0, static_cast<double>(g.items[cur].lengthSec));
    out.title = g.items[cur].title;
    out.lengthSec = g.items[cur].lengthSec;
    out.elapsedSec = t;
    out.next.assign(g.items.begin() + static_cast<long>(cur) + 1, g.items.end());
    return true;
}

}  // namespace kavl::station
