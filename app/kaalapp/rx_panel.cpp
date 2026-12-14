// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "data_link.h"
#include "rx_panel.h"
#include "app_state.h"
#include "../gfx/waterfall.h"
#include "app_state.h"
#include "kaal_style.h"
#include "auto_rx.h"
#include "settings.h"
#include "kaalm_rx_ui.h"
#include "christmas.h"
#include "rx_view.h"
#include "perf_timers.h"
#include "station_view.h"
#include "overview_ui.h"
#include "shared_audio.h"
#include "../ui/freq_digits.h"
#include "dect2/kaal/kaal_rtl_input.h"
#include "imgui.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <string>
#include <vector>

namespace {

struct Rx {
    std::shared_ptr<kaalapp::DataOutputs> data = std::make_shared<kaalapp::DataOutputs>();
    dect2::KaalRtlInput in;
    dect2::KaalRtlConfig cfg;
    dect2::KaalRtlStatus st;
    dect2::KaalDecoderStatus last;
    std::vector<float> spec;
    uint64_t specSeq = 0;
    Waterfall wf;
    bool wfReady = false;
    gfx::Backend* backend = nullptr;
    char host[128] = "127.0.0.1";   // the rtl_tcp server: yours (rtl_tcp -a ADDRESS) or any you may use
    int port = 1234;
    double mhz = 144.8;
    float gain = 30.f, ppm = 0.f, volume = 0.8f;
    bool muted = false;
    int slot = -1;
    std::string msg;
    double stepKhz = 12.5;
    float zoom = 1.f;
    bool reconnect = false;   // the sample rate changed while connected
    bool autoTried = false;
    bool addrLoaded = false;   // the server address was taken from the settings
    kaalapp::AutoReceiver* autoRx = nullptr;   // the decoder inside `in` when the single receiver is on
    kaalapp::AutoView view;
    std::shared_ptr<const kaalapp::AutoView> viewSnap;   // the snapshot `view` was copied from
    bool record = false;
    double connectedAt = -1;   // ImGui time of the Connect; ONAIR_KAAL_LOG_LOCK=1 logs the lock time from it
    bool lockLogged = false;
    bool postInit = false;   // the settings that need the live link (recording folder, volume) went to the decoder after the connect finished
    bool lowHint = false;   // the typed frequency was below the tuner range and neither direct sampling nor an upconverter is set
    std::vector<kaalapp::StationView> stations;   // only the developer demo (ONAIR_KAALM_DEMO=4) fills it
};
Rx& R() { static Rx r; return r; }

// Connects with the one decoder that finds out by itself what is on air. The connect itself runs on a worker thread (KaalRtlInput::connectAsync): the window
// never waits for the network, poll() sees the result.
bool startRx(Rx& r, kaalapp::AppState& a, std::string& e) {
    r.autoRx = nullptr; r.stations.clear(); r.view = kaalapp::AutoView(); r.viewSnap.reset();
    kaalapp::SharedAudio::instance().setSource(nullptr);
    auto d = std::make_unique<kaalapp::AutoReceiver>();
    d->setAsync(true);
    r.data->clear();
    d->setDataSink([out = r.data](int service, const std::vector<uint8_t>& bytes) { out->deliver(service, bytes); });
    r.autoRx = d.get();
    r.in.setDecoder(std::move(d));
    r.cfg.sampleRate = a.settings.rx.sampleRateHz;
    r.cfg.host = r.host; r.cfg.port = r.port; r.cfg.freqHz = r.mhz * 1e6; r.cfg.gainDb = r.gain; r.cfg.ppm = r.ppm;
    r.cfg.directSampling = a.settings.rx.directSampling; r.cfg.upconverterHz = a.settings.rx.upconverterMhz * 1e6;
    (void)e;
    r.postInit = false;
    r.connectedAt = ImGui::GetTime(); r.lockLogged = false;
    r.in.connectAsync(r.cfg);
    return true;
}

// Once per connect, on the first frame that sees it finished.
void afterConnect(Rx& r) {
    r.postInit = true;
    std::error_code ec;
    const std::string dir = kaalapp::configDir() + "/recordings";
    std::filesystem::create_directories(dir, ec);
    if (r.autoRx) r.autoRx->setRecordDir(dir);
    r.record = false;
    r.in.decoder().setVolume(r.volume); r.in.decoder().setMuted(r.muted); r.in.decoder().setPlaySlot(r.slot);
}

void tune(Rx& r) {
    std::string e;
    if (r.in.connected() && !r.in.setFrequency(r.mhz * 1e6, e)) r.msg = e;
}

void spectrumAndWaterfall(Rx& r, const kaalapp::AppState& app, float height) {
    rxview::In in;
    in.spec = &r.spec; in.wf = r.wfReady ? &r.wf : nullptr;
    in.centreHz = r.mhz * 1e6; in.spanHz = r.in.config().sampleRate; in.bwHz = r.view.bandwidthHz > 0 ? r.view.bandwidthHz : r.view.detectedWidthHz > 0 ? r.view.detectedWidthHz : rxview::channelBandwidthHz(app.settings);   // the real width of the locked signal (up to 46 kHz for the wide variants)
    in.boxHz = rxview::captureBoxHz(in.bwHz);
    in.cfoHz = r.last.cfoHz; in.stepHz = r.stepKhz * 1e3; in.state = r.in.connected() ? r.last.state : 0;
    in.minDb = r.wf.minDb; in.maxDb = r.wf.maxDb; in.height = height; in.zoom = r.zoom;
    const rxview::Out o = rxview::draw(in);
    if (o.tune) { r.mhz = std::min(2000.0, std::max(0.001, o.newHz / 1e6)); tune(r); }
    if (o.zoomChanged) r.zoom = o.newZoom;
}

void poll(Rx& r) {
    if (r.in.link() == dect2::KaalRtlInput::Link::Failed) {   // the worker could not connect: the reason in plain words
        r.msg = r.in.linkMessage(); r.autoRx = nullptr; r.view = kaalapp::AutoView(); r.viewSnap.reset();
        r.in.acknowledgeFailure();
    }
    if (r.in.connected() && !r.postInit) afterConnect(r);
    r.st = r.in.status();
    if (!r.in.connected()) {
        r.stations.clear();
        r.view = kaalapp::AutoView(); r.viewSnap.reset();
        if (kaalapp::AutoReceiver* d = kaalapp::kaalmRxDemo()) { r.view = d->view(); kaalapp::kaalmRxDemoSkip(r.view); r.stations = kaalapp::kaalmRxDemoStations(); }   // developer: synthetic broadcast, no radio
        return;
    }
    if (r.autoRx) {   // the receiver publishes a new snapshot a few times a second: copy it (pictures, lyrics, guide) only then, not every frame
        std::shared_ptr<const kaalapp::AutoView> sp = r.autoRx->viewShared();
        if (sp && sp != r.viewSnap) { r.view = *sp; r.viewSnap = std::move(sp); }
    }
    const dect2::KaalDecoderStatus& s = r.st.rx;
    r.last = s;
    if (s.state == 2 && !r.lockLogged && std::getenv("ONAIR_KAAL_LOG_LOCK")) {   // developer: time to lock for the end-to-end checks
        r.lockLogged = true;
        fprintf(stderr, "onair-kaal: locked %.1f s after the app started, %.1f s after Connect, snr %.1f dB\n", ImGui::GetTime(), ImGui::GetTime() - r.connectedAt, (double)s.snrDb);
    }
    uint64_t seq = r.specSeq;
    KAAL_PERF("rx poll: spectrum+wf");
    if (r.in.spectrum(r.spec, seq)) {   // straight into r.spec (it keeps its storage): a new frame only when the input made one
        r.specSeq = seq;
        if (r.wfReady) {
            r.wf.fitRange(r.spec, r.wf.filled == 0);
            r.wf.offer(r.spec, ImGui::GetTime());
        }
    }
}

}  // namespace

