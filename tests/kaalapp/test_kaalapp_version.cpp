// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sender's version in the app's receive status: a station sent by this build shows "sent with KAAL x.y" in its signal info, and a
// station from a newer sender that this build cannot play replaces "Locked, buffering..." with "This signal needs OnAir KAAL 9.9 or newer
// (you have x.y)." (KaalmRx -> KaalmSlotView -> lockedStatus, what the auto receiver shows).
#include "auto_rx.h"
#include "kaalm_rx.h"
#include "dect2/kaalm/generator.h"
#include <cmath>
#include <cstdio>
#include <vector>

using namespace dect2;
using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static kaalapp::KaalmRxView receive(std::function<void(ControlBlock&)> hook) {
    Generator g;
    g.setProfile(ProfileId::Layered2x24);
    const double sec = 4 * g.profile().superframeSeconds();
    for (int s = 0; s < 2; s++) {
        SlotInput in; in.channels = 2; in.name = "Svc" + std::to_string(s); in.callsign = "CALL";
        in.pcm.resize((size_t)(sec * 48000) * 2);
        for (size_t i = 0; i < in.pcm.size() / 2; i++) in.pcm[2 * i] = in.pcm[2 * i + 1] = (float)(0.3 * std::sin(2 * M_PI * (440 + 100 * s) * (double)i / 48000.0));
        g.setSlot(s, in);
    }
    if (hook) g.setControlHook(hook);
    std::vector<cf32> iq = g.renderBaseband();
    iq.insert(iq.end(), 48000 * 2, cf32(0, 0));
    kaalapp::KaalmRx rx(ProfileId::Layered2x24);
    rx.setSilent(true);
    rx.configure(48000);
    rx.setPlaySlot(0);
    for (size_t o = 0; o < iq.size(); o += 16384) rx.feed(iq.data() + o, std::min<size_t>(16384, iq.size() - o));
    return rx.view();
}

int main() {
    uint8_t ma = 0, mi = 0;
    appVersion(ma, mi);
    const std::string own = std::to_string(ma) + "." + std::to_string(mi);

    // pure logic: no slot, an ordinary slot, a slot this build cannot play
    kaalapp::KaalmRxView k;
    CHECK(kaalapp::lockedStatus(k) == "Locked, buffering...", "no slots: '%s'", kaalapp::lockedStatus(k).c_str());
    k.slotInfo.resize(2); k.selected = 1;
    CHECK(kaalapp::lockedStatus(k) == "Locked, buffering...", "plain slot: '%s'", kaalapp::lockedStatus(k).c_str());
    k.slotInfo[0].needVersion = "x";
    CHECK(kaalapp::lockedStatus(k) == "Locked, buffering...", "another slot's need leaked into the status");
    k.slotInfo[1].needVersion = "This signal needs OnAir KAAL 2.0 or newer (you have 1.8).";
    CHECK(kaalapp::lockedStatus(k) == k.slotInfo[1].needVersion, "selected slot: '%s'", kaalapp::lockedStatus(k).c_str());

    // a station sent by this build: its version in the signal info, the ordinary status
    const kaalapp::KaalmRxView now = receive(nullptr);
    CHECK(!now.slotInfo.empty() && now.slotInfo[0].sentWith == "sent with KAAL " + own, "sent with: '%s'", now.slotInfo.empty() ? "" : now.slotInfo[0].sentWith.c_str());
    CHECK(kaalapp::lockedStatus(now) == "Locked, buffering...", "status: '%s'", kaalapp::lockedStatus(now).c_str());

    // a station from a newer sender (9.9) with a flag this build does not know
    const kaalapp::KaalmRxView fut = receive([](ControlBlock& cb) { cb.senderMajor = 9; cb.senderMinor = 9; cb.audioChannels |= 0x10; });
    const std::string want = "This signal needs OnAir KAAL 9.9 or newer (you have " + own + ").";
    CHECK(!fut.slotInfo.empty() && fut.slotInfo[0].needVersion == want, "need: '%s'", fut.slotInfo.empty() ? "" : fut.slotInfo[0].needVersion.c_str());
    CHECK(kaalapp::lockedStatus(fut) == want, "status: '%s'", kaalapp::lockedStatus(fut).c_str());
    printf("%s / %s\n", now.slotInfo.empty() ? "" : now.slotInfo[0].sentWith.c_str(), kaalapp::lockedStatus(fut).c_str());
    printf(g_fail ? "FAILED %d\n" : "OK\n", g_fail);
    return g_fail ? 1 : 0;
}
