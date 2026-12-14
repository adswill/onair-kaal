// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The theme of a service (framing.h, ServiceTheme): it arrives in both control blocks within 10 s at 16 kbit/s, goes away when it is taken off on air,
// costs the other texts nothing but a little time, and a signal without one is exactly the signal of before.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static const ProfileId kFull = widthProfileId(1, 3, SignalVariant::Strong);   // set to one station at 16 kbit/s in main (checked there)

static StationMetadata texts(ServiceTheme t) {
    StationMetadata m;
    m.stationName = "Radio"; m.callsign = "LY0KA"; m.broadcastName = "The whole station"; m.nowPlaying = "A song title that needs several chunks";
    m.bio = "What the station says about itself."; m.country = "LT"; m.language = "lt"; m.theme = t;
    return m;
}

static std::vector<cf> render(ProfileId id, uint64_t from, int superframes, const std::vector<ServiceTheme>& themes) {
    Generator g;
    g.setProfile(id);
    const BroadcastProfile& p = g.profile();
    const size_t n = (size_t)std::lround(superframes * p.superframeSeconds() * 48000);
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1; in.name = "Radio"; in.callsign = "LY0KA";
        in.pcm.resize(n * (size_t)in.channels);
        for (size_t i = 0; i < in.pcm.size(); i++) in.pcm[i] = (float)(0.2 * std::sin(0.05 * (double)i));
        g.setSlot(s, in);
        g.setSlotMetadata(s, texts(themes[(size_t)s % themes.size()]));
    }
    g.setCarouselPosition(from);
    return g.renderBaseband();
}

// Feeds the receiver; the second at which the theme of `slot` became `want`, -1 never
static double feed(KaalmReceiver& rx, const std::vector<cf>& bb, int slot, ServiceTheme want) {
    double at = -1;
    for (size_t pos = 0; pos < bb.size(); pos += 4800) {
        rx.feedBaseband(bb.data() + pos, std::min<size_t>(4800, bb.size() - pos));
        rx.takeAudio();
        const KaalmStatus st = rx.status();
        if (at < 0 && (size_t)slot < st.slots.size() && st.slots[(size_t)slot].theme == want) at = (double)(pos + 4800) / 48000;
    }
    return at;
}

static void chunks() {
    CHECK(serviceThemeOf(0) == ServiceTheme::None && serviceThemeOf(1) == ServiceTheme::Christmas && serviceThemeOf(2) == ServiceTheme::None && serviceThemeOf(255) == ServiceTheme::None,
          "unknown numbers are no theme");
    for (const bool compact : {false, true}) {
        const StationMetadata md = texts(ServiceTheme::Christmas);
        const auto all = metadataChunks(md, compact ? 8 : kMetaChunkPayload);
        MetadataAssembler now, old;
        auto send = [&](uint32_t sf, uint8_t raw) {   // raw: the number on air, 0 = the schedule without a theme
            ControlBlock cb;
            cb.superframe = sf;
            const uint32_t every = raw ? kThemeEvery : kVersionEvery;
            if (compact) {
                if (versionSuperframe(sf, every)) cb.meta = versionChunk(4, 0, (ServiceTheme)raw); else scheduleMetadataCompact(all, metaSuperframe(sf, every), cb);
            } else if (raw && themeSuperframe(sf)) cb.meta = themeChunk((ServiceTheme)raw);
            else scheduleMetadata(all, raw ? metaSuperframe(sf, kThemeEvery) : sf, cb);
            ControlBlock r;
            const bool ok = compact ? ControlBlock::unpackCompact(cb.packCompact().data(), r) : ControlBlock::unpack(cb.pack().data(), r);
            CHECK(ok && r.superframe == sf, "block %u", sf);
            now.addBlock(r, compact);
            if (r.meta.len > 0 && (int)r.meta.item <= 22) old.add(r.meta);   // a receiver of before: it knows items up to 22 and drops a chunk of length 0
            uint8_t a = 0, b = 0;
            if (compact && versionSuperframe(sf)) CHECK(readVersionChunk(r.meta, a, b) && a == 4 && b == 0, "an older receiver still finds the version at %u", sf);
        };
        uint32_t sf = 7;
        int took = 0;
        while (now.metadata().theme == ServiceTheme::None && took < 20) { send(sf++, 1); took++; }
        CHECK(took <= (int)kThemeEvery, "%s: the theme took %d superframes", compact ? "compact" : "full", took);
        for (int i = 0; i < 160; i++) { send(sf++, 1); CHECK(now.metadata().theme == ServiceTheme::Christmas, "it stays"); }
        for (const MetadataAssembler* a : {&now, &old}) {
            const StationMetadata m = a->metadata();
            CHECK(m.stationName == md.stationName && m.callsign == md.callsign && m.broadcastName == md.broadcastName && m.nowPlaying == md.nowPlaying && m.bio == md.bio && m.country == "LT",
                  "%s: the texts arrive beside it: '%s' '%s'", compact ? "compact" : "full", m.nowPlaying.c_str(), m.bio.c_str());
        }
        CHECK(old.metadata().theme == ServiceTheme::None, "a receiver of before sees no theme");
        for (took = 0; now.metadata().theme != ServiceTheme::None && took < 40; took++) send(sf++, 0);
        CHECK(took <= (int)kThemeEvery, "%s: taken off after %d superframes", compact ? "compact" : "full", took);
        for (int i = 0; i < 8; i++) send(sf++, 200);
        CHECK(now.metadata().theme == ServiceTheme::None, "a theme of a later version is no theme here");
    }
}

