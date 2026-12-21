// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The KAAL-M receivers of the AutoReceiver (each holds several MB) are built only while Auto or KAAL-M listens, and released for any other mode.
#include "auto_rx.h"
#include <cstdio>
#include <vector>

static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

int main() {
    using dect2::cf32;
    const double rate = 250000;
    std::vector<cf32> iq((size_t)rate / 4, cf32(0.001f, 0));
    kaalapp::AutoReceiver rx;
    rx.setSilent(true);
    rx.configure(rate);
    CHECK(rx.musicReceivers() == 0, "built before any feed: %d", rx.musicReceivers());
    rx.setMode(8);
    rx.feed(iq.data(), iq.size());
    CHECK(rx.musicReceivers() == 0, "KAMS mode built %d KAAL-M receivers", rx.musicReceivers());
    rx.setMode(1);
    rx.feed(iq.data(), iq.size());
    const int n1 = rx.musicReceivers();
    CHECK(n1 >= 10, "KAAL-M mode has %d receivers", n1);
    rx.setMode(12);
    CHECK(rx.musicReceivers() == 0, "left KAAL-M but %d receivers remain", rx.musicReceivers());
    rx.feed(iq.data(), iq.size());
    CHECK(rx.musicReceivers() == 0, "feed in another mode rebuilt %d", rx.musicReceivers());
    rx.setMode(0);
    rx.feed(iq.data(), iq.size());
    CHECK(rx.musicReceivers() >= 10, "Auto has %d receivers", rx.musicReceivers());
    rx.reset();
    rx.feed(iq.data(), iq.size());
    CHECK(rx.musicReceivers() >= 10, "after reset %d", rx.musicReceivers());
    if (!g_fail) printf("autorx lazy: ok\n");
    return g_fail ? 1 : 0;
}
