// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: a small program of its own that sends KAAL to SimTX and (with the receive panel) decodes it. One window, the graphics back end of the
// main app (app/gfx: Metal on macOS, OpenGL elsewhere) and Dear ImGui.
// Developer flags: --size W H (window, default 1100 x 700), --hidden (window not shown), --shot file.png (save the picture after a few frames and quit), --mute (never open the microphone), --tab N (open on tab N: 0 Broadcast, 2 Listen, 3 Settings, 4 Radio, 5 Chat), --expand (open every collapsed section).
// ONAIR_KAAL_CONFIG_DIR moves the settings folder (the main app's settings are never touched).
#include "ui.h"
#include "rx_panel.h"
#include "remote_ui.h"
#include "kaal_link.h"
#include "perf_timers.h"
#include "kaal_style.h"
#include "gl_fallback.h"
#include "update_check.h"
#include "app_log.h"
#include "settings.h"
#include "gfx/gfx.h"
#include "release/about.h"
#include "dect2/kaalm/profile.h"
#include "imgui.h"
#include "imgui_impl_glfw.h"
#include <GLFW/glfw3.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

int main(int argc, char** argv) {
    bool hidden = false;
    double quitAfter = 0;
    const char* shot = nullptr;
    int winW = 1100, winH = 700;   // --size W H overrides (a tall window shows the whole page in a screenshot)
    kaalapp::AppState app;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--version")) { release::printVersion(); return 0; }
        else if (!strcmp(argv[i], "--hidden")) hidden = true;
        else if (!strcmp(argv[i], "--mute")) app.mute = true;
        else if (!strcmp(argv[i], "--kalink-fallback")) kaalapp::setKaLinkFallback(true);   // KA Link on port 7373 without a token, for an OnAir that is set to use the fallback
        else if (!strcmp(argv[i], "--quit-after") && i + 1 < argc) quitAfter = atof(argv[++i]);   // seconds
        else if (!strcmp(argv[i], "--expand")) app.expandAll = true;
        else if (!strcmp(argv[i], "--tab") && i + 1 < argc) app.startTab = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--size") && i + 2 < argc) { winW = atoi(argv[++i]); winH = atoi(argv[++i]); }
        else if (!strcmp(argv[i], "--shot") && i + 1 < argc) shot = argv[++i];
    }
    kaalapp::logStart(kaalapp::configDir(), KAAL_APP_VERSION);
    // The table of signal profiles is built the first time anything asks for it. Build it now, beside the window, so the Listen and Transmit
    // pages never wait for it (a caller that comes early waits for this build, it does not start a second one).
    std::thread warm([] { try { (void)dect2::kaalm::allProfiles(); } catch (...) {} });
    if (!glfwInit()) { warm.join(); fprintf(stderr, "onair-kaal: cannot start the window system\n"); return 1; }
    GLFWwindow* window = nullptr;
    for (int lv = 0; lv < gfx::levelCount() && !window; lv++) {
        gfx::setLevel(lv);
        gfx::windowHints();
        if (hidden) glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        window = glfwCreateWindow(winW, winH, "OnAir KAAL", nullptr, nullptr);
    }
    if (!window) {
        glfwTerminate();
        warm.join();
        const int code = kaalapp::runWithSoftwareGraphics();
        if (code >= 0) return code;
        kaalapp::showStartError("Cannot open a window: this computer's graphics driver does not provide OpenGL 3.0. Update the graphics driver.", !hidden);
        return 1;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    gfx::Backend* gfxb = gfx::create(window);
    if (!gfxb) { warm.join(); fprintf(stderr, "onair-kaal: cannot start the graphics (%s)\n", gfx::levelName()); return 1; }
    kaalapp::logLine(std::string("window open, graphics: ") + gfx::levelName() + (getenv("ONAIR_KAAL_SOFTWARE_GL") ? " (software)" : ""));
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    kaalapp::setupStyle(io);
    ImGui_ImplGlfw_InitForOther(window, true);
    rxPanelSetBackend(gfxb);
    kaalapp::logLine("loading settings");
    app.backend = gfxb;
    app.window = window;
    kaalapp::loadSettings(app);
    if (app.settings.checkUpdates && !hidden) kaalapp::startUpdateCheck(KAAL_APP_VERSION);
    kaalapp::setRemoteWake([] { glfwPostEmptyEvent(); });   // a command over the API is done at once, not at the next redraw
    int frame = 0;
    int scale = 0;
    const double t0 = glfwGetTime();
    while (!glfwWindowShouldClose(window) && !app.quit && !(quitAfter > 0 && glfwGetTime() - t0 > quitAfter)) {
        // A live picture (a receiver, a broadcast) is drawn 30 times a second (the spectrum itself updates 16 times), a still one about 10 times; a mouse or
        // key event wakes the wait at once, so the window stays as quick to react. A window in the background or minimised draws much less.
        static const bool asFocused = getenv("ONAIR_KAAL_AS_FOCUSED") != nullptr;   // developer: a hidden window drawn as often as one in front (CPU measurements)
        const bool focused = asFocused || glfwGetWindowAttrib(window, GLFW_FOCUSED), minimised = glfwGetWindowAttrib(window, GLFW_ICONIFIED);
        if (shot) glfwPollEvents(); else glfwWaitEventsTimeout(minimised ? 0.5 : !app.live ? (focused ? 0.1 : 0.25) : focused ? 1.0 / 30 : 0.1);
        kaalapp::logAlive();
    kaalapp::linkSync(app);
        {   // memory the receivers and the search freed goes back to the system now and then (the allocator keeps it otherwise: 100 MB and more after a search)
            static double lastGiveBack = 0;
            if (glfwGetTime() - lastGiveBack > 20) {
                lastGiveBack = glfwGetTime();
#if defined(__APPLE__)
                malloc_zone_pressure_relief(nullptr, 0);
#elif defined(__GLIBC__)
                malloc_trim(0);
#endif
            }
        }
        int w = 0, h = 0;
        glfwGetFramebufferSize(window, &w, &h);
        if ((minimised && !shot) || w <= 0 || h <= 0) {   // nothing to draw: the broadcast, the receiver and the API go on
            kaalapp::remoteTick(app);
            continue;
        }
        app.live = false;
        if (scale != app.settings.uiScalePercent) { scale = app.settings.uiScalePercent; io.FontGlobalScale = scale / 100.f; }
        static const float kClear[4] = {0.08f, 0.08f, 0.09f, 1.f};
        const double tFrame = kaalapp::perf::nowMs();
        static kaalapp::perf::Stat* sInt = kaalapp::perf::stat("frame interval");
        static double tPrev = 0;
        if (tPrev > 0) kaalapp::perf::add(sInt, tFrame - tPrev);
        tPrev = tFrame;
        {
            KAAL_PERF("gfx newFrame");
            gfxb->newFrame(w, h, kClear);
            ImGui_ImplGlfw_NewFrame();
            ImGui::NewFrame();
        }
        {
            KAAL_PERF("drawUi");
            kaalapp::drawUi(app);
        }
        {
            KAAL_PERF("ImGui::Render");
            ImGui::Render();
        }
        const bool last = shot && ++frame >= 5 && glfwGetTime() - t0 >= (getenv("ONAIR_KAAL_SHOT_DELAY") ? atof(getenv("ONAIR_KAAL_SHOT_DELAY")) : 0.0);   // the delay lets a live input fill the waterfall
        {
            KAAL_PERF("gfx endFrame");
            gfxb->endFrame(ImGui::GetDrawData(), last ? shot : nullptr);
        }
        if (kaalapp::perf::on()) {
            static kaalapp::perf::Stat* sTot = kaalapp::perf::stat("FRAME total");
            kaalapp::perf::add(sTot, kaalapp::perf::nowMs() - tFrame);
            const ImDrawData* dd = ImGui::GetDrawData();
            static long cmds = 0, verts = 0, nf = 0;
            for (int i = 0; i < dd->CmdListsCount; i++) cmds += dd->CmdLists[i]->CmdBuffer.Size;
            verts += dd->TotalVtxCount; nf++;
            if (kaalapp::perf::due()) {
                char ex[128];
                snprintf(ex, sizeof ex, "(%ld frames, %.0f draw cmds and %.0f vertices per frame)", nf, (double)cmds / (double)nf, (double)verts / (double)nf);
                kaalapp::perf::report(ex);
                cmds = verts = nf = 0;
            }
        }
        if (last) break;
    }
    kaalapp::linkShutdown();
    kaalapp::remoteShutdown();
    kaalapp::saveSettingsNow(app);
    kaalapp::closeKaalmTx(app);   // a change made in the last half second before closing
    app.tx.stop();
    rxPanelShutdown();
    gfxb->shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    if (warm.joinable()) warm.join();
    kaalapp::logStop();
    return 0;
}
