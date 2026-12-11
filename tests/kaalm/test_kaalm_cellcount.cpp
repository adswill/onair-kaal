// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// OfdmLayout::countDataCells (what the profile planner uses instead of building a layout per carrier count) gives exactly what a built layout
// gives, for every profile of the table and for many grids around them (pilot spacings and periods, continual pilots, the stripes, odd symbol
// counts); a config the layout refuses is refused by the count too. Also prints how long the profile table takes to build (it used to take
// seconds on the window thread).
#include "dect2/kaalm/ofdm.h"
#include "dect2/kaalm/profile.h"
#include <chrono>
#include <cstdio>
#include <stdexcept>

using namespace dect2::kaalm;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

static void same(const OfdmConfig& c, const char* what) {
    bool layThrew = false, cntThrew = false;
    size_t a = 0, b = 0;
    try { a = OfdmLayout(c).dataCellsPerFrame(); } catch (const std::invalid_argument&) { layThrew = true; }
    try { b = OfdmLayout::countDataCells(c); } catch (const std::invalid_argument&) { cntThrew = true; }
    CHECK(layThrew == cntThrew, "%s K=%d dx=%d dy=%d: layout %s, count %s", what, c.numCarriers, c.pilotDx, c.pilotDy, layThrew ? "threw" : "ok", cntThrew ? "threw" : "ok");
    CHECK(layThrew || a == b, "%s K=%d dx=%d dy=%d cont=%d n=%d stripes=%d: layout %zu cells, count %zu", what, c.numCarriers, c.pilotDx, c.pilotDy, c.contSpacing,
          c.nSymbols, (int)c.stripes, a, b);
}

int main() {
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<ProfileId>& ids = allProfiles();   // builds the whole table
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    printf("profile table: %zu profiles built in %.0f ms\n", ids.size(), ms);
    int n = 0;
    for (ProfileId id : ids) {
        const OfdmConfig base = ofdmConfigFor(profileById(id));
        same(base, profileById(id).name);
        n++;
        for (int dy : {1, 2, 3, 4})
            for (int dx : {dy, 2 * dy, 4 * dy, 6 * dy, 16})
                for (int cont : {0, 7, 24})
                    for (int ns : {1, 3, base.nSymbols, base.nSymbols + 1})
                        for (bool st : {false, true}) {
                            OfdmConfig c = base;
                            c.pilotDy = dy; c.pilotDx = dx; c.contSpacing = cont; c.nSymbols = ns; c.stripes = st;
                            same(c, "grid");
                            n++;
                        }
    }
    for (int K = 16; K <= 1200; K += 37) {   // carrier counts the width search walks through, and some the band cannot hold (both must refuse)
        OfdmConfig c;
        c.fs = 96000; c.fftSize = 4096; c.numCarriers = K; c.centerHz = 12000; c.stripes = true;
        same(c, "width");
        n++;
    }
    printf("%d configs compared\n", n);
    if (g_fail) { printf("%d FAILED\n", g_fail); return 1; }
    printf("ok\n");
    return 0;
}
