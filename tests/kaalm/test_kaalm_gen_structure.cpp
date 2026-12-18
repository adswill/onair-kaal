// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M transmit chain structure: bit budgets add up exactly per profile, framing round trips, and the multilevel mapper decodes
// its own output (noiseless cells, both without and with cancellation of lower levels) for every profile.
#include "dect2/kaalm/generator.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static void budgets() {
    for (ProfileId id : allProfiles()) {
        const BroadcastProfile& p = profileById(id);
        CHECK(p.available && !p.unavailableReason[0], "%s available (no width cap)", p.name);
        const ProfileBudget b = computeBudget(p);
        const OfdmLayout lay(ofdmConfigFor(p));
        CHECK(b.dataCells == lay.dataCellsPerFrame(), "%s data cells", p.name);
        CHECK(b.dataCells + b.pilotCells == (size_t)p.dataSymbols * p.numCarriers, "%s cells + pilots", p.name);
        CHECK(b.frameSamples == (size_t)(p.dataSymbols + 1) * (2048 + p.cpLen) * p.sampleRate / 48000, "%s frame samples (profile rate %d)", p.name, p.sampleRate);
        const bool fast = p.variantProfile && p.netKbps >= 16;
        CHECK(std::fabs(p.superframeSeconds() - (!p.variantProfile ? 2.4 : fast ? 1.36 : 2.72)) < 1e-9 && p.groupsPerSuperframe() == (!p.variantProfile ? 60 : fast ? 34 : 68),
              "%s superframe: width variants 1.36 s from 16 kbit/s up, else 2.72 s", p.name);
        // the named rate and the measured thresholds are part of the profile (the app shows them as they are)
        if ((int)p.id <= (int)ProfileId::Narrow1x16) CHECK(p.netKbps > 0 && p.baseThresholdDb > 0 && p.baseThresholdDb < p.fullThresholdDb && p.fullThresholdDb <= 20, "%s thresholds %d / %d", p.name, p.baseThresholdDb, p.fullThresholdDb);
        if (p.variantProfile) {   // width variants: the measured table (profile_measured.inc) gives the thresholds; one level, base == full
            CHECK(p.baseThresholdDb > 0 && p.baseThresholdDb <= p.fullThresholdDb && p.fullThresholdDb <= 30, "%s thresholds %d / %d", p.name, p.baseThresholdDb, p.fullThresholdDb);
            CHECK(p.numLevels == 1 && p.netKbps > 0, "%s one level, rate %d", p.name, p.netKbps);
            CHECK(p.sampleRate >= 48000 && p.sampleRate <= 1536000 && p.sampleRate % 48000 == 0 && ((p.sampleRate / 48000) & (p.sampleRate / 48000 - 1)) == 0 && p.sampleRate == variantSampleRate(p.numCarriers), "%s sample rate %d", p.name, p.sampleRate);
            CHECK((13 + p.numCarriers) * 23.4375 < p.sampleRate * 0.48, "%s fits its sample rate", p.name);
            CHECK(ofdmConfigFor(p).fs / ofdmConfigFor(p).fftSize == 48000.0 / 2048 && ofdmConfigFor(p).cpLen * 16 == ofdmConfigFor(p).fftSize, "%s numerology scales with the rate", p.name);
        }
        if (p.layerCount > 0) {   // the own audio layer table adds up to the rate in the name (per 40 ms group)
            int bytes = 0;
            for (int i = 0; i < p.layerCount; i++) bytes += p.layerBytes[i];
            CHECK(std::fabs(bytes * 8 / 0.040 / 1000 - p.netKbps) < 1.5, "%s layer bytes %d vs %d kbit/s", p.name, bytes, p.netKbps);
        }
        size_t cells = 0;
        for (const auto& s : b.slots) {
            cells += s.cells;
            size_t bitsUsed = 0;
            int axis = 0;
            for (const auto& l : s.levels) {
                CHECK(l.bitsAvail == s.cells * 2 * (size_t)l.axisBits, "%s level bits", p.name);
                CHECK((size_t)l.codewords * l.n + l.fillerBits == l.bitsAvail, "%s codewords + filler == level bits", p.name);
                CHECK(l.fillerBits < (size_t)24 * l.codewords, "%s filler %zu < 24 c", p.name, l.fillerBits);
                CHECK(l.n <= 3072 && l.n == 24 * l.Z && l.Z >= 8, "%s n %d", p.name, l.n);
                CHECK(l.k == l.kb * l.Z && l.infoBytes == (size_t)l.codewords * l.k / 8, "%s info", p.name);
                CHECK(l.axisBitOffset == axis, "%s axis offset", p.name);
                axis += l.axisBits;
                bitsUsed += (size_t)l.codewords * l.n + l.fillerBits;
            }
            CHECK(axis * 2 == p.bitsPerCell(), "%s levels cover the label", p.name);
            CHECK(bitsUsed == s.cells * (size_t)p.bitsPerCell(), "%s all label bits accounted", p.name);
            const SlotPayloadLayout lay2 = slotPayloadLayout(p, s);
            CHECK(lay2.fits, "%s control + audio fit (%zu of %zu bytes)", p.name, lay2.pictureOff, lay2.total);
            for (size_t o : lay2.pictureRecOff) CHECK(o + kPictureRecordBytes <= lay2.total, "%s picture record inside the payload", p.name);
            if (p.id == ProfileId::Layered2x24) {
                // every audio layer and the control block lie entirely inside one level: base layer + control in level 0
                CHECK(lay2.strict, "2x24 layout is level-aligned");
                auto levelOf = [&](size_t off) { size_t a = 0; for (size_t v = 0; v < s.levels.size(); v++) { if (off < a + s.levels[v].infoBytes) return (int)v; a += s.levels[v].infoBytes; } return -1; };
                auto sameLevel = [&](size_t off, size_t len) { return levelOf(off) >= 0 && levelOf(off) == levelOf(off + len - 1); };
                CHECK(sameLevel(0, kControlBytes + lay2.layerLen[0]) && levelOf(0) == 0, "control + base layer in level 0");
                for (int l = 0; l < p.audioLayers; l++) CHECK(sameLevel(lay2.layerOff[l], lay2.layerLen[l]), "audio layer %d inside one level", l);
                CHECK(levelOf(lay2.layerOff[1]) == 1 && levelOf(lay2.layerOff[2]) == 2, "enhancement layers in levels 1 and 2");
                for (size_t o : lay2.pictureRecOff) CHECK(sameLevel(o, kPictureRecordBytes), "picture record inside one level");
            }
            printf("  %-20s slot %d: %zu cells, net %.2f kbit/s, audio %zu B, pictures %zu records (%.2f kbit/s)\n", p.name, s.slot, s.cells,
                   s.netKbps, lay2.audioBytes, lay2.pictureBytes / kPictureRecordBytes, lay2.pictureBytes * 8 / 2.4 / 1000);
        }
        CHECK(cells == b.dataCells, "%s slots partition the cells", p.name);
    }
    // the default layered profile keeps pictures; level 0 at rate 1/2 with the 28 B base layer, net about 24 kbit/s
    const ProfileBudget d = computeBudget(profileById(ProfileId::Layered2x24));
    CHECK(d.slots[0].netKbps > 23.5 && d.slots[0].netKbps < 25.0, "2x24 net %.2f", d.slots[0].netKbps);
    const ProfileBudget s72 = computeBudget(profileById(ProfileId::Stereo1x72));
    CHECK(s72.slots[0].netKbps > 53.5 && s72.slots[0].netKbps < 55.0, "1x54 net %.2f", s72.slots[0].netKbps);
    CHECK(slotPayloadLayout(profileById(ProfileId::Layered2x24), d.slots[0]).pictureBytes >= kPictureRecordBytes, "2x24 has picture room");
}

