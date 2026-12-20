// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the panels. Plain English texts, no translations (this program is not part of the main app's catalogues). The KAAL transmit
// choices are the ones of the main app's KAAL panel (app/kaal/kaal_ui.cpp).
#include "app_log.h"
#include "ui.h"
#include "file_dialog.h"
#include "rx_panel.h"
#include "rig_ui.h"
#include "kams_ui.h"
#include "slot_ui.h"
#include "dect2/audio/audioin.h"
#include "dect2/common/incognito.h"
#include "dect2/common/u8file.h"
#include "net/tcp_client.h"
#include "imgui.h"
#include "release/about.h"   // after imgui.h: drawAbout() exists only where ImGui is included
#include <algorithm>
#include <atomic>
#include <thread>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "christmas.h"
#include "update_check.h"
#include "updater.h"
#include "kaalm_tx_panel.h"
#include "remote_ui.h"

namespace kaalapp {

void drawKaalmTx(AppState& s);   // kaalm_tx_ui.cpp

namespace {

std::string settingsPath() { return configDir() + "/settings.txt"; }

// InputText on a std::string with a character limit
bool inputStr(const char* label, std::string& v, size_t maxChars, float width, ImGuiInputTextFlags flags = 0) {
    char b[600];
    snprintf(b, sizeof b, "%s", v.c_str());
    ImGui::SetNextItemWidth(width);
    if (!ImGui::InputText(label, b, std::min(sizeof b, maxChars + 1), flags)) return false;
    v = b;
    return true;
}

}  // namespace

namespace {

std::string testMsg;
bool testOk = false;
std::atomic<int> testState{0};   // 0 idle, 1 connecting, 2 connected, 3 not connected: the connect (up to 3 s) never runs on the window thread
void takeLinkTest() {
    const int st = testState.load();
    if (st >= 2) { testOk = st == 2; testMsg = testOk ? "Connected" : "Not connected"; testState = 0; }
    else if (st == 1) { testMsg = "Testing..."; testOk = false; }
}

void linkTab(AppState& s) {
    LinkConfig& l = s.settings.link;
    ImGui::BeginDisabled(s.tx.running());
    inputStr("Host", l.host, 120, 260);
    ImGui::SetNextItemWidth(120); ImGui::InputInt("Port", &l.port, 0, 0);
    ImGui::Checkbox("Match to signal (music page)", &l.matchSignal);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The music page picks the smallest usual rate (48000, 96000, 192000, 384000, 768000, 1000000 Hz) that carries the chosen signal and shows it. Set SimTX's Bandwidth to the number shown. Untick to use the rate below.");
    ImGui::SetNextItemWidth(160); ImGui::InputDouble("Link sample rate (Hz)", &l.sampleRateHz, 0, 0, "%.0f");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("The sample rate of the signal sent to the transmitter program. A wide signal needs a faster link: 96000 carries about 86 kHz, 192000 about 173 kHz. The transmitter program must be set to the same rate.");
    ImGui::EndDisabled();
    if (ImGui::SmallButton("48000")) l.sampleRateHz = 48000;
    ImGui::SameLine(); if (ImGui::SmallButton("96000")) l.sampleRateHz = 96000;
    ImGui::SameLine(); if (ImGui::SmallButton("192000")) l.sampleRateHz = 192000;
    ImGui::SameLine(); if (ImGui::SmallButton("250000")) l.sampleRateHz = 250000;
    ImGui::SameLine(); if (ImGui::SmallButton("1000000")) l.sampleRateHz = 1e6;
    ImGui::Spacing();
    ImGui::BeginDisabled(s.tx.running());
    takeLinkTest();
    if (ImGui::Button("Test connection")) startLinkTest(l);
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Start the transmitter program first, then check that this program can reach it.");
    ImGui::SameLine();
    if (const std::string p = l.problem(); !p.empty()) ImGui::TextColored(ImVec4(1.f, 0.55f, 0.4f, 1.f), "%s", p.c_str());
    else if (s.tx.running()) ImGui::Text("%s", s.tx.status().c_str());
    else if (!testMsg.empty()) ImGui::TextColored(testOk ? ImVec4(0.4f, 0.9f, 0.5f, 1.f) : ImVec4(1.f, 0.55f, 0.4f, 1.f), "%s", testMsg.c_str());
    else ImGui::TextDisabled("Not tested");
}

void settingsTab(AppState& s) {
    ImGui::SeparatorText("Look");
    ImGui::SetNextItemWidth(200);
    ImGui::SliderInt("Text size (%)", &s.settings.uiScalePercent, 75, 200);
    {
        static const char* kThemes[] = {"On", "Still", "Off"};
        int pick = (int)christmas::motionOf(s.settings.serviceThemes);
        ImGui::SetNextItemWidth(200);
        if (ImGui::Combo("Service themes", &pick, kThemes, 3)) s.settings.serviceThemes = pick + 1;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("A service can ask for a look of its own, such as Christmas, while you listen to it. Still shows it without movement.");
    }
    ImGui::Spacing();
    ImGui::SeparatorText("Updates and remote control");
    ImGui::Checkbox("Tell me when a new version is out", &s.settings.checkUpdates);
    ImGui::Checkbox("Let OnAir use this app's modes", &s.settings.kaLink);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("OnAir (on this computer only) can then listen to and send every kind of signal of this app, with no extra setup. Needs OnAir 5.4 or newer.");
    drawRemoteSettings(s);
    if (s.expandAll) ImGui::SetNextItemOpen(true);
    if (ImGui::CollapsingHeader("Advanced")) {
        ImGui::TextDisabled("Settings file: %s", settingsPath().c_str());
        if (!logPath().empty()) {
            ImGui::TextDisabled("Log file: %s", logPath().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy path##log")) ImGui::SetClipboardText(logPath().c_str());
        }
    }
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("About and credits", ImGuiTreeNodeFlags_DefaultOpen)) release::drawAbout();
}

}  // namespace

void drawLinkSettings(AppState& s) { linkTab(s); }

int linkTestState() { return testMsg.empty() ? 0 : testOk ? 1 : 2; }
bool linkTestRunning() { takeLinkTest(); return testState.load() == 1; }
void startLinkTest(const LinkConfig& l) {
    if (testState.load() != 0) return;
    testState = 1;
    std::thread([host = l.host, port = l.port] {
        std::string err;
        const dect2::sock_t c = dect2::tcpConnect(host, port, 3000, err);
        const bool ok = c != dect2::kBadSock;
        if (ok) dect2::sockClose(c);
        testState = ok ? 2 : 3;
    }).detach();
}

void loadSettings(AppState& s) {
    std::ifstream f(settingsPath());
    std::stringstream b;
    b << f.rdbuf();
    s.settings = Settings::parse(b.str());
}

void drawUi(AppState& s) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::Begin("onair-kaal", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    if (s.tx.running()) s.live = true;
    remoteTick(s);
    // --tab: 0 Broadcast, 1 Broadcast on its radio settings, 2 Listen, 3 Settings, 4 Radio, 5 Chat
    auto sel = [&](bool on) { return on ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None; };
    if (const std::string v = newerRelease(); !v.empty()) {
        const update::Status u = update::status();
        ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1.f), "OnAir KAAL %s is out.", v.c_str());
        ImGui::SameLine();
        if (!update::canUpdate()) {   // a build folder or a place this copy may not change: the release page, as before
            if (ImGui::SmallButton("Download it")) openInBrowser(kReleasesPage);
        } else if (u.state == update::State::Idle) {
            if (ImGui::SmallButton("Update")) update::startDownload(v);
        } else if (u.state == update::State::Downloading) {
            s.live = true;
            if (u.progress > 0) ImGui::TextDisabled("Downloading... %d %%", (int)(u.progress * 100 + 0.5)); else ImGui::TextDisabled("Downloading...");
        } else if (u.state == update::State::Verifying) {
            s.live = true;
            ImGui::TextDisabled("Checking the download...");
        } else if (u.state == update::State::Ready) {
            ImGui::TextUnformatted("Ready.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Restart to update") && update::startInstall()) s.quit = true;
        } else {
            ImGui::TextColored(ImVec4(1.f, 0.6f, 0.4f, 1.f), "%s", u.message.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Try again")) update::startDownload(v);
            ImGui::SameLine();
            if (ImGui::SmallButton("Download page")) openInBrowser(kReleasesPage);
        }
    }
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Listen", nullptr, sel(s.startTab == 2))) { drawRxPanel(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Broadcast", nullptr, sel(s.startTab == 0 || s.startTab == 1))) { drawKaalmTx(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Radio", nullptr, sel(s.startTab == 4))) { drawRigTab(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Chat", nullptr, sel(s.startTab == 5))) { drawKams(s); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Settings", nullptr, sel(s.startTab == 3))) { settingsTab(s); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    s.startTab = -1;   // the tab asked for at the start is selected once
    ImGui::End();
    // Turning the whole settings file into text and writing it every frame cost CPU and, while a slider was dragged, a disk write per frame:
    // look twice a second, never in the middle of a drag, and once more when the app closes (saveSettingsNow).
    static double checkedAt = -1;
    const double t = ImGui::GetTime();
    if (checkedAt < 0 || (t - checkedAt >= 0.5 && !ImGui::IsMouseDown(ImGuiMouseButton_Left))) { checkedAt = t; saveSettingsNow(s); }
}

void saveSettingsNow(AppState& s) {
    s.settings.sanitize();
    static std::string saved;
    const std::string now = s.settings.text();
    if (now != saved) {   // save when something changed (the first check only remembers the loaded settings)
        if (!saved.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(configDir(), ec);
            // written beside it and renamed over it: a crash or a full disk in the middle of a save left an empty settings file
            const std::string tmp = settingsPath() + ".tmp";
            bool ok;
            { dect2::SaveStream f(dect2::u8file(tmp)); f << now; f.flush(); ok = f.good(); }
            if (ok) std::filesystem::rename(dect2::u8file(tmp), dect2::u8file(settingsPath()), ec);
            if (!ok || ec) { std::filesystem::remove(dect2::u8file(tmp), ec); return; }   // tried again at the next check
        }
        saved = now;
    }
}

}  // namespace kaalapp
