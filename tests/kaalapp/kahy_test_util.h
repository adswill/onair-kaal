// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// Shared by the KAHY-TV tests: the clip they send, and the loud SKIP (exit code 77, ctest SKIP_RETURN_CODE) when ffmpeg or SvtAv1EncApp is missing.
#pragma once
#include "kahy_tx.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>

namespace kahytest {
constexpr int kSkip = 77;
// Returns true when both programs are there; otherwise prints a loud SKIP line (the test is then reported as skipped, never as passed).
inline bool toolsOrSkip() {
    std::string why;
    if (KahyTx::toolsPresent(why)) return true;
    std::printf("SKIP: KAHY-TV test NOT RUN, tools missing. %s\n", why.c_str());
    std::fflush(stdout);
    return false;
}
// A short generated clip with a tone, so the pre-encode is fast. Empty: ffmpeg failed.
inline std::string makeClip(int sec = 6) {
    namespace fs = std::filesystem;
    std::error_code ec; std::random_device rd;
    fs::path dir = fs::temp_directory_path(ec) / ("kahytest" + std::to_string(rd()));
    fs::create_directories(dir, ec);
    const std::string f = (dir / "clip.mkv").string();
#ifdef _WIN32
    const std::string c = "\"ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=768x432:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t " + std::to_string(sec) + " -c:v libx264 -preset ultrafast -c:a aac \"" + f + "\" 2>NUL\"";
#else
    const std::string c = "ffmpeg -nostdin -loglevel error -f lavfi -i testsrc2=size=768x432:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t " + std::to_string(sec) + " -c:v libx264 -preset ultrafast -c:a aac '" + f + "' 2>/dev/null";
#endif
    return std::system(c.c_str()) == 0 ? f : "";
}
}  // namespace kahytest
