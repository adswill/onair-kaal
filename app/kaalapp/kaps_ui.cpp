// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "kaps_ui.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace kaalapp {
namespace {
struct MapState { double cLat = 54.0, cLon = 20.0, pxPerDeg = 40; bool fitted = false, touched = false; size_t fittedFor = 0; std::string pick; };
MapState& M() { static MapState m; return m; }

std::string ageText(double s) {
    char t[32];
    if (s < 0) s = 0;
    if (s < 90) std::snprintf(t, sizeof t, "%.0f s", s); else if (s < 5400) std::snprintf(t, sizeof t, "%.0f min", s / 60); else std::snprintf(t, sizeof t, "%.1f h", s / 3600);
    return t;
}
const char* compass(int deg) {
    static const char* n[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return n[((deg + 22) / 45) % 8];
}
void fit(MapState& m, const std::vector<KapsRow>& rows, float w, float h) {
    double la0 = 90, la1 = -90, lo0 = 360, lo1 = -360;
    for (const auto& r : rows) {
        la0 = std::min(la0, r.st.beacon.lat); la1 = std::max(la1, r.st.beacon.lat); lo0 = std::min(lo0, r.st.beacon.lon); lo1 = std::max(lo1, r.st.beacon.lon);
        for (const auto& p : r.track) { la0 = std::min(la0, p.first); la1 = std::max(la1, p.first); lo0 = std::min(lo0, p.second); lo1 = std::max(lo1, p.second); }
    }
    if (la0 > la1) return;
    m.cLat = (la0 + la1) / 2; m.cLon = (lo0 + lo1) / 2;
    const double cosL = std::max(0.05, std::cos(m.cLat * 3.14159265358979 / 180));
    const double dLat = std::max(la1 - la0, 0.004), dLon = std::max((lo1 - lo0) * cosL, 0.004);
    m.pxPerDeg = std::min((double)w * 0.8 / dLon, (double)h * 0.8 / dLat);
    m.pxPerDeg = std::max(2.0, std::min(m.pxPerDeg, 2e6));
}
void drawMap(const KapsView& v, float w, float h) {
    MapState& m = M();
    const std::vector<KapsRow> none;
    const std::vector<KapsRow>& rows = v.rows ? *v.rows : none;
    if (!rows.empty() && (!m.fitted || (!m.touched && m.fittedFor != rows.size()))) { fit(m, rows, w, h); m.fitted = true; m.fittedFor = rows.size(); }   // follows new stations until the map is moved by hand
    ImGui::BeginChild("##kapsmap", ImVec2(w, h), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const ImVec2 sz = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##mapcanvas", sz, ImGuiButtonFlags_MouseButtonLeft);
    const bool hov = ImGui::IsItemHovered();
    const double cosL = std::max(0.05, std::cos(m.cLat * 3.14159265358979 / 180));
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const ImVec2 d = ImGui::GetIO().MouseDelta;
        m.touched = true;
        m.cLon -= d.x / (m.pxPerDeg * cosL); m.cLat += d.y / m.pxPerDeg;
    }
    if (hov && ImGui::GetIO().MouseWheel != 0) {
        m.touched = true;
        const ImVec2 mp = ImGui::GetIO().MousePos;
        const double lonAt = m.cLon + (mp.x - (p0.x + sz.x / 2)) / (m.pxPerDeg * cosL), latAt = m.cLat - (mp.y - (p0.y + sz.y / 2)) / m.pxPerDeg;
        m.pxPerDeg = std::max(2.0, std::min(2e6, m.pxPerDeg * std::pow(1.2, (double)ImGui::GetIO().MouseWheel)));
        m.cLon = lonAt - (mp.x - (p0.x + sz.x / 2)) / (m.pxPerDeg * cosL); m.cLat = latAt + (mp.y - (p0.y + sz.y / 2)) / m.pxPerDeg;
    }
    auto X = [&](double lon) { return (float)(p0.x + sz.x / 2 + (lon - m.cLon) * m.pxPerDeg * cosL); };
    auto Y = [&](double lat) { return (float)(p0.y + sz.y / 2 - (lat - m.cLat) * m.pxPerDeg); };
    dl->PushClipRect(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), true);
    dl->AddRectFilled(p0, ImVec2(p0.x + sz.x, p0.y + sz.y), IM_COL32(18, 24, 32, 255));
    // grid: a step of 1, 2, 5 x 10^n degrees with a line about every 90 pixels
    double step = 1;
    for (double s : {1e-4, 2e-4, 5e-4, 1e-3, 2e-3, 5e-3, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0, 30.0}) { step = s; if (s * m.pxPerDeg >= 80) break; }
    const double lonL = m.cLon - sz.x / 2 / (m.pxPerDeg * cosL), lonR = m.cLon + sz.x / 2 / (m.pxPerDeg * cosL), latB = m.cLat - sz.y / 2 / m.pxPerDeg, latT = m.cLat + sz.y / 2 / m.pxPerDeg;
    const int dec = step >= 1 ? 0 : step >= 0.1 ? 1 : step >= 0.01 ? 2 : step >= 0.001 ? 3 : 4;
    char t[48];
    for (double lo = std::ceil(lonL / step) * step; lo <= lonR; lo += step) {
        dl->AddLine(ImVec2(X(lo), p0.y), ImVec2(X(lo), p0.y + sz.y), IM_COL32(255, 255, 255, 28));
        std::snprintf(t, sizeof t, "%.*f", dec, lo); dl->AddText(ImVec2(X(lo) + 3, p0.y + sz.y - 16), IM_COL32(160, 170, 185, 200), t);
    }
    for (double la = std::ceil(latB / step) * step; la <= latT; la += step) {
        dl->AddLine(ImVec2(p0.x, Y(la)), ImVec2(p0.x + sz.x, Y(la)), IM_COL32(255, 255, 255, 28));
        std::snprintf(t, sizeof t, "%.*f", dec, la); dl->AddText(ImVec2(p0.x + 3, Y(la) - 14), IM_COL32(160, 170, 185, 200), t);
    }
    for (const auto& r : rows) {
        const bool sel = r.st.beacon.call == m.pick;
        const double age = v.nowSec - r.st.lastSec;
        const ImU32 col = sel ? IM_COL32(255, 220, 90, 255) : age < 120 ? IM_COL32(110, 220, 140, 255) : IM_COL32(150, 160, 170, 255);
        for (size_t i = 1; i < r.track.size(); i++) dl->AddLine(ImVec2(X(r.track[i - 1].second), Y(r.track[i - 1].first)), ImVec2(X(r.track[i].second), Y(r.track[i].first)), IM_COL32(110, 190, 255, 200), 2.f);
        for (size_t i = 0; i + 1 < r.track.size(); i++) dl->AddCircleFilled(ImVec2(X(r.track[i].second), Y(r.track[i].first)), 2.5f, IM_COL32(110, 190, 255, 200));
        const ImVec2 c(X(r.st.beacon.lon), Y(r.st.beacon.lat));
        if (r.st.beacon.hasMotion && r.st.beacon.speedKmh > 0) {   // an arrow along the heading
            const float a = (float)(r.st.beacon.headingDeg * 3.14159265358979 / 180), dx = std::sin(a), dy = -std::cos(a);
            dl->AddLine(c, ImVec2(c.x + dx * 20, c.y + dy * 20), col, 2.f);
        }
        dl->AddCircleFilled(c, 6.f, col);
        dl->AddCircle(c, 6.f, IM_COL32(0, 0, 0, 200), 0, 1.5f);
        dl->AddText(ImVec2(c.x + 9, c.y - 7), IM_COL32(235, 240, 245, 255), r.st.beacon.call.c_str());
        if (hov) {
            const ImVec2 mp = ImGui::GetIO().MousePos;
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && (mp.x - c.x) * (mp.x - c.x) + (mp.y - c.y) * (mp.y - c.y) < 100) m.pick = r.st.beacon.call;
        }
    }
    dl->PopClipRect();
    ImGui::EndChild();
}
}  // namespace

