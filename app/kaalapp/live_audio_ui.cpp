// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the live input widget (drawLiveInput), drawn inside the KAAL-M panel when a slot's source is "Live input". Plain English texts.
#include "app_state.h"
#include "kaalm_tx_panel.h"
#include "live_audio_source.h"
#include "dect2/audio/audioin.h"
#include "dect2/common/incognito.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace kaalapp {

void drawLiveInput(AppState& s, int station);

namespace {
struct LiveUi {
    LiveSettings set;
    LiveAudioSource src;
    std::vector<dect2::AudioInputDevice> devs;
    std::string msg, saved, tried;   // tried: the device the last automatic start was for
    bool started = false;
    bool loaded = false, listed = false;
};
// every station has its own input and its own settings; station 1 keeps the file name it always had
std::string path(int i) { return configDir() + (i == 0 ? std::string("/kaalm_live.txt") : "/kaalm_live" + std::to_string(i + 1) + ".txt"); }
void apply(LiveUi& u) {
    u.set.sanitize();
    u.src.setGainDb(u.set.gainDb);
    u.src.setStereo(u.set.stereo);
    u.src.setMonitor(u.set.monitor);
    u.src.setGate(u.set.gate, u.set.gateDb);
}
LiveUi& U(int i) {
    static LiveUi all[8];
    LiveUi& u = all[i];
    if (!u.loaded) {
        u.loaded = true;
        std::ifstream f(path(i));
        if (f) { std::ostringstream b; b << f.rdbuf(); u.set = LiveSettings::parse(b.str()); }
        u.saved = u.set.text();
        apply(u);
    }
    return u;
}
}  // namespace

LiveAudioSource& liveInput(int station) { return U(station).src; }
std::string liveInputDevice(int station) { return U(station).set.device; }

const LiveSettings& liveInputSettings(int station) { return U(station).set; }

static void saveLiveInput(LiveUi& u, int station) {
    const std::string now = u.set.text();
    if (now == u.saved) return;
    dect2::SaveStream(path(station)) << now;
    u.saved = now;
}

bool setLiveInputSettings(AppState& s, int station, const LiveSettings& k, std::string& err) {
    LiveUi& u = U(station);
    const std::string was = u.set.device;
    u.set = k;
    apply(u);
    if (u.set.device != was && !s.mute && u.src.capturing()) {   // in use: the sound comes from the new one at once
        u.started = true;
        u.tried = u.set.device;
        u.msg.clear();
        if (!u.src.startCapture(u.set.device, err)) {
            std::string e;
            u.set.device = u.tried = was;
            u.src.startCapture(was, e);
            return false;
        }
    }
    saveLiveInput(u, station);
    return true;
}

void stopLiveInput(int station) { U(station).src.stopCapture(); U(station).started = false; }

void drawLiveInput(AppState& s, int station) {
    LiveUi& u = U(station);
    LiveSettings& k = u.set;
    LiveAudioSource& src = u.src;
    if (!u.listed) {
        u.listed = true;
        if (!s.mute) u.devs = dect2::listAudioInputs();   // the list needs no microphone permission; nothing is opened here
    }
    std::string cur = "Default input";
    for (const auto& d : u.devs) if (d.id == k.device && !d.name.empty()) cur = d.name;
    ImGui::SetNextItemWidth(320);
    if (ImGui::BeginCombo("Input device", cur.c_str())) {
        if (ImGui::Selectable("Default input", k.device.empty())) k.device.clear();
        for (const auto& d : u.devs) {
            if (d.id.empty()) continue;
            if (ImGui::Selectable(d.name.c_str(), d.id == k.device)) k.device = d.id;
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Refresh") && !s.mute) { u.devs = dect2::listAudioInputs(); u.started = false; }   // also tries the input again

    ImGui::SetNextItemWidth(220);
    ImGui::SliderFloat("Gain (dB)", &k.gainDb, -20.f, 20.f, "%+.1f");
    ImGui::SameLine();
    ImGui::Checkbox("Stereo", &k.stereo);
    ImGui::SameLine();
    ImGui::Checkbox("Monitor", &k.monitor);
    ImGui::Checkbox("Noise gate", &k.gate);
    if (k.gate) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        ImGui::SliderFloat("Threshold (dBFS)", &k.gateDb, -80.f, -10.f, "%.0f");
    }
    apply(u);

    // The input runs while this panel shows (and goes on air with "Start broadcasting"). It is opened again when another device is chosen.
    if (!s.mute && (!u.started || u.tried != k.device)) {
        u.started = true;
        u.tried = k.device;
        u.msg.clear();
        src.startCapture(k.device, u.msg);
    }
    if (s.mute) u.msg = "the audio input is off (--mute)";

    const LiveLevel lv = src.level();
    char t[64];
    snprintf(t, sizeof t, "peak %.0f dBFS, rms %.0f dBFS", lv.peakDb, lv.rmsDb);
    ImGui::ProgressBar(std::max(0.f, std::min(1.f, (lv.peakDb + 60.f) / 60.f)), ImVec2(260, 0), t);
    ImGui::SameLine();
    if (lv.clip) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "CLIP");
        if (ImGui::IsItemClicked()) src.clearClip();
    } else ImGui::TextDisabled("no clip");
    ImGui::TextDisabled("Delay from input to air about %.1f s (the transmitter gathers a few seconds before sending), %llu underruns, %llu dropped frames.",
                        src.liveDelaySeconds(), (unsigned long long)src.underruns(), (unsigned long long)src.overruns());
    if (!u.msg.empty()) ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_PlotHistogram), "%s", u.msg.c_str());

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) saveLiveInput(u, station);   // not on every frame of a slider drag (it rewrote the file 30 times a second)
}

}  // namespace kaalapp