static void framing() {
    ControlBlock c;
    c.profile = 2; c.slot = 1; c.slots = 2; c.audioLayers = 3; c.audioChannels = 2; c.superframe = 123456; c.utcSeconds = 1780000000;
    c.slotName = "Radio One"; c.callsign = "ABC123"; c.pictureBytes = 528;
    StationMetadata md;
    md.broadcastName = "The Whole Station Of Kris"; md.stationName = "Radio One"; md.callsign = "ABC123"; md.nowPlaying = "An Artist - A Rather Long Title That Needs Two Chunks Ok";
    md.bio = std::string(200, 'b'); md.country = "AE"; md.language = "en"; md.alternateFrequenciesHz = {6090000, 7300000};
    const auto chunks = metadataChunks(md);
    MetadataAssembler as;
    for (uint32_t sf = 0; sf < 60; sf++) {
        scheduleMetadata(chunks, sf, c);
        const auto d = c.pack();
        ControlBlock r;
        CHECK(ControlBlock::unpack(d.data(), r), "control unpack sf %u", sf);
        CHECK(r.superframe == 123456 && r.slotName == "Radio One" && r.callsign == "ABC123" && r.pictureBytes == 528 && r.slot == 1, "control fields");
        as.add(r.meta);
        if (sf == 0) { auto bad = d; bad[20] ^= 1; ControlBlock x; CHECK(!ControlBlock::unpack(bad.data(), x), "corrupt control block rejected"); }
    }
    const StationMetadata& m = as.metadata();
    CHECK(m.broadcastName == md.broadcastName && m.stationName == md.stationName && m.callsign == md.callsign && m.nowPlaying == md.nowPlaying && m.bio == md.bio &&
              m.country == "AE" && m.language == "en" && m.alternateFrequenciesHz == md.alternateFrequenciesHz,
          "metadata reassembled over 60 superframes");

    Picture pic;
    pic.id = 7; pic.owner = 2; pic.title = "cover"; pic.linkText = "example"; pic.data.resize(700);
    for (size_t i = 0; i < pic.data.size(); i++) pic.data[i] = (uint8_t)(i * 7);
    const auto recs = pictureRecords({pic});
    CHECK(recs.size() == 1 + 3, "picture records %zu", recs.size());
    std::vector<uint8_t> got;
    for (const auto& r : recs) {
        PictureRecord pr;
        CHECK(parsePictureRecord(r.data(), pr) && pr.id == 7, "picture record crc");
        if (pr.index != kPictureInfoIndex) got.insert(got.end(), pr.data.begin(), pr.data.end());
    }
    got.resize(700);
    CHECK(got == pic.data, "picture bytes reassembled");
    {
        PictureAssembler pa;
        for (const auto& r : recs) pa.addRecord(r.data());
        CHECK(pa.pictures().size() == 1 && pa.pictures()[0].owner == 2, "the picture says which service it is for");
    }
    auto bad = recs[1];
    bad[10] ^= 1;
    PictureRecord pr;
    CHECK(!parsePictureRecord(bad.data(), pr), "corrupt picture record rejected");

    const BroadcastProfile& p = profileById(ProfileId::Layered2x24);
    const ProfileInfo pi = profileInfo(codecConfigFor(p, 2));
    std::vector<std::vector<Packet>> groups(60, std::vector<Packet>(p.audioLayers));
    for (int g = 0; g < 60; g++)
        for (int l = 0; l < p.audioLayers; l++) groups[g][l].assign(pi.layerBytes[l], (uint8_t)(g * 3 + l));
    const auto a = packAudio(groups, p.audioLayers);
    std::vector<std::vector<Packet>> back;
    unpackAudio(a.data(), a.size(), pi, p.audioLayers, 60, back);
    CHECK(back == groups, "audio pack round trip");
    CHECK(slotPayloadLayout(p, computeBudget(p).slots[0]).audioBytes == a.size(), "audio bytes match layout");
}

