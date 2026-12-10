// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal update check: version comparison and reading GitHub's answer. No network.
#include "update_check.h"
#include <cstdio>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main() {
    using namespace kaalapp;
    CHECK(isNewerVersion("v1.1", "1.0") && isNewerVersion("1.10", "1.9") && isNewerVersion("v2.0", "1.9") && isNewerVersion("1.1.1", "1.1"));
    CHECK(!isNewerVersion("v1.1", "1.1") && !isNewerVersion("v1.0", "1.1") && !isNewerVersion("1.1.0", "1.1"));
    CHECK(!isNewerVersion("", "1.1") && !isNewerVersion("latest", "1.1"));
    CHECK(tagFromReleaseJson("{\"url\":\"x\", \"tag_name\": \"v1.2\", \"name\":\"y\"}") == "v1.2");
    CHECK(tagFromReleaseJson("{\"message\":\"Not Found\"}").empty() && tagFromReleaseJson("").empty() && tagFromReleaseJson("\"tag_name\":").empty());
    if (fails) return 1;
    printf("test_kaalapp_update: ok\n");
    return 0;
}
