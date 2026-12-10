// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rx_view.h"
#include "settings.h"
#include "stations_ui.h"
#include "../gfx/waterfall.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace rxview {

Out draw(const In& in) {
    Out out;
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float w = std::max(100.f, avail.x), total = std::max(160.f, in.height);
    const float specH = std::floor(total * 0.32f), wfH = total - specH;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float zoom = std::min(kMaxZoom, std::max(1.f, in.zoom));
    const double span = in.spanHz / zoom, lo = in.centreHz - span / 2;   // what is shown: the middle of the span, around the tuned frequency
    const float u0 = 0.5f - 0.5f / zoom, u1 = 0.5f + 0.5f / zoom;
    auto xOf = [&](double hz) { return p.x + w * (float)((hz - lo) / span); };

    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + specH), IM_COL32(12, 14, 20, 255), 4.f, ImDrawFlags_RoundCornersTop);
    const std::vector<float>* sp = in.spec;
    if (sp && sp->size() > 1) {
        const float rng = std::max(1.f, in.maxDb - in.minDb);
        static std::vector<ImVec2> pts;   // kept between frames: no allocation per frame
        // one point per screen pixel at most: the highest of the bins that fall on it, so a narrow signal never disappears
        const size_t n = sp->size(), a = (size_t)(u0 * (float)n), b = std::min(n, std::max(a + 2, (size_t)std::ceil(u1 * (float)n)));
        const size_t count = std::min<size_t>(b - a, std::max(2, (int)w));
        pts.resize(count);
        for (size_t i = 0; i < count; i++) {
            const size_t from = a + i * (b - a) / count, to = std::max(from + 1, a + (i + 1) * (b - a) / count);
            float top = (*sp)[from];
            for (size_t k = from + 1; k < to && k < n; k++) top = std::max(top, (*sp)[k]);
            const float v = std::min(1.f, std::max(0.f, (top - in.minDb) / rng));
            pts[i] = ImVec2(p.x + w * (float)i / (float)(count - 1), p.y + specH * (1.f - v));
        }
        dl->AddPolyline(pts.data(), (int)pts.size(), IM_COL32(90, 220, 140, 255), 0, 1.5f);
    }
    const ImVec2 wp(p.x, p.y + specH);
    dl->AddRectFilled(wp, ImVec2(wp.x + w, wp.y + wfH), IM_COL32(0, 0, 0, 255), 4.f, ImDrawFlags_RoundCornersBottom);
    Waterfall* wf = in.wf;
    if (wf && wf->img && wf->filled > 0) {
        const float H = (float)Waterfall::H;
        const int a = wf->writeRow;   // the newest row is at writeRow, older ones follow and wrap
        const float h1 = wfH * (float)(Waterfall::H - a) / H;
        dl->AddImage(wf->img->texture(), wp, ImVec2(wp.x + w, wp.y + h1), ImVec2(u0, a / H), ImVec2(u1, 1));
        if (a > 0) dl->AddImage(wf->img->texture(), ImVec2(wp.x, wp.y + h1), ImVec2(wp.x + w, wp.y + wfH), ImVec2(u0, 0), ImVec2(u1, a / H));
    }

    // the tuned capture box: blue while searching, green when locked, grey with no input. The signal may lie anywhere inside it.
    ImU32 fill = IM_COL32(70, 130, 230, 46), edge = IM_COL32(110, 170, 255, 230);
    if (in.state == 2) { fill = IM_COL32(60, 210, 120, 52); edge = IM_COL32(90, 235, 140, 240); }
    else if (in.state == 0) { fill = IM_COL32(150, 150, 150, 30); edge = IM_COL32(170, 170, 170, 160); }
    const bool multi = in.stations && !in.stations->empty();
    const float x0 = std::max(p.x, xOf(in.centreHz - in.boxHz / 2)), x1 = std::min(p.x + w, xOf(in.centreHz + in.boxHz / 2));
    if (multi) stationsui::drawBoxes(dl, p, w, total, lo, span, *in.stations);
    if (x1 > x0 && !multi) {
        dl->AddRectFilled(ImVec2(x0, p.y), ImVec2(x1, p.y + total), fill);
        dl->AddRect(ImVec2(x0, p.y), ImVec2(x1, p.y + total), edge, 0.f, 0, 1.5f);
    }
    {   // where the signal really is: the receiver's carrier offset from the box centre
        const float cx = xOf(signalPosHz(in.centreHz, in.cfoHz));
        const float sx0 = xOf(in.centreHz + in.cfoHz - in.bwHz / 2), sx1 = xOf(in.centreHz + in.cfoHz + in.bwHz / 2);
        if (!multi && in.state == 2 && cx >= p.x && cx <= p.x + w) {
            dl->AddRectFilled(ImVec2(std::max(p.x, sx0), p.y + total - 5), ImVec2(std::min(p.x + w, sx1), p.y + total), IM_COL32(255, 220, 90, 200));
            dl->AddLine(ImVec2(cx, p.y), ImVec2(cx, p.y + total), IM_COL32(255, 220, 90, 255), 1.5f);
            dl->AddTriangleFilled(ImVec2(cx - 5, p.y), ImVec2(cx + 5, p.y), ImVec2(cx, p.y + 8), IM_COL32(255, 220, 90, 255));
        }
    }
    char lab[96];
    snprintf(lab, sizeof lab, "span %.*f kHz   box %.0f kHz (signal %.0f kHz)   scroll to zoom", span < 20e3 ? 1 : 0, span / 1e3, in.boxHz / 1e3, in.bwHz / 1e3);
    dl->AddText(ImVec2(p.x + 6, p.y + total - 16), IM_COL32(190, 195, 200, 255), lab);

    ImGui::SetCursorScreenPos(p);
    ImGui::InvisibleButton("##specwf", ImVec2(w, total), ImGuiButtonFlags_MouseButtonLeft);
    if (ImGui::IsItemHovered()) {
        const ImVec2 m = ImGui::GetIO().MousePos;
        const double hz = lo + span * (double)((m.x - p.x) / w);
        const Box gb = ghostBox(hz, in.boxHz);   // what a click would tune: a semi-transparent copy of the box, centred on the cursor
        const float gx0 = std::max(p.x, xOf(gb.lo)), gx1 = std::min(p.x + w, xOf(gb.hi));
        if (gx1 > gx0) {
            dl->AddRectFilled(ImVec2(gx0, p.y), ImVec2(gx1, p.y + total), IM_COL32(255, 255, 255, 28));
            dl->AddRect(ImVec2(gx0, p.y), ImVec2(gx1, p.y + total), IM_COL32(255, 255, 255, 120), 0.f, 0, 1.f);
        }
        dl->AddLine(ImVec2(m.x, p.y), ImVec2(m.x, p.y + total), IM_COL32(255, 255, 255, 120));
        char t[48];
        snprintf(t, sizeof t, "%.4f MHz", gb.centre / 1e6);
        const ImVec2 ts = ImGui::CalcTextSize(t);
        const float tx = std::min(m.x + 10.f, p.x + w - ts.x - 8.f);
        dl->AddRectFilled(ImVec2(tx - 3, p.y + specH - ts.y - 6), ImVec2(tx + ts.x + 3, p.y + specH - 2), IM_COL32(0, 0, 0, 170), 3.f);
        dl->AddText(ImVec2(tx, p.y + specH - ts.y - 4), IM_COL32(255, 255, 255, 255), t);
        const int hit = multi ? stationsui::hitStation(*in.stations, hz) : -1;
        if (hit >= 0) {
            if (ImGui::IsMouseClicked(0)) out.pickId = hit;
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        } else if (ImGui::IsMouseClicked(0)) {
            out.tune = true; out.newHz = exactHz(hz);
        }
        const float wh = ImGui::GetIO().MouseWheel;
        ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);   // the wheel zooms here, it does not also scroll the page
        if (wh != 0.f) { out.zoomChanged = true; out.newZoom = zoomAfterWheel(zoom, wh); }
    }
    // Dragging slides the spectrum under the mouse. It moves by how far the mouse moved, never to "the frequency under the cursor": the view is
    // centred on the tuned frequency, so that would add the same offset again on every frame while the button is down.
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0, 6.f) && ImGui::GetIO().MouseDelta.x != 0.f) {
        out.tune = true; out.newHz = exactHz(dragHz(in.centreHz, ImGui::GetIO().MouseDelta.x, w, span));
    }
    return out;
}

