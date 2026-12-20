// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL station information: what a station says about itself, carried as small packets (kavl_av.h) next to the video and sound.
//   - the station: name, bio, image (a tiny AV1 still, made by the app), how many services;
//   - each service (1-4 programmes sharing the signal's bit rate; the packet header's service field says which one a video or sound packet is for):
//     name, bio, image;
//   - each service's programme guide: what is on now (title, length, how far in) and the next items.
// Packets (the packet pts field is a revision: the CRC-32 of the content, so a receiver notices a change):
//   kStation  (service kStationService)  [nServices 1][flags 1: bit 0 = has image][name len 1][name][bio len 2][bio]
//   kService  (service = id)             [flags 1: bit 0 = has image][name len 1][name][bio len 2][bio]
//   kImage    (service = id, or kStationService for the station's)  [total 2][offset 2][bytes]; sent in pieces, a few seconds apart, kept by the receiver
//   kGuide    (service = id)             [count 1][elapsed s 2][count x ([length s 2][title len 1][title])]; the first item is on now
// The Announcer (transmitter) makes these packets from a StationInfo as time goes on, under 2 kbit/s on average with four services, full-size texts and images; the
// Collector (receiver) puts them back together. Both are plain data in, plain data out: no threads, no clocks of their own.
#pragma once
#include "kavl/kavl_av.h"
#include <cstdint>
#include <string>
#include <vector>

namespace kavl::station {

constexpr int kMaxServices = 4;
constexpr size_t kMaxName = 40, kMaxBio = 280, kMaxTitle = 48, kMaxImage = 4000, kImageChunk = 200, kMaxGuide = 4;

struct GuideItem {
    std::string title;
    uint32_t lengthSec = 0;
    bool operator==(const GuideItem& o) const { return title == o.title && lengthSec == o.lengthSec; }
};
struct Entity {   // the station, or one service
    std::string name, bio;
    std::vector<uint8_t> image;   // an AV1 still (decoded by the app); empty = none (yet, at the receiver)
    uint32_t imageRev = 0;        // changes when the image does
};
struct ServiceInfo : Entity {
    std::vector<GuideItem> guide;   // the programme, played in turn and round again
};
struct StationInfo : Entity {
    std::vector<ServiceInfo> services;
};

// The AV1 budget of each service when n services share a signal whose single-service budget is videoKbps next to soundKbps of sound: the whole
// (video + sound) is shared out evenly and each service keeps its own sound. Never under 50 kbit/s.
inline int serviceVideoKbps(int videoKbps, int soundKbps, int n) {
    if (n <= 1) return videoKbps;
    const int v = (videoKbps + soundKbps) / n - soundKbps;
    return v < 50 ? 50 : v;
}

// ---- transmitter ----
class Announcer {
public:
    explicit Announcer(StationInfo info);
    // The packets due at time nowMs (the stream's own clock, from 0): everything once at the start, then the information about every 30 s, each
    // guide about every 10 s, and one piece of an image every second until each has been sent once, then every 4 s.
    std::vector<av::Packet> poll(int64_t nowMs);
private:
    StationInfo s_;
    int64_t nextInfo_ = 0, nextGuide_ = 0, nextImage_ = 0;
    size_t imgCursor_ = 0;
    bool imagesDone_ = false;
    struct Img { int owner; size_t pos; bool sent; };
    std::vector<Img> imgs_;
};

// ---- receiver ----
struct NowNext {
    std::string title;
    uint32_t lengthSec = 0;
    double elapsedSec = 0;
    std::vector<GuideItem> next;
};
class Collector {
public:
    // A packet from the demuxer (anything that is not station information is ignored); nowMs: any steady clock, in ms.
    void push(const av::Packet& p, int64_t nowMs);
    void clear() { *this = Collector(); }
    bool any() const { return have_; }
    int services() const { return static_cast<int>(info_.services.size()); }
    const StationInfo& info() const { return info_; }
    // What the guide of a service says at nowMs (the elapsed time carries on from when it came); false when none has come.
    bool nowNext(int service, int64_t nowMs, NowNext& out) const;
private:
    struct Part { uint32_t rev = 0; uint16_t total = 0; std::vector<uint8_t> bytes; std::vector<bool> got; };
    struct Guide { std::vector<GuideItem> items; uint32_t elapsedSec = 0; int64_t rxMs = 0; bool have = false; };
    void ensure(int service);
    StationInfo info_;
    bool have_ = false;
    std::vector<Part> parts_;   // one per owner: 0 = the station, 1 + id = a service
    std::vector<Guide> guides_;
    uint32_t stationRev_ = 0;
    std::vector<uint32_t> serviceRev_;
};

}  // namespace kavl::station
