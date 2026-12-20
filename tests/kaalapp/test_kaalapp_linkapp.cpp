// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// KA Link in the real program: a hidden app (settings: "Let OnAir use this app's modes" on) writes its manifest, the reference client lists the modes,
// and the manifest is gone when the app has closed. With the setting off, no manifest is written.
#include "kalink/kalink.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#ifndef KAAL_APP_BIN
#error KAAL_APP_BIN
#endif
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static void setEnv(const char* k, const std::string& v) {
#ifdef _WIN32
    _putenv_s(k, v.c_str());
#else
    setenv(k, v.c_str(), 1);
#endif
}

static void run(const std::string& cfg, const std::string& links, bool on, size_t expectModes) {
    namespace fs = std::filesystem;
    fs::remove_all(cfg); fs::remove_all(links);
    fs::create_directories(cfg); fs::create_directories(links);
    std::ofstream(fs::path(cfg) / "settings.txt") << "updates=0\nkalink=" << (on ? 1 : 0) << "\n";
    setEnv("ONAIR_KAAL_CONFIG_DIR", cfg);
    setEnv("ONAIR_KAAL_LINK_DIR", links);
    std::thread app([] { std::system("\"" KAAL_APP_BIN "\" --hidden --mute --quit-after 6 > /dev/null 2>&1"); });
    size_t found = 0;
    std::vector<kalink::AppManifest> apps;
    for (int i = 0; i < 100; i++) {   // up to 5 s
        apps = kalink::Client::discover(links);
        if (!apps.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    found = apps.size();
    CHECK(found == (on ? 1u : 0u), "%s: %zu manifests", on ? "on" : "off", found);
    if (on && found == 1) {
        kalink::Client cl;
        std::string err;
        CHECK(cl.connect(apps[0], &err), "connect: %s", err.c_str());
        CHECK(cl.welcome()["modes"].size() == expectModes, "modes: %zu", (size_t)cl.welcome()["modes"].size());
        cl.disconnect();
    }
    app.join();
    int left = 0;
    for (auto& e : fs::directory_iterator(links)) { (void)e; left++; }
    CHECK(left == 0, "%d files left after the app closed", left);
    std::error_code ec;
    fs::remove_all(cfg, ec); fs::remove_all(links, ec);
}

int main() {
    const std::string base = (std::filesystem::temp_directory_path() / ("kalink_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    run(base + "_cfg_on", base + "_links_on", true, 7);
    run(base + "_cfg_off", base + "_links_off", false, 0);
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
