// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "tv_screen.h"
#include "tv_link.h"
#include "gfx/gfx.h"
#include "imgui.h"
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace kaalapp {
namespace {

struct Screen {
    std::unique_ptr<gfx::Video> video;
    int vw = 0, vh = 0;
    std::vector<uint8_t> yuv, nv12;
    kaan::TvShape shape = kaan::TvShape::Landscape;
    uint64_t seq = 0;
    bool have = false;
    // full screen: the main window
    GLFWwindow* main = nullptr;
    bool full = false;
    int wx = 0, wy = 0, ww = 0, wh = 0;
    double fullAt = 0;
    // pop-out
    GLFWwindow* pop = nullptr;
    gfx::Surface* surface = nullptr;
    gfx::Backend* backend = nullptr;
    bool popFull = false, popDown = false, fKey = false, escKey = false;
    int px = 0, py = 0, pw = 0, ph = 0;
    double popClickAt = -1;
    bool dirty = false, triedPop = false;
};
Screen& S() { static Screen s; return s; }

// the picture's place inside w x h, whole and centred
void fit(float w, float h, float aspect, float& ow, float& oh) {
    ow = w; oh = w / aspect;
    if (oh > h) { oh = h; ow = h * aspect; }
}

void setFull(GLFWwindow* win, bool on, bool& full, int& x, int& y, int& w, int& h) {
    if (!win || on == full) return;
    if (on) {
        glfwGetWindowPos(win, &x, &y);
        glfwGetWindowSize(win, &w, &h);
        GLFWmonitor* m = glfwGetPrimaryMonitor();
        const GLFWvidmode* mode = m ? glfwGetVideoMode(m) : nullptr;
        if (!mode) return;
        glfwSetWindowMonitor(win, m, 0, 0, mode->width, mode->height, mode->refreshRate);
    } else glfwSetWindowMonitor(win, nullptr, x, y, std::max(320, w), std::max(240, h), 0);
    full = on;
}

// takes a new picture when one is due and puts it on the GPU
void update(Screen& s, const TvScreenIn& in) {
    gfx::Backend* b = in.backend;
    if (in.source && b) {
        int w = 0, h = 0;
        const auto pic = in.source(w, h, s.seq);
        if (!pic || w <= 0 || h <= 0 || (w & 1) || pic->size() < (size_t)w * h * 3 / 2) return;
        if (!s.video || s.vw != w || s.vh != h) { s.video.reset(b->createVideo(w, h)); s.vw = w; s.vh = h; }
        if (!s.video) return;
        s.video->uploadNV12(pic->data(), pic->data() + (size_t)w * h, true, false, false);
        s.have = true;
        s.dirty = true;
        return;
    }
    const auto& frames = in.frames;
    if (!frames || !b) return;
    if (!frames->current(s.yuv, s.shape, s.seq)) return;
    const int w = kaan::tvWidth(s.shape, frames->profile()), h = kaan::tvHeight(s.shape, frames->profile());
    if (!s.video || s.vw != w || s.vh != h) { s.video.reset(b->createVideo(w, h)); s.vw = w; s.vh = h; }
    if (!s.video) return;
    yuvToNv12(s.yuv.data(), w, h, s.nv12);
    s.video->uploadNV12(s.nv12.data(), s.nv12.data() + (size_t)w * h, true, true, false);
    s.have = true;
    s.dirty = true;
}

void closePop(Screen& s) {
    if (!s.pop) return;
    delete s.surface;
    s.surface = nullptr;
    glfwDestroyWindow(s.pop);
    s.pop = nullptr;
    s.popFull = false;
}

void openPop(Screen& s, const std::string& title) {
    if (s.pop || !s.backend) return;
    glfwDefaultWindowHints();
    gfx::windowHints();
    const bool hiddenMain = s.main && !glfwGetWindowAttrib(s.main, GLFW_VISIBLE);   // a hidden window's test run (--hidden) opens it hidden too
    glfwWindowHint(GLFW_VISIBLE, hiddenMain ? GLFW_FALSE : GLFW_TRUE);
    const bool portrait = s.shape == kaan::TvShape::Portrait;
    s.pop = glfwCreateWindow(portrait ? 405 : 960, portrait ? 720 : 540, title.empty() ? "KAAN-TV" : title.c_str(), nullptr, s.backend->shareWindow());
    glfwDefaultWindowHints();
    if (!s.pop) return;
    s.surface = s.backend->createSurface(s.pop);
    if (!s.surface) { glfwDestroyWindow(s.pop); s.pop = nullptr; return; }
    s.dirty = true;
}

// the pop-out: its own keys and clicks, and the picture drawn when it changed or the window did
void drawPop(Screen& s) {
    if (!s.pop) return;
    if (glfwWindowShouldClose(s.pop)) { closePop(s); return; }
    const bool f = glfwGetKey(s.pop, GLFW_KEY_F) == GLFW_PRESS, esc = glfwGetKey(s.pop, GLFW_KEY_ESCAPE) == GLFW_PRESS;
    const bool down = glfwGetMouseButton(s.pop, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    bool toggle = f && !s.fKey;
    if (down && !s.popDown) {
        const double t = glfwGetTime();
        if (s.popClickAt > 0 && t - s.popClickAt < 0.4) { toggle = true; s.popClickAt = -1; } else s.popClickAt = t;
    }
    s.fKey = f; s.popDown = down;
    if (toggle) { setFull(s.pop, !s.popFull, s.popFull, s.px, s.py, s.pw, s.ph); s.dirty = true; }
    if (esc && !s.escKey && s.popFull) { setFull(s.pop, false, s.popFull, s.px, s.py, s.pw, s.ph); s.dirty = true; }
    s.escKey = esc;
    int ww = 0, wh = 0, fw = 0, fh = 0;
    glfwGetWindowSize(s.pop, &ww, &wh);
    glfwGetFramebufferSize(s.pop, &fw, &fh);
    static int lastW = 0, lastH = 0;
    if (fw != lastW || fh != lastH) { lastW = fw; lastH = fh; s.dirty = true; }
    if (!s.dirty || ww <= 0 || wh <= 0 || fw <= 0 || fh <= 0) return;
    s.dirty = false;
    ImDrawList dl(ImGui::GetDrawListSharedData());
    dl._ResetForNewFrame();
    dl.PushClipRect(ImVec2(0, 0), ImVec2((float)ww, (float)wh));
    if (s.have && s.video) {
        float iw, ih;
        fit((float)ww, (float)wh, (float)s.vw / (float)s.vh, iw, ih);
        const ImVec2 p0(((float)ww - iw) * 0.5f, ((float)wh - ih) * 0.5f);
        dl.AddImage(s.video->texture(), p0, ImVec2(p0.x + iw, p0.y + ih));
    }
    ImDrawData dd;
    dd.Valid = true;
    dd.CmdLists.push_back(&dl);
    dd.CmdListsCount = 1;
    dd.TotalVtxCount = dl.VtxBuffer.Size;
    dd.TotalIdxCount = dl.IdxBuffer.Size;
    dd.DisplayPos = ImVec2(0, 0);
    dd.DisplaySize = ImVec2((float)ww, (float)wh);
    dd.FramebufferScale = ImVec2((float)fw / (float)ww, (float)fh / (float)wh);
    s.surface->present(&dd, fw, fh);
}

}  // namespace

void drawTvScreen(const TvScreenIn& in, float width, float height) {
    Screen& s = S();
    s.backend = in.backend;
    s.main = in.window;
    update(s, in);
    const float aspect = s.vw > 0 ? (float)s.vw / (float)s.vh : 16.f / 9.f;
    const float barH = ImGui::GetFrameHeightWithSpacing() + 4.f;
    float iw, ih;
    fit(width, std::max(60.f, height - barH), aspect, iw, ih);
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const ImVec2 p0(o.x + (width - iw) * 0.5f, o.y);
    ImDrawList* d = ImGui::GetWindowDrawList();
    d->AddRectFilled(ImVec2(o.x, o.y), ImVec2(o.x + width, o.y + ih), IM_COL32(0, 0, 0, 255));
    if (s.have && s.video) d->AddImage(s.video->texture(), p0, ImVec2(p0.x + iw, p0.y + ih));
    else d->AddText(ImVec2(p0.x + 12, p0.y + 12), IM_COL32(200, 200, 200, 255), "Waiting for the picture...");
    ImGui::InvisibleButton("##tvpicture", ImVec2(width, ih));
    const bool dbl = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Double-click: full screen");
    if (ImGui::Button("Full screen") || dbl || (ImGui::IsKeyPressed(ImGuiKey_F, false) && !ImGui::GetIO().WantTextInput)) { setFull(s.main, true, s.full, s.wx, s.wy, s.ww, s.wh); s.fullAt = ImGui::GetTime(); }
    ImGui::SameLine();
    static const bool tryPop = std::getenv("ONAIR_KAAL_TV_POPOUT") != nullptr;   // developer: open the pop-out at once (checks)
    if (!s.pop) { if (ImGui::Button("Pop out") || (tryPop && s.have && !s.triedPop)) { s.triedPop = true; openPop(s, in.title); } }
    else if (ImGui::Button("Close the window")) closePop(s);
    if (!in.about.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", in.about.c_str()); }
    if (s.full) {   // the picture over the whole screen
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        ImGui::SetNextWindowFocus();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(0, 0, 0, 255));
        ImGui::Begin("##tvfull", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
        float fw, fh;
        fit(vp->Size.x, vp->Size.y, aspect, fw, fh);
        const ImVec2 q(vp->Pos.x + (vp->Size.x - fw) * 0.5f, vp->Pos.y + (vp->Size.y - fh) * 0.5f);
        if (s.have && s.video) ImGui::GetWindowDrawList()->AddImage(s.video->texture(), q, ImVec2(q.x + fw, q.y + fh));
        if (ImGui::GetTime() - s.fullAt < 3.0) ImGui::GetWindowDrawList()->AddText(ImVec2(vp->Pos.x + 16, vp->Pos.y + 16), IM_COL32(220, 220, 220, 200), "Esc or double-click: back");
        const bool leave = ImGui::IsKeyPressed(ImGuiKey_Escape) || (ImGui::IsWindowHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ImGui::GetTime() - s.fullAt > 0.3);
        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        if (leave) setFull(s.main, false, s.full, s.wx, s.wy, s.ww, s.wh);
    }
    drawPop(s);
}

bool tvScreenTick(bool playing) {
    Screen& s = S();
    if (!playing) {
        if (s.full) setFull(s.main, false, s.full, s.wx, s.wy, s.ww, s.wh);
        drawPop(s);
    }
    return s.pop != nullptr || playing;
}

void tvScreenShutdown() {
    Screen& s = S();
    if (s.full) setFull(s.main, false, s.full, s.wx, s.wy, s.ww, s.wh);
    closePop(s);
    s.video.reset();
}

}  // namespace kaalapp