int drawConstellations(const std::vector<std::vector<std::complex<float>>>& points, const std::vector<std::string>& names, int selected) {
    int clicked = -1;
    const float avail = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
    const float side = points.size() <= 1 ? std::min(220.f, avail) : std::max(110.f, std::min(160.f, (avail - gap * 3) / 4));
    float used = 0;
    for (size_t i = 0; i < points.size(); i++) {
        if (i > 0 && used + gap + side <= avail) { ImGui::SameLine(); used += gap + side; }
        else used = side;
        ImGui::BeginGroup();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImGui::PushID((int)i);
        if (ImGui::InvisibleButton("##points", ImVec2(side, side))) clicked = (int)i;
        ImGui::PopID();
        dl->AddRectFilled(p, ImVec2(p.x + side, p.y + side), IM_COL32(12, 14, 20, 255), 4.f);
        const ImVec2 c(p.x + side / 2, p.y + side / 2);
        dl->AddLine(ImVec2(c.x, p.y), ImVec2(c.x, p.y + side), IM_COL32(60, 66, 80, 255));
        dl->AddLine(ImVec2(p.x, c.y), ImVec2(p.x + side, c.y), IM_COL32(60, 66, 80, 255));
        const float scale = side / 3.6f;   // unit average power: the outer points sit near 1.5
        for (const auto& z : points[i]) {
            const float x = c.x + z.real() * scale, y = c.y - z.imag() * scale;
            if (x > p.x && x < p.x + side - 2 && y > p.y && y < p.y + side - 2) dl->AddRectFilled(ImVec2(x - 1, y - 1), ImVec2(x + 1, y + 1), IM_COL32(90, 220, 140, 190));
        }
        if ((int)i == selected && points.size() > 1) dl->AddRect(p, ImVec2(p.x + side, p.y + side), IM_COL32(110, 170, 255, 255), 4.f, 0, 2.f);
        if (points.size() > 1) {
            const std::string label = i < names.size() && !names[i].empty() ? names[i] : "Station " + std::to_string(i + 1);
            dl->AddText(ImVec2(p.x + 5, p.y + 3), IM_COL32(220, 225, 235, 255), label.c_str());
        }
        ImGui::EndGroup();
    }
    return clicked;
}

}  // namespace rxview
