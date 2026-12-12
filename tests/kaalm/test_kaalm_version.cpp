// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sender's app version in the control block (bytes 82-83, from 1.9): a receiver shows it, a signal with the version set decodes exactly like
// one without it (what 1.8 and older send), and a signal from a newer sender that this build cannot play says which version it needs.
// Covers KAAL-M (2x24 layered), the KAAL-FM side block profile (15) and the KAAL-AM block profile (18).
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <cmath>
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

struct Out { KaalmSlotStatus st; std::vector<float> audio; std::string name; };

static Out run(ProfileId id, std::function<void(ControlBlock&)> hook, bool versionChunk = true, int superframes = 4) {
    Generator g;
    g.setProfile(id);
    g.setVersionChunk(versionChunk);
    const BroadcastProfile& p = g.profile();
    const size_t n = (size_t)(superframes * p.superframeSeconds() * 48000);
    for (int s = 0; s < p.slots; s++) {
        SlotInput in;
        in.channels = p.stereo ? 2 : 1; in.name = "Svc" + std::to_string(s); in.callsign = "CALL";
        in.pcm.resize(n * (size_t)in.channels);
        for (size_t i = 0; i < n; i++)
            for (int c = 0; c < in.channels; c++) in.pcm[i * (size_t)in.channels + (size_t)c] = (float)(0.3 * std::sin(2 * M_PI * (440 + 220 * c + 50 * s) * i / 48000.0));
        g.setSlot(s, in);
    }
    if (hook) g.setControlHook(hook);
    std::vector<cf> bb = g.renderBaseband();
    bb.insert(bb.end(), 48000 * 2, cf(0, 0));
    KaalmReceiver rx(id);
    for (size_t pos = 0; pos < bb.size(); pos += 4801) rx.feedBaseband(bb.data() + pos, std::min<size_t>(4801, bb.size() - pos));
    Out o;
    o.st = rx.status().slots.at(0);
    o.audio = rx.takeAudio();
    o.name = o.st.name;
    return o;
}