void drawKaps(const KapsView& v, bool listening) {
    MapState& m = M();
    const std::vector<KapsRow> none;
    const std::vector<KapsRow>& rows = v.rows ? *v.rows : none;
    if (rows.empty()) {
        ImGui::PushFont(nullptr, 22.f);
        ImGui::TextUnformatted(listening ? "Listening for position beacons..." : "Press Connect to start listening");
        ImGui::PopFont();
        ImGui::TextDisabled("KAPS stations show here with a map when they are heard. Channels are 4 kHz apart, 5 each side of the dial.");
        return;
    }
    ImGui::Text("%zu station%s heard", rows.size(), rows.size() == 1 ? "" : "s");
    ImGui::SameLine();
    const ImVec2 room = ImGui::GetContentRegionAvail();
    if (ImGui::SmallButton("Fit map")) { fit(m, rows, room.x * 0.5f, room.y); m.touched = false; m.fittedFor = 0; }
    const bool wide = room.x >= 760.f;
    const float listW = wide ? room.x * 0.52f : room.x, listH = wide ? std::max(200.f, ImGui::GetContentRegionAvail().y) : std::min(260.f, std::max(120.f, room.y * 0.4f));
    ImGui::BeginChild("##kapslist", ImVec2(listW, listH), false);
    if (ImGui::BeginTable("##kapst", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Callsign"); ImGui::TableSetupColumn("Heard"); ImGui::TableSetupColumn("Position"); ImGui::TableSetupColumn("Motion");
        ImGui::TableSetupColumn("Telemetry"); ImGui::TableSetupColumn("Status");
        ImGui::TableHeadersRow();
        for (const auto& r : rows) {
            const auto& b = r.st.beacon;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (ImGui::Selectable(b.call.c_str(), b.call == m.pick, ImGuiSelectableFlags_SpanAllColumns)) { m.pick = b.call; m.cLat = b.lat; m.cLon = b.lon; m.touched = true; }
            ImGui::TableNextColumn(); ImGui::Text("%s ago (%d)", ageText(v.nowSec - r.st.lastSec).c_str(), r.st.count);
            ImGui::TableNextColumn(); ImGui::Text("%.4f, %.4f", b.lat, b.lon);
            ImGui::TableNextColumn();
            if (b.hasMotion) ImGui::Text("%d km/h %s, %.0f m", b.speedKmh, compass(b.headingDeg), b.altM); else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            if (b.hasTelemetry) ImGui::Text("%d%%, %.1f C", b.batteryPct, b.tempC); else ImGui::TextDisabled("-");
            ImGui::TableNextColumn(); ImGui::TextUnformatted(b.status.c_str());
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    if (wide) ImGui::SameLine();
    drawMap(v, wide ? ImGui::GetContentRegionAvail().x : room.x, wide ? listH : std::max(240.f, ImGui::GetContentRegionAvail().y - 4.f));
}

}  // namespace kaalapp
