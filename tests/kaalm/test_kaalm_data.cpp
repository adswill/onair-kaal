// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A data service beside music: every message comes out whole and in order, whichever service the listener has selected.
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/receiver.h"
#include <cmath>
#include <cstdio>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static void blocks() {   // a lost block drops its message and nothing else
    DataPacker p;
    std::vector<uint8_t> a(500, 1), b(40, 2), c(300, 3);
    CHECK(p.push(a.data(), a.size()) && p.push(b.data(), b.size()) && p.push(c.data(), c.size()), "push");
    std::vector<uint8_t> area = p.fill(20 * kDataBlock);
    area[kDataBlock + 20] ^= 0x40;   // damage the second block of the first message
    DataUnpacker u;
    std::vector<std::vector<uint8_t>> out;
    u.feed(area.data(), area.size(), out);
    CHECK(out.size() == 2 && out[0] == b && out[1] == c, "%zu messages", out.size());
    CHECK(!p.push(a.data(), kDataMaxMessage + 1) && p.droppedMessages() == 1, "too long is refused");
}

static void onAir(int rateIndex, const std::vector<int>& kbps, int dataSlot) {
    const int N = (int)kbps.size();
    Generator g;
    g.setProfile(widthProfileId(N, rateIndex, SignalVariant::Strong));
    const BroadcastProfile& p = g.profile();
    auto packer = std::make_shared<DataPacker>();
    std::vector<std::vector<uint8_t>> sent;
    size_t total = 0;
    // filler first: what is sent while the receiver is still locking on is lost, as for any listener who has just tuned in
    const std::vector<uint8_t> filler(1000, 0xAA);
    for (int i = 0; i < 32; i++) CHECK(packer->push(filler.data(), filler.size()), "filler");
    for (int i = 0; i < 40; i++) {
        std::vector<uint8_t> m((size_t)(20 + i * 37 % 900));
        for (size_t k = 0; k < m.size(); k++) m[k] = (uint8_t)(i * 31 + k);
        CHECK(packer->push(m.data(), m.size()), "push %d", i);
        total += m.size();
        sent.push_back(m);
    }
    for (int s = 0; s < N; s++) {
        SlotInput in;
        in.channels = 2;
        in.kbps = kbps[(size_t)s];
        in.name = "S" + std::to_string(s);
        in.pcm.assign((size_t)(20 * 48000) * 2, 0.f);
        if (s == dataSlot) in.data = packer;
        g.setSlot(s, in);
    }
    const auto bb = g.renderBaseband();
    for (int want = 0; want < N; want++) {
        KaalmReceiver rx(p.id);
        rx.selectSlot(want);
        std::vector<std::vector<uint8_t>> got;
        const size_t chunk = (size_t)(p.sampleRate / 4);
        for (size_t o = 0; o < bb.size(); o += chunk) {
            rx.feedBaseband(bb.data() + o, std::min(chunk, bb.size() - o));
            for (auto& m : rx.takeData(dataSlot)) got.push_back(std::move(m));
        }
        while (!got.empty() && got.front() == filler) got.erase(got.begin());
        size_t bytes = 0;
        for (const auto& m : got) bytes += m.size();
        printf("%s, data on service %d, listening to %d: %zu of %zu messages, %zu of %zu bytes\n", p.name, dataSlot, want, got.size(), sent.size(), bytes, total);
        CHECK(got == sent, "the messages differ");
        CHECK(rx.status().slots[(size_t)dataSlot].data, "the service is not marked as data");
        CHECK(rx.audioChannels(dataSlot) == 2 || rx.audioChannels(dataSlot) == 1, "channel layout");
    }
    CHECK(packer->queuedBytes() == 0, "%zu bytes never sent", packer->queuedBytes());
}

int main() {
    blocks();
    onAir(1, {32, 32}, 1);          // 2 x 32
    onAir(1, {32, 32, 32}, 0);
    onAir(0, {72, 32}, 1);          // different rates share the audio space
    onAir(kRate128, {128, 128}, 1);
    if (g_fail) { printf("kaalm_data: %d FAILED\n", g_fail); return 1; }
    printf("kaalm_data: all passed\n");
}