int main() {
    uint8_t ma = 0, mi = 0;
    appVersion(ma, mi);
    CHECK(ma > 0, "app version %d.%d", ma, mi);
    char own[32];
    std::snprintf(own, sizeof own, "%d.%d", ma, mi);

    // the bytes: only 82-83 differ from a block without a version, and the CRC still holds
    {
        ControlBlock a; a.profile = 15; a.slotName = "X"; a.audioChannels = 2;
        ControlBlock b = a; b.senderMajor = 1; b.senderMinor = 9;
        const auto pa = a.pack(), pb = b.pack();
        bool same = true;
        for (size_t i = 0; i < 82; i++) same = same && pa[i] == pb[i];
        CHECK(same && pb[82] == 1 && pb[83] == 9, "control block bytes");
        ControlBlock r;
        CHECK(ControlBlock::unpack(pb.data(), r) && r.senderMajor == 1 && r.senderMinor == 9 && r.slotName == "X", "unpack");
    }

    const ProfileId ids[3] = {ProfileId::Layered2x24, (ProfileId)15, (ProfileId)18};
    const char* what[3] = {"KAAL-M 2x24", "KAAL-FM side (15)", "KAAL-AM block (18)"};
    for (int k = 0; k < 3; k++) {
        // G1: the receiver shows the sender's version
        const Out now = run(ids[k], nullptr);
        CHECK(now.st.senderMajor == ma && now.st.senderMinor == mi, "%s: sender %d.%d, want %s", what[k], now.st.senderMajor, now.st.senderMinor, own);
        CHECK(sentWithText(now.st) == std::string("sent with KAAL ") + own, "%s: '%s'", what[k], sentWithText(now.st).c_str());
        CHECK(!now.st.unsupported && versionNeededText(now.st).empty(), "%s: flagged unsupported", what[k]);
        CHECK(now.audio.size() > 48000, "%s: audio %zu", what[k], now.audio.size());

        // G2: the same signal as an older sender makes it (bytes 82-83 zero) decodes to the same audio and text
        const Out old = run(ids[k], [](ControlBlock& cb) { cb.senderMajor = 0; cb.senderMinor = 0; });
        CHECK(old.st.senderMajor == 0 && sentWithText(old.st).empty(), "%s: old sender shows a version", what[k]);
        CHECK(old.audio == now.audio && old.name == now.name && old.st.audioLayersOk == now.st.audioLayersOk,
              "%s: audio %zu vs %zu, name '%s' vs '%s'", what[k], old.audio.size(), now.audio.size(), old.name.c_str(), now.name.c_str());

        // G3: a future sender (9.9) with a flag this build does not know: the receiver says what it needs
        const Out fut = run(ids[k], [](ControlBlock& cb) { cb.senderMajor = 9; cb.senderMinor = 9; cb.audioChannels |= 0x10; });
        const std::string want = std::string("This signal needs OnAir KAAL 9.9 or newer (you have ") + own + ").";
        CHECK(fut.st.superframesDecoded > 0 && fut.st.unsupported && versionNeededText(fut.st) == want, "%s: '%s'", what[k], versionNeededText(fut.st).c_str());
        printf("%s: %s / %s\n", what[k], sentWithText(now.st).c_str(), versionNeededText(fut.st).c_str());
    }
    // Compact control block (narrow ladder 6, many-station 2 x 8 kbit/s): the version rides as a length-0 metadata chunk on superframe 1 of 16
    {
        const MetaChunk v = versionChunk(1, 9);
        const auto d = [&] { ControlBlock c; c.profile = 6; c.meta = v; return c.packCompact(); }();
        ControlBlock r; uint8_t a = 0, b = 0;
        CHECK(ControlBlock::unpackCompact(d.data(), r) && r.meta.len == 0 && readVersionChunk(r.meta, a, b) && a == 1 && b == 9, "compact version chunk");
        MetaChunk e; CHECK(!readVersionChunk(e, a, b), "an empty chunk is not a version chunk");
        // what 1.5 .. 1.8 do with every compact control block: only chunks with len > 0 reach the assemblers. Over 160 superframes the
        // stream with version chunks gives the same text and guide as the one without; the old path never sees a version chunk.
        StationMetadata md; md.stationName = "Narrow"; md.callsign = "CALL1"; md.broadcastName = "Broadcast name here";
        md.nowPlaying = "A song title that needs several chunks"; md.bio = "Bio text"; md.country = "AE"; md.language = "en";
        const auto all = metadataChunks(md, 8);
        MetadataAssembler withV, without;
        int skipped = 0, versions = 0;
        for (uint32_t sf = 0; sf < 160; sf++) {
            ControlBlock c1, c2;
            if (versionSuperframe(sf)) c1.meta = versionChunk(1, 9); else scheduleMetadataCompact(all, metaSuperframe(sf), c1);
            scheduleMetadataCompact(all, sf, c2);
            ControlBlock r1, r2;
            const auto p1 = c1.packCompact(), p2 = c2.packCompact();
            ControlBlock::unpackCompact(p1.data(), r1); ControlBlock::unpackCompact(p2.data(), r2);
            if (r1.meta.len > 0) withV.add(r1.meta); else skipped++;
            if (r2.meta.len > 0) without.add(r2.meta);
            versions += readVersionChunk(r1.meta, a, b);
        }
        const StationMetadata m1 = withV.metadata(), m2 = without.metadata();
        CHECK(versions == 10 && skipped == 10, "version chunks %d, skipped by the old path %d", versions, skipped);
        CHECK(m1.stationName == m2.stationName && m1.callsign == m2.callsign && m1.broadcastName == m2.broadcastName && m1.nowPlaying == m2.nowPlaying
              && m1.bio == m2.bio && m1.country == m2.country && m1.language == m2.language && m1.nowPlaying == md.nowPlaying,
              "old path text differs: '%s' vs '%s'", m1.nowPlaying.c_str(), m2.nowPlaying.c_str());
    }
    const ProfileId cids[2] = {(ProfileId)6, multiSlotId(2, StationRate::K8)};
    const char* cwhat[2] = {"narrow ladder (6)", "many-station 2x8"};
    for (int k = 0; k < 2; k++) {
        const Out now = run(cids[k], nullptr, true, 6);
        const Out old = run(cids[k], nullptr, false, 6);
        CHECK(now.st.senderMajor == ma && now.st.senderMinor == mi && sentWithText(now.st) == std::string("sent with KAAL ") + own,
              "%s: '%s'", cwhat[k], sentWithText(now.st).c_str());
        CHECK(old.st.senderMajor == 0 && sentWithText(old.st).empty(), "%s: old sender shows a version", cwhat[k]);
        CHECK(now.audio.size() > 48000 && old.audio == now.audio && old.name == now.name && old.st.callsign == now.st.callsign && !now.name.empty(),
              "%s: audio %zu vs %zu, name '%s' vs '%s'", cwhat[k], old.audio.size(), now.audio.size(), old.name.c_str(), now.name.c_str());
        printf("%s: %s\n", cwhat[k], sentWithText(now.st).c_str());
    }
    // an unplayable signal without a version (unknown sender): still plain words
    KaalmSlotStatus s; s.unsupported = true;
    CHECK(versionNeededText(s) == std::string("This signal needs a newer OnAir KAAL (you have ") + own + ").", "'%s'", versionNeededText(s).c_str());
    printf(g_fail ? "FAILED %d\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
