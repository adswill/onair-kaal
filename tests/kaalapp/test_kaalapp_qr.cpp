// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// QR codes: sizes, the fixed patterns, and two known codes (checked once with the macOS QR reader at every size).
#undef NDEBUG
#include "qr.h"
#include <cassert>
#include <cstdio>
using namespace kaalapp;

static unsigned long long hash(const Qr& q) {
    unsigned long long h = 1469598103934665603ull;
    for (uint8_t d : q.dark) h = (h ^ d) * 1099511628211ull;
    return h;
}

int main() {
    assert(makeQr("").size == 0 && makeQr(std::string(272, 'a')).size == 0);
    assert(makeQr(std::string(17, 'a')).size == 21 && makeQr(std::string(18, 'a')).size == 25 && makeQr(std::string(271, 'a')).size == 57);
    const Qr q = makeQr("https://on-air.dev");
    for (int i = 0; i < 7; i++) assert(q.at(i, 0) && q.at(0, i) && q.at(q.size - 1 - i, 0) && q.at(0, q.size - 1 - i));
    assert(!q.at(7, 7) && q.at(8, q.size - 8));
    printf("%llx %llx\n", hash(q), hash(makeQr(std::string(200, 'k'))));
    assert(hash(q) == 0x1957633ec3cfbf07ull && hash(makeQr(std::string(200, 'k'))) == 0x942c96f2b3bb3c8dull);
    puts("OK");
}
