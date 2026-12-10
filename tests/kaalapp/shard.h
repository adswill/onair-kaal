// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A slow test with many independent scenarios runs as several ctest entries side by side: "shard=1/4" runs every fourth scenario starting at
// the second. Without the argument every scenario runs.
#pragma once
#include <cstdio>
#include <cstring>

struct Shard {
    int index = 0, count = 1, next = 0;
    // takes "shard=I/N" out of the arguments
    Shard(int& argc, char** argv) {
        for (int i = 1; i < argc; i++)
            if (std::sscanf(argv[i], "shard=%d/%d", &index, &count) == 2) {
                for (int k = i; k + 1 < argc; k++) argv[k] = argv[k + 1];
                argc--;
                break;
            }
        if (count < 1) count = 1;
    }
    // call once per scenario, in the same order in every shard
    bool mine() { return next++ % count == index; }
};