// A signal without a theme: every control block is the one the schedule of before gives.
static void unchanged() {
    Generator g;
    g.setProfile(kFull);
    SlotInput in;
    in.channels = 2; in.name = "Radio"; in.callsign = "LY0KA"; in.pcm.resize((size_t)(16 * g.profile().superframeSeconds() * 48000) * 2);
    g.setSlot(0, in);
    const StationMetadata md = texts(ServiceTheme::None);
    g.setSlotMetadata(0, md);
    int seen = 0;
    g.setControlHook([&](ControlBlock& cb) {
        ControlBlock want = cb;
        scheduleMetadata(metadataChunks(md), cb.superframe, want);
        CHECK(cb.pack() == want.pack() && cb.meta.item != MetaItem::Theme, "superframe %u differs", cb.superframe);
        seen++;
    });
    g.renderBaseband();
    CHECK(seen >= 16, "%d blocks", seen);
    const auto v = versionChunk(4, 0);
    for (int i = 2; i < 8; i++) CHECK(v.data[i] == 0, "the version chunk of before");
}

static void onAir(ProfileId id, const char* what, double within) {
    const double sfSec = profileById(id).superframeSeconds();
    const int slots = profileById(id).slots;
    const std::vector<ServiceTheme> on = {ServiceTheme::Christmas, ServiceTheme::None}, off = {ServiceTheme::None};
    KaalmReceiver rx(id);
    const std::vector<cf> first = render(id, 2, 8, on);   // superframe 2: the theme was said just before, the longest wait there is
    const double at = feed(rx, first, 0, ServiceTheme::Christmas);
    CHECK(at > 0 && at <= within, "%s: the theme came after %.1f s", what, at);
    CHECK(rx.metadata(0).theme == ServiceTheme::Christmas, "%s: metadata", what);
    if (slots > 1) CHECK(rx.status().slots[1].theme == ServiceTheme::None, "%s: the other service has none", what);
    std::vector<cf> second = render(id, 10, 8, off);
    second.insert(second.end(), 48000, cf(0, 0));
    const double gone = feed(rx, second, 0, ServiceTheme::None);
    CHECK(gone > 0 && gone <= (kThemeEvery + 2) * sfSec && rx.metadata(0).theme == ServiceTheme::None, "%s: taken off after %.1f s", what, gone);
    printf("%s: superframe %.2f s, theme after %.1f s, gone after %.1f s\n", what, sfSec, at, gone);
}

int main() {
    CHECK(profileById(kFull).netKbps == 16 && profileById(kFull).slots == 1 && !profileById(kFull).autoLayers, "the profile: %d kbit/s", profileById(kFull).netKbps);
    chunks();
    unchanged();
    onAir(kFull, "16 kbit/s", 10);
    onAir(multiSlotId(2, StationRate::K8), "compact, 2 x 8 kbit/s", 16);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
