// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// The Chat tab (KAMS): the messages heard, the messages sent, a box to type in, the speed and where the receiver listens.
#include "kams_ui.h"
#include "imgui.h"
#include "kaalm_tx_panel.h"
#include "rx_panel.h"
#include <algorithm>
#include <cstdio>
#include <ctime>
#include <string>

namespace kaalapp {

void drawKams(AppState& s) {
    Panel& P = panel(s);
    KaalmTxSettings& k = P.set;
    bool listening = false;
    const KamsView v = rxKamsView(&listening);
    const bool onAir = P.ctl.running() && k.kind == (int)TxKind::Kams;
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::SeparatorText("Heard");
    if (!listening || s.settings.rx.mode != 8) ImGui::TextDisabled("To read messages: on the Listen page pick the mode KAMS and press Connect.");
    ImGui::BeginChild("##kamsheard", ImVec2(w, std::max(120.f, ImGui::GetContentRegionAvail().y * 0.45f)), ImGuiChildFlags_Borders);
    if (v.count() == 0) ImGui::TextDisabled(listening ? "Listening for messages..." : "Nothing heard yet.");
    static const char* kSpeed[] = {"ultra", "balanced", "fast"};
    for (size_t i = 0; v.msgs && i < v.msgs->size(); i++) {
        const KamsMsg& m = (*v.msgs)[i];
        ImGui::TextDisabled("%.0f s ago  %s  %.0f dB", std::max(0.0, v.nowSec - m.heardSec), kSpeed[std::max(0, std::min(2, m.speed))], (double)m.snrDb);
        ImGui::SameLine();
        ImGui::TextWrapped("%s%s%s", m.call.c_str(), m.call.empty() ? "" : ": ", m.text.c_str());
    }
    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1.f);   // stays at the newest unless scrolled up
    ImGui::EndChild();
    ImGui::SeparatorText("Sent");
    ImGui::BeginChild("##kamssent", ImVec2(w, std::max(80.f, ImGui::GetContentRegionAvail().y - 150.f)), ImGuiChildFlags_Borders);
    const auto sent = P.ctl.kamsSent();
    if (sent.empty()) ImGui::TextDisabled(onAir ? "Nothing sent yet." : "Start KAMS on the Broadcast page to send.");
    for (const auto& m : sent) {
        const time_t t = (time_t)m.atSec; char tb[16] = "";
        if (const std::tm* lt = std::localtime(&t)) std::strftime(tb, sizeof tb, "%H:%M:%S", lt);
        ImGui::TextDisabled("%s  %s", tb, kSpeed[std::max(0, std::min(2, m.speed))]);
        ImGui::SameLine();
        ImGui::TextWrapped("%s%s%s", m.call.c_str(), m.call.empty() ? "" : ": ", m.text.c_str());
    }
    ImGui::EndChild();
    static char text[401] = "";
    ImGui::SetNextItemWidth(w - 80);
    const bool enter = ImGui::InputText("##kamstext", text, sizeof text, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(!onAir);
    if ((ImGui::Button("Send") || enter) && text[0] && P.ctl.sendKams(text)) text[0] = 0;
    ImGui::EndDisabled();
    if (!onAir && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Choose KAMS on the Broadcast page and press Start first.");
    if (P.ctl.kamsQueued() > 0) ImGui::TextDisabled("%d waiting to go out", P.ctl.kamsQueued());
    ImGui::BeginDisabled(P.ctl.running());
    ImGui::SetNextItemWidth(150);
    ImGui::Combo("Speed", &k.kamsProfile, "Ultra (weakest signals)\0Balanced\0Fast (strong signals)\0");
    ImGui::EndDisabled();
    ImGui::SameLine(0, 24);
    float off = (float)s.settings.rx.kamsOffsetHz;
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("Listen at (Hz)", &off, -20000.f, 20000.f, "%.0f")) rxSetKamsOffset(s, off);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Where the receiver looks, from the middle of the band. It covers 1200 Hz either side.");
}

}  // namespace kaalapp