static void mapperRoundTrip() {
    for (ProfileId id : allProfiles()) {
        const BroadcastProfile& p = profileById(id);
        if (!p.available) continue;
        const OfdmLayout lay(ofdmConfigFor(p));
        const int bps = p.bitsPerCell();
        std::vector<uint8_t> frameBits(lay.bitsPerFrame(), 0);
        std::vector<std::vector<std::vector<uint8_t>>> info(p.slots);
        std::vector<std::unique_ptr<MultilevelMapper>> maps;
        uint32_t seed = 12345 + (uint32_t)id;
        for (int s = 0; s < p.slots; s++) {
            maps.emplace_back(new MultilevelMapper(p, s));
            for (const auto& lp : maps[s]->levels()) {
                std::vector<uint8_t> v(lp.infoBytes);
                for (auto& b : v) { seed = seed * 1664525u + 1013904223u; b = (uint8_t)(seed >> 24); }
                info[s].push_back(v);
            }
            maps[s]->encode(info[s], frameBits);
        }
        // channel: cells at the modem's mapping, small noise
        std::vector<cf> cells(lay.dataCellsPerFrame());
        std::vector<float> llr(frameBits.size());
        uint64_t rs = 99;
        const float nv = 0.002f;
        for (size_t j = 0; j < cells.size(); j++) {
            cf y = qamMap(&frameBits[j * bps], bps);
            rs = rs * 6364136223846793005ull + 1442695040888963407ull;
            const float a = ((float)((rs >> 33) & 0xFFFF) / 65535.f - 0.5f) * 0.05f, b = ((float)((rs >> 17) & 0xFFFF) / 65535.f - 0.5f) * 0.05f;
            y += cf(a, b);
            cells[j] = y;
            qamDemap(y, nv, bps, &llr[j * bps]);
        }
        for (int s = 0; s < p.slots; s++) {
            std::vector<std::vector<uint8_t>> lower;
            for (size_t l = 0; l < maps[s]->levels().size(); l++) {
                auto d0 = maps[s]->decodeLevel((int)l, maps[s]->levelLlrFromFrame((int)l, llr));
                CHECK(d0.allOk() && d0.infoBytes == info[s][l], "%s slot %d level %zu plain decode (%d/%d)", p.name, s, l, d0.codewordsOk, d0.codewords);
                auto d1 = maps[s]->decodeLevel((int)l, maps[s]->demapLevelSic((int)l, cells, nv, lower));
                CHECK(d1.allOk() && d1.infoBytes == info[s][l], "%s slot %d level %zu SIC decode (%d/%d)", p.name, s, l, d1.codewordsOk, d1.codewords);
                CHECK(d1.hardBits == maps[s]->levelBits((int)l, info[s][l]), "%s hard bits equal re-encoded level", p.name);
                lower.push_back(d1.hardBits);
            }
        }
    }
}

