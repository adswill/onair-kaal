// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The Radio tab: the transceiver next to the computer (connection, frequency, mode, tune, SWR, level, PTT), and the sound-card receiver box of the Listen tab.
#include "rig_ui.h"
#include "kaalm_rx_ui.h"
#include "kaalm_tx_panel.h"
#include "rig_api.h"
#include "rig_rx.h"
#include "dect2/audio/audioin.h"
#include "imgui.h"
#include <cstdio>
#include <cstring>

namespace kaalapp {

namespace {
constexpr ImVec4 kWarn(1.f, 0.55f, 0.4f, 1.f);
const char* const kKindNames[] = {"No control (VOX)", "rigctld (Hamlib)", "flrig", "Serial port, RTS", "Serial port, DTR"};
const char* const kModes[] = {"USB", "LSB", "PKTUSB", "PKTLSB", "AM", "FM", "CW"};

bool text(const char* label, std::string& v, float w) {
    char b[256];
    snprintf(b, sizeof b, "%s", v.c_str());
    ImGui::SetNextItemWidth(w);
    if (!ImGui::InputText(label, b, sizeof b)) return false;
    v = b;
    return true;
}
std::string mhz(double hz) { char b[40]; snprintf(b, sizeof b, "%.4f MHz", hz / 1e6); return b; }

// Frequency row: the shown number, a typed one, steps. offset: where the signal is above the dial.
void frequency(AppState& a, double offsetHz, bool withPresets) {
    RigSettings& g = a.settings.rig;
    const RigStatus st = a.rig->status();
    const bool can = st.connected && st.canTune;
    ImGui::BeginDisabled(!can);
    static double typed = 0;
    static bool have = false;
    const double shown = rigShownHz(st.freqHz, offsetHz, g.centre);
    if (!have || !ImGui::IsAnyItemActive()) { typed = shown / 1e6; have = true; }
    ImGui::SetNextItemWidth(150);
    if (ImGui::InputDouble("MHz##rigfreq", &typed, 0, 0, "%.4f", ImGuiInputTextFlags_EnterReturnsTrue)) a.rig->setFreqAsync(rigDialFor(typed * 1e6, offsetHz, g.centre));
    static const struct { const char* n; double hz; } steps[] = {{"-1 kHz", -1000}, {"-100 Hz", -100}, {"+100 Hz", 100}, {"+1 kHz", 1000}};
    for (const auto& s : steps) { ImGui::SameLine(); if (ImGui::SmallButton(s.n)) a.rig->setFreqAsync(st.freqHz + s.hz); }
    if (withPresets) {
        for (size_t i = 0; i < g.presets.size(); i++) {
            if (i) ImGui::SameLine();
            ImGui::PushID((int)i);
            if (ImGui::SmallButton(g.presets[i].name.c_str())) a.rig->setFreqAsync(g.presets[i].hz);
            ImGui::PopID();
        }
    }
    ImGui::EndDisabled();
    if (!can) ImGui::TextDisabled("The frequency can be set with rigctld or flrig, when connected.");
}
}  // namespace

void drawRigTab(AppState& a) {
    RigSettings& g = a.settings.rig;
    a.rig->startIfChanged(g.config());
    const RigStatus st = a.rig->status();
    Panel& P = panel(a);
    const RigSignal sig = rigSignalNow(a, P);
    if (st.connected || a.tune.running() || sig.onAir) a.live = true;

    ImGui::SeparatorText("Connection");
    ImGui::SetNextItemWidth(200);
    ImGui::Combo("Control", &g.kind, kKindNames, 5);
    if (g.kind == 1 || g.kind == 2) {
        text("##righost", g.host, 160);
        ImGui::SameLine(); ImGui::SetNextItemWidth(80); ImGui::InputInt("##rigport", &g.port, 0, 0);
        ImGui::SameLine(); ImGui::TextDisabled("port 0: the usual one");
    }
    if (g.kind == 3 || g.kind == 4) text("Serial port", g.serialPort, 220);
    {
        const ImVec4 col = st.connected ? ImVec4(0.3f, 0.85f, 0.45f, 1.f) : g.kind == 0 ? ImVec4(0.6f, 0.6f, 0.6f, 1.f) : kWarn;
        ImGui::TextColored(col, "%s", g.kind == 0 ? "VOX: the radio keys itself from the sound." : st.connected ? "Connected" : st.error.empty() ? "Not connected" : st.error.c_str());
        ImGui::SameLine(); ImGui::TextDisabled("PTT: %s", st.ptt ? "ON, transmitting" : "off");
    }

    ImGui::SeparatorText("Frequency");
    if (st.connected && st.canTune) ImGui::Text("Radio: %s  %s", mhz(rigShownHz(st.freqHz, sig.centreHz, g.centre)).c_str(), st.mode.c_str());
    frequency(a, sig.centreHz, true);
    ImGui::Checkbox("Show the signal's centre instead of the dial", &g.centre);
    ImGui::SameLine(); ImGui::TextDisabled("(the signal sits %.0f Hz above the dial)", sig.centreHz);
    {
        ImGui::BeginDisabled(!(st.connected && st.canTune));
        int cur = -1;
        for (int i = 0; i < 7; i++) if (st.mode == kModes[i]) cur = i;
        ImGui::SetNextItemWidth(120);
        if (ImGui::BeginCombo("Mode", cur >= 0 ? kModes[cur] : st.mode.c_str())) {
            for (int i = 0; i < 7; i++) if (ImGui::Selectable(kModes[i], i == cur)) a.rig->setModeAsync(kModes[i]);
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
    }

    ImGui::SeparatorText("Tune");
    ImGui::SetNextItemWidth(120); ImGui::SliderFloat("Tone level", &g.tuneLevel, 0.01f, 1.f, "%.2f");
    ImGui::SetNextItemWidth(120); { float hz = (float)g.tuneHz; if (ImGui::SliderFloat("Tone Hz", &hz, 300, 3000, "%.0f")) g.tuneHz = hz; }
    ImGui::SetNextItemWidth(120); { float sec = (float)g.tuneSeconds; if (ImGui::SliderFloat("Seconds", &sec, 1, 60, "%.0f")) g.tuneSeconds = sec; }
    static std::string tuneMsg;
    if (!a.tune.running()) {
        if (ImGui::Button("Tune", ImVec2(120, 32))) { tuneMsg.clear(); if (!rigTuneStart(a, tuneMsg)) {} }
    } else if (ImGui::Button("Stop", ImVec2(120, 32))) a.tune.stop();
    if (!tuneMsg.empty() || a.tune.running() || !a.tune.result().empty()) ImGui::SameLine();
    if (!tuneMsg.empty()) ImGui::TextColored(kWarn, "%s", tuneMsg.c_str());
    else if (a.tune.running()) ImGui::TextUnformatted("Sending a steady tone...");
    else if (!a.tune.result().empty()) ImGui::TextUnformatted(a.tune.result().c_str());

    ImGui::SeparatorText("Meters");
    if (st.haveSwr) ImGui::Text("SWR %.2f", st.swr); else ImGui::TextDisabled("SWR: the radio does not say");
    if (st.havePower) { ImGui::SameLine(); ImGui::Text("   Power %.0f %%", st.power * 100); }
    ImGui::Text("Level"); ImGui::SameLine();
    ImGui::ProgressBar(a.rigMeter->load(), ImVec2(240, 14), "");
    if (const std::string wm = rigWidthMessage(sig.widthHz); !wm.empty() && P.set.toRig) ImGui::TextColored(kWarn, "%s", wm.c_str());

    ImGui::SeparatorText("Sound card");
    ImGui::TextDisabled("Output to the radio: set it in Broadcast, Advanced.");
    ImGui::SetNextItemWidth(260); ImGui::SliderFloat("Output level", &g.level, 0.05f, 1.f, "%.2f");
    text("Output sound card (empty: the system's)", g.audioDevice, 260);
    text("Input sound card (empty: the system's)", g.inputDevice, 260);
}

void drawCardListen(AppState& a) {
    static CardListener card;
    static std::string msg;
    RigSettings& g = a.settings.rig;
    if (!ImGui::CollapsingHeader("Radio sound card (KAAL-HF)")) return;
    ImGui::TextDisabled("Listen to a radio's audio on a sound card. Tune the radio so the KAAL-HF channel starts at the dial.");
    if (!card.running()) {
        if (ImGui::Button("Start listening##card")) {
            msg.clear();
            if (a.mute) msg = "Muted: the sound card is not opened.";
            else card.start(g.inputDevice, true, msg);
        }
    } else if (ImGui::Button("Stop listening##card")) card.stop();
    if (card.running()) a.live = true;
    if (!msg.empty()) ImGui::TextColored(kWarn, "%s", msg.c_str());
    a.rig->startIfChanged(g.config());
    if (a.rig->status().connected) { ImGui::Text("Radio dial:"); ImGui::SameLine(); frequency(a, 0, false); }
    if (card.running() || card.finished()) {
        const AutoView v = card.view();
        ImGui::ProgressBar(card.peak(), ImVec2(200, 12), "");
        if (v.hf.on) ImGui::Text("KAAL-HF: %s, %.0f dB", v.hf.speed.c_str(), (double)v.hf.snrDb); else ImGui::TextDisabled("Searching for KAAL-HF...");
        drawHfReceived(v.hf);
    }
}

}  // namespace kaalapp