void rxPanelSetBackend(gfx::Backend* b) { R().backend = b; kaalapp::kaalmRxSetBackend(b); }

void rxPanelShutdown() { R().in.disconnect(); kaalapp::kaalmRxDemoStop(); }

void drawRxPanel(kaalapp::AppState& a) {
    Rx& r = R();
    kaalapp::RxSettings& rs = a.settings.rx;
    // No limit here: the server (a real radio or a simulator) decides what it can tune.
    const double lo = 0.001, hi = 2000.0;
    if (r.backend && !r.wfReady) { r.wf.init(r.backend); r.wfReady = true; }
    if (!r.addrLoaded) {   // the server used last time: nobody wants to type it again at every start
        r.addrLoaded = true;
        snprintf(r.host, sizeof r.host, "%s", rs.host.c_str());
        r.port = rs.port;
    }
    if (const char* ac = std::getenv("ONAIR_KAAL_RX_CONNECT"); ac && !r.in.connected() && !r.autoTried) {   // developer: connect at once to host:port (screenshots)
        r.autoTried = true;
        std::string h = ac; const size_t c = h.find(':');
        if (c != std::string::npos) { r.port = atoi(h.c_str() + c + 1); h.resize(c); }
        snprintf(r.host, sizeof r.host, "%s", h.c_str());
        std::string e; r.msg = startRx(r, a, e) ? "" : e;
    }
    { KAAL_PERF("rx poll"); poll(r); }
    if (r.reconnect && r.in.link() == dect2::KaalRtlInput::Link::Idle) { r.reconnect = false; std::string e; r.msg = startRx(r, a, e) ? "" : e; }
    if (r.reconnect) a.live = true;
    KAAL_PERF("rx panel (all)");
    const bool on = r.in.connected();
    const dect2::KaalRtlInput::Link lnk = r.in.link();
    const bool busy = lnk == dect2::KaalRtlInput::Link::Connecting || lnk == dect2::KaalRtlInput::Link::Disconnecting;
    if (on || kaalapp::kaalmRxDemo()) a.live = true;   // the spectrum and the waterfall move by themselves
    const dect2::KaalDecoderStatus& s = r.last;
    const int stIdx = !on || s.state < 0 || s.state > 2 ? 0 : s.state;

    // Radio on top, the services of the signal on the left, what you came for in the middle, sound controls at the bottom.
    ImGui::BeginChild("##rxpanel", ImVec2(0, 0), false);
    const std::vector<kaalapp::overview::Row> rows = kaalapp::overview::buildRows(kaalapp::overview::groupsFor(r.view, r.stations), kaalapp::overview::kMaxServices);
    auto applyPick = [&](int slot, int stationId) {   // a channel was clicked: its slot
        if (on && slot != r.view.selected) r.in.decoder().setPlaySlot(slot);
        else if (!on && (stationId < 0 || stationId == 1) && slot != r.view.selected) { if (kaalapp::AutoReceiver* d = kaalapp::kaalmRxDemo()) d->setPlaySlot(slot); }
    };
    const float pageW = ImGui::GetContentRegionAvail().x;
    kaalapp::christmas::begin(r.view.kind != kaalapp::AutoKind::Searching && r.view.theme == dect2::kaalm::ServiceTheme::Christmas, kaalapp::christmas::motionOf(a.settings.serviceThemes));
    if (kaalapp::christmas::amount() > 0) a.live = true;
    // connection row: host, port, connect, status dot
    ImGui::BeginDisabled(on || busy);
    ImGui::SetNextItemWidth(150);
    ImGui::InputText("##host", r.host, sizeof r.host);
    ImGui::SameLine(); ImGui::SetNextItemWidth(70);
    ImGui::InputInt("##port", &r.port, 0, 0);
    ImGui::EndDisabled();
    if (rs.host != r.host) rs.host = r.host;   // saved with the other settings
    rs.port = r.port;
    ImGui::SameLine();
    if (busy) {
        ImGui::BeginDisabled();
        ImGui::Button(lnk == dect2::KaalRtlInput::Link::Connecting ? "Connecting..." : "Disconnecting...");
        ImGui::EndDisabled();
    } else if (!on) {
        if (ImGui::Button("Connect")) {
            std::string e;
            r.msg = startRx(r, a, e) ? "" : e;
        }
    } else if (ImGui::Button("Disconnect")) { r.in.disconnectAsync(); r.autoRx = nullptr; r.view = kaalapp::AutoView(); r.viewSnap.reset(); r.postInit = false; }
    {
        const ImU32 dot = !on ? IM_COL32(130, 130, 130, 255) : stIdx == 2 ? IM_COL32(70, 220, 120, 255) : IM_COL32(240, 190, 60, 255);
        ImGui::SameLine();
        const ImVec2 q = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(q.x + 8, q.y + ImGui::GetFrameHeight() * 0.5f), 6.f, dot);
        ImGui::Dummy(ImVec2(18, ImGui::GetFrameHeight()));
        ImGui::SameLine();
        if (!r.msg.empty()) ImGui::TextColored(ImVec4(1.f, 0.6f, 0.3f, 1.f), "%s", r.msg.c_str());
        else ImGui::TextDisabled("%s", busy ? (lnk == dect2::KaalRtlInput::Link::Connecting ? "Connecting..." : "Disconnecting...") : !r.st.message.empty() ? r.st.message.c_str() : on ? "Connected" : "Not connected");
    }

    // frequency readout: big digits (the main app's digit style), arrows over and under each digit, the wheel on a digit, click to type
    {
        long long hz = (long long)(r.mhz * 1e6 + 0.5);
        ImFont* big = kaalapp::bigFont();
        static bool typing = false, typeFocus = false;
        static float wheelAcc = 0.f;
        static int cur = -1;   // the typing cursor: the digit a number key replaces (follows the mouse, then moves right by itself)
        ImGui::TextDisabled("Frequency");
        if (big) ImGui::PushFont(big, 34.f);
        const float cw = ImGui::CalcTextSize("0").x + 6.f, dotW = ImGui::CalcTextSize(".").x + 4.f, th = ImGui::GetTextLineHeight();
        if (big) ImGui::PopFont();
        const int first = 3, last = 10;   // places 10^9 (1000 MHz) down to 10^2 (100 Hz): 0.0001 MHz
        const float arrowH = 14.f, pad = 8.f, unitW = ImGui::CalcTextSize("MHz").x + 10.f;
        const float boxW = pad * 2 + (float)(last - first + 1) * cw + dotW + unitW, boxH = pad * 2 + th + arrowH * 2;
        const ImVec2 o = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(o, ImVec2(o.x + boxW, o.y + boxH), IM_COL32(16, 18, 26, 255), 6.f);
        dl->AddRect(o, ImVec2(o.x + boxW, o.y + boxH), IM_COL32(120, 130, 160, 255), 6.f, 0, 1.5f);
        if (typing) {
            ImGui::SetCursorScreenPos(ImVec2(o.x + pad, o.y + boxH * 0.5f - ImGui::GetFrameHeight() * 0.5f));
            ImGui::SetNextItemWidth(boxW - pad * 2);
            const bool wasFocus = typeFocus;
            if (typeFocus) { ImGui::SetKeyboardFocusHere(); typeFocus = false; }
            double v = r.mhz;
            if (ImGui::InputDouble("##typemhz", &v, 0, 0, "%.4f", ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)) {
                r.mhz = std::min(hi, std::max(lo, v)); tune(r); typing = false;
            } else if (!wasFocus && !ImGui::IsItemActive()) typing = false;
            if (ImGui::IsKeyPressed(ImGuiKey_Escape)) typing = false;
        } else {
            float x = o.x + pad;
            const float ty = o.y + pad + arrowH, mx = ImGui::GetIO().MousePos.x, my = ImGui::GetIO().MousePos.y;
            const bool inBox = mx >= o.x && mx < o.x + boxW && my >= o.y && my < o.y + boxH;
            if (inBox && cur >= first && !ImGui::GetIO().WantTextInput) {
                for (int k = 0; k < 10; k++)
                    if (ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_0 + k), false) || ImGui::IsKeyPressed((ImGuiKey)(ImGuiKey_Keypad0 + k), false)) {
                        const fdigits::TypeResult t = fdigits::typeOver(hz, cur, k, first, last);
                        r.mhz = fdigits::applyMhz(t.hz, 0, lo, hi); tune(r); hz = (long long)(r.mhz * 1e6 + 0.5); cur = t.next;
                    }
                if (ImGui::IsKeyPressed(ImGuiKey_Backspace) || ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) cur = fdigits::moveCursor(cur, -1, first, last);
                if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) cur = fdigits::moveCursor(cur, 1, first, last);
            }
            if (!inBox) cur = -1;
            for (int i = first; i <= last; i++) {
                if (i == first + 4) x += dotW;   // the decimal point sits after the 10^6 place
                const long long place = fdigits::placeOf(i);
                ImGui::PushID(i);
                const bool leading = i < first + 3 && hz < place;   // leading zeros of the integer part are dimmed
                ImGui::SetCursorScreenPos(ImVec2(x, o.y + pad));
                if (ImGui::InvisibleButton("up", ImVec2(cw, arrowH))) { r.mhz = fdigits::applyMhz(hz, place, lo, hi); tune(r); }
                const bool upH = ImGui::IsItemHovered();
                ImGui::SetCursorScreenPos(ImVec2(x, ty + th));
                if (ImGui::InvisibleButton("dn", ImVec2(cw, arrowH))) { r.mhz = fdigits::applyMhz(hz, -place, lo, hi); tune(r); }
                const bool dnH = ImGui::IsItemHovered();
                const bool over = mx >= x && mx < x + cw && my >= o.y + pad && my < o.y + boxH - pad;
                if (over && (ImGui::GetIO().MouseDelta.x != 0.f || ImGui::GetIO().MouseDelta.y != 0.f || cur < first)) cur = i;
                if (inBox && cur == i) dl->AddRectFilled(ImVec2(x, ty + th + 1.f), ImVec2(x + cw, ty + th + 4.f), IM_COL32(90, 170, 255, 255));
                const float cx = x + cw * 0.5f;
                dl->AddTriangleFilled(ImVec2(cx - 5, o.y + pad + arrowH - 3), ImVec2(cx + 5, o.y + pad + arrowH - 3), ImVec2(cx, o.y + pad + 2), upH ? IM_COL32(255, 255, 255, 255) : IM_COL32(120, 130, 160, 255));
                dl->AddTriangleFilled(ImVec2(cx - 5, ty + th + 3), ImVec2(cx + 5, ty + th + 3), ImVec2(cx, ty + th + arrowH - 2), dnH ? IM_COL32(255, 255, 255, 255) : IM_COL32(120, 130, 160, 255));
                if (over && ImGui::GetIO().MouseWheel != 0.f) {
                    const int k = fdigits::wheelSteps(wheelAcc, ImGui::GetIO().MouseWheel);
                    if (k) { r.mhz = fdigits::applyMhz(hz, (long long)k * place, lo, hi); tune(r); hz = (long long)(r.mhz * 1e6 + 0.5); }
                }
                char d[2] = {(char)('0' + fdigits::digitAt(hz, i)), 0};
                if (big) ImGui::PushFont(big, 34.f);
                dl->AddText(ImVec2(x + (cw - ImGui::CalcTextSize(d).x) * 0.5f, ty), leading ? IM_COL32(110, 115, 130, 255) : IM_COL32(235, 240, 250, 255), d);
                if (big) ImGui::PopFont();
                ImGui::PopID();
                x += cw;
            }
            if (big) ImGui::PushFont(big, 34.f);
            dl->AddText(ImVec2(o.x + pad + 4.f * cw + 2.f, ty), IM_COL32(235, 240, 250, 255), ".");
            if (big) ImGui::PopFont();
            dl->AddText(ImVec2(x + 6.f, ty + th * 0.5f - ImGui::GetTextLineHeight() * 0.5f), IM_COL32(170, 180, 200, 255), "MHz");
            ImGui::SetCursorScreenPos(ImVec2(x, ty));
            if (ImGui::InvisibleButton("##typeit", ImVec2(unitW, th))) { typing = true; typeFocus = true; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to type a frequency");
        }
        ImGui::SetCursorScreenPos(o);
        ImGui::Dummy(ImVec2(boxW, boxH));
        ImGui::SameLine(0, 16);
        {   // the step: used by a click, the wheel and the ghost box on the spectrum
            static const double kStepsKhz[] = {0.1, 0.5, 1, 2.5, 5, 6.25, 8.33, 10, 12.5, 25, 50, 100};
            ImGui::BeginGroup();
            ImGui::TextDisabled("Step");
            ImGui::SetNextItemWidth(110);
            if (ImGui::BeginCombo("##step", fdigits::stepText(r.stepKhz * 1e3).c_str())) {
                for (double k : kStepsKhz) if (ImGui::Selectable(fdigits::stepText(k * 1e3).c_str(), std::fabs(k - r.stepKhz) < 0.005)) r.stepKhz = k;
                ImGui::EndCombo();
            }
            ImGui::TextDisabled("Click MHz to type");
            ImGui::EndGroup();
        }
    }
    const bool searching = r.view.kind == kaalapp::AutoKind::Searching;
    const float footH = ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 28.f;
    const float lightsH = kaalapp::christmas::lightsHeight(), bankH = kaalapp::christmas::bankHeight();
    const float bodyH = std::max(260.f, ImGui::GetContentRegionAvail().y - footH - lightsH - bankH);
    if (lightsH > 0) {   // a service with a theme: its scene stands behind the whole page body, the three columns have the page's own colour
        KAAL_PERF("rx theme");
        const ImVec2 o = ImGui::GetCursorScreenPos();
        kaalapp::christmas::scene(o, ImVec2(o.x + pageW, o.y + lightsH + bodyH + bankH));
        ImGui::SetCursorScreenPos(ImVec2(o.x, o.y + lightsH));
    }
    ImGui::PushStyleColor(ImGuiCol_ChildBg, lightsH > 0 ? ImVec4(0, 0, 0, 0) : ImGui::GetStyleColorVec4(ImGuiCol_ChildBg));
    const bool side = pageW >= 760.f && !rows.empty() && !searching;
    if (side) {
        ImGui::BeginChild("##services", ImVec2(std::min(260.f, pageW * 0.26f), bodyH), ImGuiChildFlags_Borders);
        ImGui::TextDisabled(rows.size() == 1 ? "Service" : "Services");
        const kaalapp::overview::Pick pk = kaalapp::overview::drawServiceList(rows);
        if (pk.clicked) applyPick(pk.slot, pk.stationId);
        ImGui::EndChild();
        ImGui::SameLine();
    }
    // now playing in the middle, station info and the signal beside it; one scrolling page in a narrow window
    const bool wide = pageW >= 1000.f;
    ImGui::BeginChild("##rxmain", ImVec2(wide ? ImGui::GetContentRegionAvail().x * 0.60f : 0.f, bodyH), false);
    {
            if (searching) {   // nothing locked yet: say what to do and show where the signals are
                ImGui::PushFont(nullptr, 22.f);
                ImGui::TextWrapped("%s", !on ? "Press Connect to start listening" : r.view.status.empty() ? "Searching..." : r.view.status.c_str());
                ImGui::PopFont();
                ImGui::TextDisabled("%s", !on ? "Then tune to a station. The receiver works out the rest by itself."
                                             : !r.view.searchNote.empty() ? r.view.searchNote.c_str() : "Click on a signal below to tune to it.");
                if (on && (!r.view.hf.texts.empty() || !r.view.hf.file.data.empty())) { ImGui::SeparatorText("Received over KAAL-HF"); kaalapp::drawHfReceived(r.view.hf); ImGui::Separator(); }
                KAAL_PERF("rx spectrum+waterfall");
                spectrumAndWaterfall(r, a, std::max(150.f, ImGui::GetContentRegionAvail().y - 8.f));
            } else {
                KAAL_PERF("rx on-air panel");
                kaalapp::OnAirIO io; io.rows = side ? nullptr : &rows;
                kaalapp::OnAirOut oo;
                kaalapp::drawOnAir(r.view, io, oo);
                if (oo.pickStation >= 0) applyPick(oo.pickStation, oo.pickStationId);
                if (oo.skip && r.autoRx) r.autoRx->skip();
                if (oo.backToLive && r.autoRx) r.autoRx->backToLive();
            }
    }
    if (wide) { ImGui::EndChild(); ImGui::SameLine(); ImGui::BeginChild("##rxside", ImVec2(0, bodyH), ImGuiChildFlags_Borders); ImGui::PushTextWrapPos(0.f); }
    if (!searching) {
        ImGui::SeparatorText("Station info");
            kaalapp::drawStationTab(r.view);
    }
    {
        ImGui::SeparatorText("Signal");
        if (!searching) { KAAL_PERF("rx spectrum+waterfall"); spectrumAndWaterfall(r, a, 220.f); }
            ImGui::SeparatorText("Radio");
    {   // gain and frequency error: always visible, one compact line (the rest of the radio settings stay folded)
        ImGui::SetNextItemWidth(150);
        if (ImGui::SliderFloat("Gain (dB)", &r.gain, 0.f, 50.f, "%.1f") && on) { std::string e; r.in.setGain(r.gain, e); }
        ImGui::SetNextItemWidth(70);
        if (ImGui::InputFloat("ppm", &r.ppm, 0, 0, "%.1f", ImGuiInputTextFlags_EnterReturnsTrue) && on) { std::string e; r.in.setPpm(r.ppm, e); }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Frequency error of the radio, in parts per million");
        ImGui::SetNextItemWidth(120);
        static const double kRates[] = {250e3, 300e3, 960e3, 1.024e6, 1.4e6, 1.8e6, 2.048e6, 2.4e6};
        auto rateText = [](double hz) { char t[32]; if (hz < 1e6) snprintf(t, sizeof t, "%.0f kS/s", hz / 1e3); else snprintf(t, sizeof t, "%.3g MS/s", hz / 1e6); return std::string(t); };
        double want = rs.sampleRateHz;
        ImGui::BeginDisabled(busy);
        if (ImGui::BeginCombo("Sample rate", rateText(rs.sampleRateHz).c_str())) {
            for (double hz : kRates) if (ImGui::Selectable(rateText(hz).c_str(), std::fabs(hz - rs.sampleRateHz) < 1)) want = hz;
            ImGui::Separator();
            static double typed = 0;
            if (ImGui::IsWindowAppearing()) typed = rs.sampleRateHz / 1e3;
            ImGui::SetNextItemWidth(90);
            if (ImGui::InputDouble("kS/s, Enter", &typed, 0, 0, "%.0f", ImGuiInputTextFlags_EnterReturnsTrue)) { want = typed * 1e3; ImGui::CloseCurrentPopup(); }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("How much spectrum you see. Higher uses more processor.");
        if (want != rs.sampleRateHz) {
            rs.sampleRateHz = want; a.settings.sanitize();
            r.zoom = 1.f; r.wf.filled = 0;
            if (on) { r.reconnect = true; r.in.disconnectAsync(); r.autoRx = nullptr; r.view = kaalapp::AutoView(); r.viewSnap.reset(); r.postInit = false; }
        }
        if (r.zoom > 1.f) { ImGui::SameLine(0, 16); if (ImGui::SmallButton("Zoom out")) r.zoom = 1.f; }
    }
    if (a.expandAll) ImGui::SetNextItemOpen(true);
    if (ImGui::CollapsingHeader("More radio settings")) {   // HF: direct sampling (rtl_tcp command 0x09) or an upconverter in front of the radio
        const char* ds[] = {"Off", "I branch", "Q branch"};
        bool changed = false;
        ImGui::SetNextItemWidth(120);
        if (ImGui::BeginCombo("Direct sampling (HF)", ds[rs.directSampling])) {
            for (int i = 0; i < 3; i++) if (ImGui::Selectable(ds[i], rs.directSampling == i)) { rs.directSampling = i; changed = true; }
            ImGui::EndCombo();
        }
        ImGui::SetNextItemWidth(110);
        ImGui::BeginDisabled(rs.directSampling != 0);
        if (ImGui::InputDouble("Converter offset (MHz)", &rs.upconverterMhz, 0, 0, "%.3f", ImGuiInputTextFlags_EnterReturnsTrue)) changed = true;
        ImGui::EndDisabled();
        if (changed) {
            a.settings.sanitize();
            r.mhz = std::min(hi, std::max(lo, r.mhz));
            r.lowHint = false;
            if (on) {
                std::string e;
                r.in.setDirectSampling(rs.directSampling, e);
                r.in.setUpconverter(rs.upconverterMhz * 1e6, e);
                tune(r);
            }
        }
    }

    ImGui::SeparatorText("Constellation");
    {
        if (r.view.points && !r.view.points->empty()) {
            std::vector<std::string> names;
            for (const auto& t : r.view.stations) names.push_back(t.name);
            const int hit = rxview::drawConstellations(*r.view.points, names, r.view.selected);
            if (hit >= 0 && r.view.points->size() > 1) applyPick(hit, -1);
            ImGui::TextDisabled("Tight clusters mean a clean signal, a fuzzy cloud means noise.");
        } else ImGui::TextDisabled("Appears when a signal is locked.");
    }

    }
    if (wide) ImGui::PopTextWrapPos();
    ImGui::EndChild();
    ImGui::PopStyleColor();
    if (bankH > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + bankH);

    ImGui::Separator();
    kaalapp::drawSignalLine(r.view, on);
    ImGui::SetNextItemWidth(160);
    if (ImGui::SliderFloat("Volume", &r.volume, 0.f, 1.f, "%.2f") && on) r.in.decoder().setVolume(r.volume);
    ImGui::SameLine(0, 16);
    if (ImGui::Checkbox("Mute", &r.muted) && on) r.in.decoder().setMuted(r.muted);
    ImGui::SameLine(0, 16);
    if (ImGui::Checkbox("Record", &r.record) && on && r.autoRx) r.autoRx->setRecording(r.record);
    if (r.view.recording) { ImGui::SameLine(); ImGui::TextDisabled("%s", r.view.recordPath.c_str()); }
    if (on) for (const std::string& line : r.data->lines()) ImGui::TextUnformatted(line.c_str());
    kaalapp::christmas::end();
    ImGui::EndChild();
}
