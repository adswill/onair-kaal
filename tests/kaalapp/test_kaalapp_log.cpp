// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "app_log.h"
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main() {
    using namespace kaalapp;
    const auto dir = std::filesystem::temp_directory_path() / "kaal-log-test";
    std::filesystem::remove_all(dir);
    logLine("before the start: dropped");
    CHECK(logPath().empty());
    logStart(dir.string(), "9.9", 0.3);
    for (int i = 0; i < 10; i++) { logAlive(); std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
    logLine("opening a file window");
    std::this_thread::sleep_for(std::chrono::milliseconds(700));   // the window stops redrawing
    logAlive();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    logStop();
    std::ifstream f(dir / "kaal.log");
    std::stringstream b;
    b << f.rdbuf();
    const std::string t = b.str();
    CHECK(t.find("OnAir KAAL 9.9 started") != std::string::npos);
    CHECK(t.find("dropped") == std::string::npos);
    CHECK(t.find("NOT RESPONDING") != std::string::npos);
    CHECK(t.find("Last thing done: opening a file window") != std::string::npos);
    CHECK(t.find("responding again") != std::string::npos);
    CHECK(t.find("closed normally") != std::string::npos);
    f.close();
    std::filesystem::remove_all(dir);
    {   // a long run: the log turns over at 4 MB instead of growing without end
        logStart(dir.string(), "9.9", 100);
        const std::string line(1000, 'x');
        for (int i = 0; i < 6000; i++) logLine(line);   // about 6 MB
        logStop();
        std::error_code ec;
        CHECK(std::filesystem::exists(dir / "kaal.old.log"));
        CHECK(std::filesystem::file_size(dir / "kaal.log", ec) < (4u << 20));
        std::filesystem::remove_all(dir);
    }
    std::puts("ok");
    // ending without logStop() must not abort the program (it did, when the app restarted itself with software graphics)
    kaalapp::logStart((std::filesystem::temp_directory_path() / "kaal_log_exit").string(), "9.9");
    return 0;
}
