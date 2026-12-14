// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Sending KAVA music version 4: the packets come out of the signal's audio space unchanged, for every bitrate, one and several services,
// services of different rates, and a broadcast cut into segments. With a library that has no version 4 the packets are made-up bytes.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/music4.h"
#include <cmath>
#include <cstdio>
#include <map>
#include <random>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static constexpr size_t kPackets = 12;

// kPackets packets of one lasting encoder; every window pushed gives its packet at once (the silence in front sees to that).
static const std::vector<uint8_t>& packets(int kbps) {
    static std::map<int, std::vector<uint8_t>> made;
    std::vector<uint8_t>& out = made[kbps];
    if (!out.empty()) return out;
    std::mt19937 rng((unsigned)kbps);
    if (!kHasMusic4) {
        for (size_t i = 0; i < kPackets * music4PacketBytes(kbps); i++) out.push_back((uint8_t)rng());
        return out;
    }
    Music4Encoder enc(kbps);
    const std::vector<float> lead(2 * (music4DelayFrames(kbps) - 2 * kMusic4Frames), 0.f);
    enc.push(lead.data(), lead.size() / 2);
    CHECK(enc.ready() == 0, "a packet before the first sound");
    std::normal_distribution<float> noise(0, 0.05f);
    std::vector<float> w(2 * kMusic4Frames);
    for (size_t i = 0; i < kPackets; i++) {
        for (size_t t = 0; t < kMusic4Frames; t++) {
            const float n = noise(rng);
            w[2 * t] = 0.2f * std::sin(0.03f * (float)t) + n;
            w[2 * t + 1] = 0.2f * std::sin(0.05f * (float)t) - n;
        }
        enc.push(w.data(), kMusic4Frames);
        CHECK(enc.ready() == 1, "%d kbit/s: %zu packets after window %zu", kbps, enc.ready(), i);
        while (enc.pull(out)) {}
    }
    CHECK(out.size() == kPackets * music4PacketBytes(kbps), "%d kbit/s: %zu bytes", kbps, out.size());
    return out;
}

// The payload of one slot and superframe.
static std::vector<uint8_t> payloadOf(Generator& g, int slot, int sf) {
    std::vector<uint8_t> p;
    for (const auto& l : g.slotLevelBytes(slot, sf)) p.insert(p.end(), l.begin(), l.end());
    return p;
}

// One broadcast of `segments` generators, superframes as many as the packets allow. newSound: which services use version 4.
static void run(const BroadcastProfile& want, ProtectionLevel level, const std::vector<int>& kbps, const std::vector<bool>& newSound, int segments) {
    const int N = want.slots;
    bool mixed = false;
    size_t most = 0;
    for (int s = 0; s < N; s++) {
        mixed = mixed || kbps[(size_t)s] != want.netKbps;
        if (newSound[(size_t)s]) most = std::max(most, music4PacketsPerSuperframe(want, kbps[(size_t)s]));
    }
    CHECK(most == (size_t)std::lround(want.superframeSeconds() / 1.36), "%s: %zu packets in a superframe", want.name, most);
    if (!most) return;
    const int sfs = 2;
    std::vector<std::vector<uint8_t>> got((size_t)N), sent((size_t)N);
    for (int seg = 0; seg < segments; seg++) {
        Generator g;
        if (level == ProtectionLevel::Standard) g.setProfile(want.id, CodeFamily::Strong); else g.setProfile(want.id, level);
        const BroadcastProfile& p = g.profile();
        for (int s = 0; s < N; s++) {
            SlotInput in;
            in.channels = 2;
            in.kbps = kbps[(size_t)s];
            in.pcm.assign((size_t)(sfs * p.groupsPerSuperframe()) * 1920 * 2, 0.f);
            if (newSound[(size_t)s]) {
                const size_t n = (size_t)sfs * most * music4PacketBytes(in.kbps);
                const auto from = packets(in.kbps).begin() + (long)((size_t)seg * n);
                in.music4.assign(from, from + (long)n);
                sent[(size_t)s].insert(sent[(size_t)s].end(), in.music4.begin(), in.music4.end());
            }
            g.setSlot(s, in);
        }
        g.setCarouselPosition((uint64_t)(seg * sfs));
        CHECK(g.superframes() == sfs, "%d superframes", g.superframes());
        const ProfileBudget b = computeBudget(p);
        for (int sf = 0; sf < sfs; sf++) {
            std::vector<uint8_t> pool;
            for (int s = 0; s < N; s++) {
                const std::vector<uint8_t> pay = payloadOf(g, s, sf);
                ControlBlock cb;
                CHECK(ControlBlock::unpack(pay.data(), cb), "control block");
                CHECK(((cb.audioChannels & kMusic4Flag) != 0) == newSound[(size_t)s], "the flag of service %d", s);
                if (newSound[(size_t)s]) CHECK(cb.audioChannels == (kMusic4Flag | 2), "channel byte %02x", cb.audioChannels);
                if (mixed) {
                    const auto a = pay.begin() + (long)p.controlBytes();
                    pool.insert(pool.end(), a, a + (long)sharedAudioBytes(p, b.slots[(size_t)s]));
                } else if (newSound[(size_t)s]) {
                    const SlotPayloadLayout lay = slotPayloadLayout(p, b.slots[(size_t)s]);
                    for (int l = 0; l < p.audioLayers; l++) got[(size_t)s].insert(got[(size_t)s].end(), pay.begin() + (long)lay.layerOff[l], pay.begin() + (long)(lay.layerOff[l] + lay.layerLen[l]));
                }
            }
            size_t at = 0;
            for (int s = 0; mixed && s < N; s++) {
                const size_t n = rateAudioBytes(p, shareRateIndex(kbps[(size_t)s]));
                if (newSound[(size_t)s]) got[(size_t)s].insert(got[(size_t)s].end(), pool.begin() + (long)at, pool.begin() + (long)(at + n));
                at += n;
            }
        }
    }
    for (int s = 0; s < N; s++) if (newSound[(size_t)s]) CHECK(!sent[(size_t)s].empty() && got[(size_t)s] == sent[(size_t)s], "%s: the packets of service %d differ", want.name, s);
    printf("%s, level %d, service 1 at %d kbit/s%s, %d segments: checked\n", want.name, (int)level, kbps[0], mixed ? " (mixed)" : "", segments);
}

