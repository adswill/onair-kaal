// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// onair-kaal: the KAAN-TV picture on the Listen page, in full screen and in a window of its own (Pop out). Double-click or F: full screen,
// Esc: back.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct GLFWwindow;
namespace gfx { struct Backend; }

namespace kaalapp {

class TvFrames;

struct TvScreenIn {
    std::shared_ptr<TvFrames> frames;
    gfx::Backend* backend = nullptr;
    GLFWwindow* window = nullptr;   // the main window (full screen)
    std::string title;              // the station, for the pop-out window's title
    std::string about;              // "landscape, colour", shown under the picture
    // Another picture source (KAVL) instead of frames: the newest NV12 picture (w * h * 3 / 2 bytes, BT.709 limited range) when it is newer than seq
    // (seq is updated), else null.
    std::function<std::shared_ptr<const std::vector<uint8_t>>(int& w, int& h, uint64_t& seq)> source;
};
// Draws the picture as large as fits in width x height (the buttons below it included). Call every frame while KAAN-TV plays.
void drawTvScreen(const TvScreenIn& in, float width, float height);
// Every frame: playing false leaves full screen (the pop-out keeps the last picture). True: something changes by itself (draw again soon).
bool tvScreenTick(bool playing);
void tvScreenShutdown();

}  // namespace kaalapp