// The per-service bio (MetaItem 16) rides beside the station bio (item 4), only when set, and an older receiver skips it.
static void serviceBio() {
    StationMetadata two;
    two.stationName = "Two"; two.nowPlaying = "Song"; two.bio = "The station"; two.serviceBio = std::string(150, 's');
    StationMetadata one = two; one.serviceBio.clear();   // service 1 sends none
    ControlBlock c;
    c.profile = 2; c.slots = 2; c.superframe = 1000;
    MetadataAssembler a2, a1, oldStyle;
    const auto k2 = metadataChunks(two), k1 = metadataChunks(one);
    bool any16 = false;
    for (const auto& ch : k1) any16 = any16 || (int)ch.item == 16;
    CHECK(!any16, "nothing is sent for an empty service bio");
    // an older receiver's rule (MetadataAssembler before this item): items above 6 are skipped
    std::array<std::string, 7> oldBuf;
    for (uint32_t sf = 0; sf < 80; sf++) {
        c.slot = 1; scheduleMetadata(k2, sf, c);
        const auto d2 = c.pack(); ControlBlock r2; CHECK(ControlBlock::unpack(d2.data(), r2), "unpack slot 2");
        a2.add(r2.meta);
        const int i = (int)r2.meta.item;
        if (r2.meta.len > 0 && i <= 6 && (size_t)r2.meta.offset + r2.meta.len <= r2.meta.total) {
            if (oldBuf[i].size() != r2.meta.total) oldBuf[i].assign(r2.meta.total, '\0');
            memcpy(&oldBuf[i][r2.meta.offset], r2.meta.data, r2.meta.len);
        }
        c.slot = 0; scheduleMetadata(k1, sf, c);
        const auto d1 = c.pack(); ControlBlock r1; CHECK(ControlBlock::unpack(d1.data(), r1), "unpack slot 1");
        a1.add(r1.meta);
    }
    const StationMetadata m2 = a2.metadata(), m1 = a1.metadata();
    CHECK(m2.serviceBio == two.serviceBio && m2.bio == "The station" && m2.stationName == "Two" && m2.nowPlaying == "Song", "service 2 gets its own bio, the station bio stays apart");
    CHECK(m1.serviceBio.empty() && m1.bio == "The station" && m1.nowPlaying == "Song", "a block without a service bio decodes as before");
    CHECK(oldBuf[4] == "The station" && oldBuf[3] == "Song" && oldBuf[1] == "Two", "an old receiver skips the new item and reads the rest");
    // the narrow control block has 4 item bits: the item would be read as BroadcastName there, so the generator never puts it in
    StationMetadata withBio; withBio.stationName = "N"; withBio.serviceBio = "x";
    bool has16 = false;
    for (const auto& ch : metadataChunks(withBio, 8)) has16 = has16 || (int)ch.item == 16;
    CHECK(has16, "the item exists in the chunk list (the generator clears it for the narrow ladder)");
}