static const BroadcastProfile rowOf(int services, int kbps) {
    for (ProfileId id : profileList(services)) {
        const BroadcastProfile& p = profileById(id);
        if (p.netKbps == kbps && p.variant == SignalVariant::Strong) return profileWithFamily(id, CodeFamily::Strong);
    }
    throw std::runtime_error("no such row");
}

static bool refused(const BroadcastProfile& p, CodeFamily family, size_t bytes) {
    Generator g;
    g.setProfile(p.id, family);
    SlotInput in;
    in.pcm.assign((size_t)p.groupsPerSuperframe() * 1920 * 2, 0.f);
    in.music4.assign(bytes, 0);
    g.setSlot(0, in);
    try { g.render(); } catch (const std::runtime_error&) { return true; }
    return false;
}

int main() {
    for (int k : {4, 8, 16, 32, 72, 128}) {
        for (int n : {1, 3}) run(rowOf(n, k), ProtectionLevel::Standard, std::vector<int>((size_t)n, k), std::vector<bool>((size_t)n, true), 3);
        const BroadcastProfile one = rowOf(1, k);
        for (const LevelInfo& l : protectionLevels(one.id)) run(profileWithLevel(one.id, l.level), l.level, {k}, {true}, 1);
    }
    run(rowOf(3, 16), ProtectionLevel::Standard, {16, 16, 16}, {true, false, true}, 2);   // beside a service with the older sound
    run(rowOf(2, 32), ProtectionLevel::Standard, {32, 16}, {true, true}, 2);              // different rates share the channel
    run(rowOf(3, 16), ProtectionLevel::Standard, {32, 8, 4}, {true, true, true}, 2);      // below 16 kbit/s in stereo too, one packet each

    run(rowOf(2, 72), ProtectionLevel::Standard, {72, 16}, {true, true}, 2);
    run(rowOf(2, 128), ProtectionLevel::Standard, {72, 128}, {true, true}, 2);
    for (int k : {72, 128}) run(profileWithFamily(widthProfileId(1, shareRateIndex(k), SignalVariant::Weak), CodeFamily::Strong), ProtectionLevel::Standard, {k}, {true}, 2);

    // where it cannot go: the old signal, other rates, a wrong number of packets
    for (int k : {4, 8, 16, 32, 72, 128}) {
        const BroadcastProfile p = rowOf(1, k);
        const size_t bytes = music4PacketsPerSuperframe(p, k) * music4PacketBytes(k);
        CHECK(music4PacketsPerSuperframe(profileById(p.id), k) == 0 && refused(p, CodeFamily::First, bytes), "%d kbit/s on the old signal", k);
        CHECK(refused(p, CodeFamily::Strong, bytes - 1), "%d kbit/s, a byte short", k);
    }
    for (int k : {24, 192, 256}) CHECK(music4PacketsPerSuperframe(rowOf(1, k), k) == 0 && refused(rowOf(1, k), CodeFamily::Strong, 2720), "%d kbit/s", k);

    {   // the name and texts of the render before stay for the first superframes
        Generator g;
        g.setProfile(rowOf(1, 16).id, CodeFamily::Strong);
        SlotInput in;
        in.name = "new";
        in.pcm.assign((size_t)(3 * 65280 * 2), 0.f);
        g.setSlot(0, in);
        StationMetadata a, b;
        a.nowPlaying = "first song";
        b.nowPlaying = "next song";
        g.setSlotMetadata(0, b);
        g.setSlotBefore(0, 2, "old", a);
        for (int sf = 0; sf < 3; sf++) {
            ControlBlock cb;
            CHECK(ControlBlock::unpack(payloadOf(g, 0, sf).data(), cb) && cb.slotName == (sf < 2 ? "old" : "new"), "superframe %d is called %s", sf, cb.slotName.c_str());
        }
    }
    if (g_fail) { printf("kaalm_music4_gen: %d FAILED\n", g_fail); return 1; }
    printf("kaalm_music4_gen: all passed\n");
}
