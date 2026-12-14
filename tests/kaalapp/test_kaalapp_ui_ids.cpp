// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: draws every tab headless for a few frames (every collapsed section open) and fails on any Dear ImGui ID conflict or error.
// This file is built with its own ImGui copy compiled with IMGUI_DEBUG_HIGHLIGHT_ALL_ID_CONFLICTS, which records every ID used twice in a frame
// (the popup the user sees: "Programmer error: N visible items with conflicting ID").
#include "ui.h"
#include "christmas.h"
#include "imgui.h"
#include "imgui_internal.h"
#include <cstdio>
#include <cstdlib>
#include <string>
#include <filesystem>
#ifndef _WIN32
#include <unistd.h>
#endif
#include "../common/test_util.h"

static int errorCount = 0;
static void onError(ImGuiContext*, void*, const char* msg) { printf("imgui error: %s\n", msg); errorCount++; }

int main() {
#ifdef _WIN32
    const std::string dir = (std::filesystem::temp_directory_path() / "kaalapp_ids").string();
    std::filesystem::create_directories(dir);
    _putenv_s("ONAIR_KAAL_CONFIG_DIR", dir.c_str());
#else
    char dir[] = "/tmp/kaalapp_ids_XXXXXX";
    if (!mkdtemp(dir)) return 2;
    setenv("ONAIR_KAAL_CONFIG_DIR", dir, 1);
#endif
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1100, 700);
    io.ConfigDebugHighlightIdConflicts = true;
    io.ConfigErrorRecoveryEnableAssert = false;
    ImGui::GetCurrentContext()->ErrorCallback = onError;
    io.Fonts->AddFontDefault();
    io.Fonts->Build();

    kaalapp::AppState app;
    app.mute = true;
    app.expandAll = true;
    kaalapp::loadSettings(app);
    int conflicts = 0, frames = 0;
    for (int round = 0; round < 2; round++) for (int tab = 0; tab < 4; tab++) {
        if (round) app.settings.kaalmSlots[0].earlyKbps = kaalapp::kEarlySameKbps;   // again with "Let listeners skip songs" on
        for (int f = 0; f < 4; f++) {
            if (f == 0) app.startTab = tab;
            io.DeltaTime = 1.f / 60.f;
            ImGui::NewFrame();
            kaalapp::drawUi(app);
            ImGui::Render();
            frames++;
            ImGuiContext& g = *ImGui::GetCurrentContext();
            for (const ImGuiStoragePair& p : g.DebugDrawIdConflictsHighlightSet.Data)
                if (p.val_i >= g.FrameCount - 1 && p.val_i > 0) { printf("tab %d frame %d: ID %08x used twice\n", tab, f, (unsigned)p.key); conflicts++; }
        }
    }
    CHECK(frames == 32, "drew %d frames", frames);
    CHECK(conflicts == 0, "%d ID conflicts", conflicts);
    CHECK(errorCount == 0, "%d ImGui errors", errorCount);
    {   // the Christmas look: there after a second, gone a second after another service is picked, never in the way of a click
        namespace xm = kaalapp::christmas;
        int clicks = 0, verts = 0;
        io.DeltaTime = 0.1f;
        auto run = [&](bool asked, xm::Motion m, int n) {
            for (int f = 0; f < n; f++) {
                io.AddMousePosEvent(200, 200);
                io.AddMouseButtonEvent(0, f % 2 == 1);
                ImGui::NewFrame();
                ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(io.DisplaySize);
                ImGui::Begin("page", nullptr, ImGuiWindowFlags_NoDecoration);
                xm::begin(asked, m);
                const int before = ImGui::GetWindowDrawList()->VtxBuffer.Size;
                xm::scene(ImVec2(0, 0), io.DisplaySize);
                verts = ImGui::GetWindowDrawList()->VtxBuffer.Size - before;
                ImGui::SetCursorScreenPos(ImVec2(150, 180));
                if (ImGui::Button("under the snow", ImVec2(200, 60))) clicks++;
                xm::end();
                ImGui::End();
                ImGui::Render();
            }
        };
        run(false, xm::Motion::Moving, 3);
        CHECK(xm::amount() == 0 && verts == 0 && xm::lightsHeight() == 0, "no theme: nothing is drawn");
        run(true, xm::Motion::Moving, 5);
        CHECK(xm::amount() > 0.3f && xm::amount() < 0.7f, "it fades in: %.2f after half a second", (double)xm::amount());
        clicks = 0;
        run(true, xm::Motion::Moving, 10);
        const int moving = verts;
        CHECK(xm::amount() == 1 && moving > 500 && xm::lightsHeight() > 0, "all there, %d points", moving);
        CHECK(clicks >= 4, "the button under the snow was clicked %d times", clicks);
        run(true, xm::Motion::Still, 2);
        CHECK(xm::amount() == 1 && verts > 500 && verts < moving, "still: the lights without falling snow");
        run(false, xm::Motion::Moving, 12);
        CHECK(xm::amount() == 0 && verts == 0 && xm::bankHeight() == 0, "another service: it is gone");
        run(true, xm::Motion::Off, 12);
        CHECK(xm::amount() == 0 && verts == 0, "switched off");
        CHECK(errorCount == 0, "%d ImGui errors", errorCount);
    }
    ImGui::DestroyContext();
    return testSummary("kaalapp_ui_ids");
}
