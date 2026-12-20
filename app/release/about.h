// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The legal notices of onair-kaal: the program version, the attribution line, the licence and the
// third-party credits. One place for the About screen (drawAbout) and for `--version` (printVersion). Local to this repository: tools/sync_from_onair.sh
// never touches app/release, and tools/check-release.sh fails if the program stops calling drawAbout.
#pragma once
#include <cstdio>

#ifndef KAAL_APP_VERSION
#define KAAL_APP_VERSION "1.0"   // the top-level CMakeLists.txt passes its project version
#endif

namespace release {

inline const char* version() { return KAAL_APP_VERSION; }
inline const char* attribution() { return "Based on OnAir by Kristijonas Adomaitis - https://on-air.dev"; }
inline const char* licenceLine() { return "KAAL Source Licence 1.0: source-available, not open source. You may read, build and run it for yourself and send pull requests (see LICENSE)."; }
inline const char* creditsLine() {
    return "Dear ImGui (MIT), RNNoise (BSD-3-Clause), miniaudio (public domain / MIT-0), GLFW (zlib), Inter and JetBrains Mono (SIL OFL 1.1), "
           "FFmpeg libavformat/libavcodec/libavutil/libswresample (LGPL-2.1 or later, audio-only build, shared libraries you can replace).";
}
inline const char* kavaLine() {
    return "KAVA audio codec library: closed-source, not covered by the KAAL Source Licence (licence: LICENSE-KAVA).\n"
           "KAAN analog audio mode library: closed-source, not covered by the KAAL Source Licence (licence: LICENSE-KAAN).";
}
inline const char* ffmpegSource() { return "FFmpeg source: https://ffmpeg.org/releases/  (build recipe: tools/ffmpeg-audio-only.sh)"; }

inline void printVersion() {
    std::printf("OnAir KAAL %s\n%s\n%s\n%s\n", version(), attribution(), licenceLine(), kavaLine());
}

}  // namespace release

#ifdef IMGUI_VERSION   // only where Dear ImGui is already included (the program, not the tests)
namespace release {
inline void drawAbout() {
    ImGui::Text("OnAir KAAL %s", version());
    ImGui::Spacing();
    ImGui::TextWrapped("%s", attribution());
    ImGui::Spacing();
    ImGui::TextWrapped("%s", licenceLine());
    ImGui::TextWrapped("Home: https://on-air.dev   Source and licence texts: the onair-kaal repository (LICENSE, NOTICE, THIRD_PARTY.md, LICENSE-KAVA, LICENSE-KAAN).");
    ImGui::Spacing();
    ImGui::TextDisabled("Credits");
    ImGui::TextWrapped("%s", kavaLine());
    ImGui::TextWrapped("%s", creditsLine());
    ImGui::TextWrapped("%s", ffmpegSource());
}
}  // namespace release
#endif
