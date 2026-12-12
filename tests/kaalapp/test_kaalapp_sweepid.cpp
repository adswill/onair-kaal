// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The sweep ID gate: one NaN period (a NaN input block) must not open the gate for good.
#include "dect2/kaal/kaal_sweepid.h"
#include <cmath>
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    dect2::kaal::SweepIdDecoder d;
    const double e[4] = {1, 1, 1, 1};
    for (uint64_t k = 0; k < 10; k++) d.addPeriod(k, e, 0.5);
    const double bad[4] = {NAN, 1, 1, 1};
    d.addPeriod(10, bad, NAN);
    d.addPeriod(11, e, INFINITY);
    for (uint64_t k = 12; k < 200; k++) d.addPeriod(k, e, 0.5);
    CHECK(std::isfinite(d.gateMean()));
    CHECK(d.gateMean() < 1.0);
    std::printf("ok\n");
    return 0;
}