// A 500-byte bio in two parts: it round-trips whole; the first 255 bytes alone are what an older receiver reads; a part still missing leaves the first 255;
// a longer one is cut to 500.
static void longBio() {
    StationMetadata md; md.stationName = "S"; md.serviceBio = "svc";
    for (int i = 0; i < 1000; i++) md.bio += (char)('a' + i % 26);
    md.serviceBio = md.bio.substr(100, 450);
    const std::string typed = md.bio;
    md.bio.resize(500);
    const auto all = metadataChunks(md);
    MetadataAssembler full, partial, old;
    int n17 = 0;
    for (const auto& c : all) {
        full.add(c);
        if ((int)c.item == 17) continue;          // the second part never arrives
        partial.add(c);
        if ((int)c.item == 17) n17++;
        if ((int)c.item <= 6) old.add(c);          // an older receiver: items above 6 are skipped
    }
    CHECK(full.metadata().bio == md.bio && full.metadata().serviceBio == md.serviceBio, "a 500-byte bio and a 450-byte service bio round-trip");
    {
        StationMetadata cut = md; cut.bio = typed;
        MetadataAssembler a; for (const auto& c : metadataChunks(cut)) a.add(c);
        CHECK(a.metadata().bio == typed.substr(0, 500), "a 1000-byte bio is cut to 500");
        bool more = false; for (const auto& c : metadataChunks(cut)) more = more || (int)c.item == 18 || (int)c.item == 19;
        CHECK(!more, "no third or fourth part is sent");
    }
    CHECK(partial.metadata().bio == md.bio.substr(0, 255), "with the second part missing, the first is shown");
    CHECK(old.metadata().bio == md.bio.substr(0, 255), "an old-style parser gets the first 255 bytes");
    MetadataAssembler half;   // a part only half in: not shown yet
    for (const auto& c : all) if ((int)c.item <= 4 || ((int)c.item == 17 && c.offset < 100)) half.add(c);
    CHECK(half.metadata().bio == md.bio.substr(0, 255), "an unfinished part is not shown");
    StationMetadata s2; s2.bio = std::string(255, 'q');
    MetadataAssembler e; for (const auto& c : metadataChunks(s2)) e.add(c);
    CHECK(e.metadata().bio == s2.bio, "exactly 255 bytes");
}

int main() {
    longBio();
    serviceBio();
    budgets();
    framing();
    mapperRoundTrip();
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
