// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "kaanam_ui.h"
#include "api_run.h"
#include "api_settings.h"
#include "data_link.h"
#include "rx_panel.h"
#include "send_file.h"
#include "station_info.h"
#include "../gfx/waterfall.h"
#include "app_state.h"
#include "kaal_style.h"
#include "mode_groups.h"
using namespace kaalapp;   // ModeGroup, modeByRx
#include "auto_rx.h"
#include "settings.h"
#include "kaalm_rx_ui.h"
#include "kaps_ui.h"
#include "christmas.h"
#include "rx_view.h"
#include "perf_timers.h"
#include "station_view.h"
#include "overview_ui.h"
#include "tv_screen.h"
#include "../ui/freq_digits.h"
#include "dect2/kaal/kaal_rtl_input.h"
#include "rig_ui.h"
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
    auto d = std::make_unique<kaalapp::AutoReceiver>();
    d->setAsync(true);
    d->setMode(a.settings.rx.mode);
    d->setKamsCentre(a.settings.rx.kamsOffsetHz);
    d->setKaanAmWidth(a.settings.rx.kaanAmWidth);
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
void afterConnect(Rx& r, const kaalapp::AppState& a) {
    r.postInit = true;
    std::error_code ec;
    const std::string dir = kaalapp::configDir() + "/recordings";
    std::filesystem::create_directories(dir, ec);
    if (r.autoRx) { r.autoRx->setRecordDir(dir); r.autoRx->setRecording(r.record); }
    r.in.decoder().setVolume(r.volume); r.in.decoder().setMuted(r.muted); r.in.decoder().setPlaySlot(r.slot);
    // what was changed while it was connecting
    std::string e;
    if (r.cfg.gainDb != r.gain) r.in.setGain(r.gain, e);
    if (r.cfg.ppm != r.ppm) r.in.setPpm(r.ppm, e);
    if (r.cfg.directSampling != a.settings.rx.directSampling || r.cfg.upconverterHz != a.settings.rx.upconverterMhz * 1e6) {
        r.in.setDirectSampling(a.settings.rx.directSampling, e);
        r.in.setUpconverter(a.settings.rx.upconverterMhz * 1e6, e);
        r.in.setFrequency(r.mhz * 1e6, e);
    } else if (r.cfg.freqHz != r.mhz * 1e6) r.in.setFrequency(r.mhz * 1e6, e);
}

void tune(Rx& r) {
    std::string e;
    if (r.in.connected() && !r.in.setFrequency(r.mhz * 1e6, e)) r.msg = e;
}

// Ends the connection; again: to connect with new settings as soon as it has ended.
void listenOff(Rx& r, bool again) {
    r.in.disconnectAsync();
    r.autoRx = nullptr; r.view = kaalapp::AutoView(); r.viewSnap.reset(); r.postInit = false;
    r.reconnect = again;
    if (!again) { r.record = false; r.slot = -1; }
}

void pickService(Rx& r, int slot) {
    r.slot = slot;
    if (r.in.connected()) r.in.decoder().setPlaySlot(slot);
}

void newSampleRate(Rx& r, kaalapp::AppState& a, double hz) {
    if (a.settings.rx.sampleRateHz == hz) return;
    a.settings.rx.sampleRateHz = hz;
    a.settings.sanitize();
    r.zoom = 1.f; r.wf.filled = 0;
    if (r.in.connected() || r.in.link() == dect2::KaalRtlInput::Link::Connecting) listenOff(r, true);
}

// direct sampling or the converter changed
void newBand(Rx& r, kaalapp::AppState& a) {
    a.settings.sanitize();
    r.lowHint = false;
    if (!r.in.connected()) return;
    std::string e;
    r.in.setDirectSampling(a.settings.rx.directSampling, e);
    r.in.setUpconverter(a.settings.rx.upconverterMhz * 1e6, e);
    tune(r);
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

void poll(Rx& r, const kaalapp::AppState& a) {
    if (r.in.link() == dect2::KaalRtlInput::Link::Failed) {   // the worker could not connect: the reason in plain words
        r.msg = r.in.linkMessage(); r.reconnect = false; r.autoRx = nullptr; r.view = kaalapp::AutoView(); r.viewSnap.reset();
        r.in.acknowledgeFailure();
    }
    if (r.in.connected() && !r.postInit) afterConnect(r, a);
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
}

void pollSpectrum(Rx& r) {
    if (!r.in.connected()) return;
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

// KAAL-Lite: who is talking, whether the voice is on, the speed and the newest texts
void drawLiteBox(const kaalapp::LiteView& l) {
    ImGui::SeparatorText("KAAL-Lite");
    ImGui::Text("Callsign: %s", l.callsign.empty() ? "(none)" : l.callsign.c_str());
    ImGui::Text("Voice: %s", l.receiving ? "on" : "off");
    ImGui::SameLine(0, 24);
    ImGui::Text("Speed: %s", l.speed.c_str());
    if (l.receiving) ImGui::ProgressBar(std::min(1.f, l.level), ImVec2(200, 12), "");
    for (const std::string& t : l.texts) ImGui::TextWrapped("%s", t.c_str());
    ImGui::Separator();
}

}  // namespace

void rxPanelSetBackend(gfx::Backend* b) { R().backend = b; kaalapp::kaalmRxSetBackend(b); }

void rxPanelShutdown() { kaalapp::tvScreenShutdown(); R().in.disconnect(); kaalapp::kaalmRxDemoStop(); }

void drawRxPanel(kaalapp::AppState& a) {
    Rx& r = R();
    kaalapp::RxSettings& rs = a.settings.rx;
    // No limit here: the server (a real radio or a simulator) decides what it can tune.
    const double lo = 0.001, hi = 2000.0;
    if (r.backend && !r.wfReady) { r.wf.init(r.backend); r.wfReady = true; }
    if (const char* ac = std::getenv("ONAIR_KAAL_RX_CONNECT"); ac && !r.in.connected() && !r.autoTried) {   // developer: connect at once to host:port (screenshots)
        r.autoTried = true;
        std::string h = ac; const size_t c = h.find(':');
        if (c != std::string::npos) { r.port = atoi(h.c_str() + c + 1); h.resize(c); }
        snprintf(r.host, sizeof r.host, "%s", h.c_str());
        std::string e; r.msg = startRx(r, a, e) ? "" : e;
    }
    pollSpectrum(r);   // the connection and what is received: rxTick()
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
        if (on && slot != r.view.selected) pickService(r, slot);
        else if (!on && (stationId < 0 || stationId == 1) && slot != r.view.selected) { if (kaalapp::AutoReceiver* d = kaalapp::kaalmRxDemo()) d->setPlaySlot(slot); }
    };
    const float pageW = ImGui::GetContentRegionAvail().x;
    kaalapp::christmas::begin(r.view.kind != kaalapp::AutoKind::Searching && r.view.theme == dect2::kaalm::ServiceTheme::Christmas, kaalapp::christmas::motionOf(a.settings.serviceThemes));
    if (kaalapp::christmas::amount() > 0) a.live = true;
    kaalapp::drawCardListen(a);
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
    } else if (ImGui::Button("Disconnect")) listenOff(r, false);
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
    if (kaalapp::tvScreenTick((r.view.tv && r.autoRx) || ((rs.mode == 14 || rs.mode == 15) && r.view.kavl.on))) a.live = true;   // KAAN-TV: the picture moves by itself, also in the pop-out window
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
            if (on && r.view.lite.on) drawLiteBox(r.view.lite);
            if (a.settings.rx.mode == 9) {   // KAPS: the stations heard and the map
                KAAL_PERF("rx kaps");
                kaalapp::drawKaps(r.view.kaps, on);
            } else if (searching) {   // nothing locked yet: say what to do and show where the signals are
                ImGui::PushFont(nullptr, 22.f);
                ImGui::TextWrapped("%s", !on ? "Press Connect to start listening" : r.view.status.empty() ? "Searching..." : r.view.status.c_str());
                ImGui::PopFont();
                ImGui::TextDisabled("%s", !on ? "Then tune to a station. The receiver works out the rest by itself."
                                             : !r.view.searchNote.empty() ? r.view.searchNote.c_str() : "Click on a signal below to tune to it.");
                if (on && a.settings.rx.sampleRateHz < 1.0e6 && a.settings.rx.mode == 14) {   // KAVL: the IQ is 4 times the symbol rate, 540 kS/s and up
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.3f, 1.f));
                    ImGui::TextWrapped("KAVL needs a sample rate of 1 MS/s or more for most picture sizes (now %.0f kS/s).", a.settings.rx.sampleRateHz / 1e3);
                    ImGui::PopStyleColor();
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Use 1.024 MS/s")) newSampleRate(r, a, 1.024e6);
                }
                if (on && a.settings.rx.sampleRateHz < 512e3 && (a.settings.rx.mode == 0 || a.settings.rx.mode == 6)) {   // KAAN-TV is 470 kHz wide: it cannot be found at a lower rate
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.f, 0.75f, 0.3f, 1.f));
                    ImGui::TextWrapped("Looking for KAAN-TV? It needs a sample rate above 512 kS/s (now %.0f kS/s).", a.settings.rx.sampleRateHz / 1e3);
                    ImGui::PopStyleColor();
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Use 1.024 MS/s")) newSampleRate(r, a, 1.024e6);
                }
                if (on && rs.mode == 16) { ImGui::SeparatorText("Received over KAAN-Voice"); const auto& kv = r.view.kvoice; ImGui::Text(kv.on ? "Locked" : "Searching..."); ImGui::Text("Signal: %s", kv.snrDb > -90 ? (std::to_string((int)std::lround(kv.snrDb)) + " dB").c_str() : "none"); ImGui::ProgressBar(kv.on ? kv.quality : 0.f, ImVec2(220, 14), ""); ImGui::TextDisabled("Quality"); ImGui::Separator(); }
                if (rs.mode == 17) {
                    ImGui::SeparatorText("KAAN-AM stereo");
                    if (kaalapp::drawKaanAmWidth(rs.kaanAmWidth) && r.autoRx) r.autoRx->setKaanAmWidth(rs.kaanAmWidth);
                    ImGui::TextDisabled("The same width as the sender.");
                    if (on) {
                        const auto& ka = r.view.kaanam;
                        ImGui::Text("%s", !ka.on ? "Searching..." : ka.stereo ? "Locked, stereo" : "Locked, mono");
                        if (ka.on) ImGui::Text("Signal: %.0f dB", ka.snrDb); else ImGui::TextUnformatted("Signal: none");
                    }
                    ImGui::Separator();
                }
                if (on && rs.mode == 13) { ImGui::SeparatorText("Received over KASI"); kaalapp::drawKasiReceived(r.view.kasi); ImGui::Separator(); }
                if (on && rs.mode == 15 && a.settings.rx.sampleRateHz < 511e3) { ImGui::SeparatorText("KAHY-TV"); ImGui::TextWrapped("KAHY-TV is 350 kHz wide: it needs 512 kS/s or more to be found and shown (now %.0f kS/s).", a.settings.rx.sampleRateHz / 1e3); ImGui::Separator(); }
                if (on && rs.mode == 15) { ImGui::SeparatorText("Received over KAHY-TV"); kaalapp::drawKavlReceived(r.view.kavl, r.backend, a.window); ImGui::Separator(); }
                if (on && rs.mode == 14) { ImGui::SeparatorText("Received over KAVL"); kaalapp::drawKavlReceived(r.view.kavl, r.backend, a.window); ImGui::Separator(); }
                if (on && rs.mode == 12) { ImGui::SeparatorText("Received over KACW"); kaalapp::drawKacwReceived(r.view.kacw); ImGui::Separator(); }
                if (on && (!r.view.hf.texts.empty() || !r.view.hf.file.data.empty())) { ImGui::SeparatorText("Received over KAAL-HF"); kaalapp::drawHfReceived(r.view.hf); ImGui::Separator(); }
                if (on && r.view.kasa.v.packets > 0) { ImGui::SeparatorText("Received over KASA"); kaalapp::drawKasaReceived(r.view.kasa); ImGui::Separator(); }
                KAAL_PERF("rx spectrum+waterfall");
                spectrumAndWaterfall(r, a, std::max(150.f, ImGui::GetContentRegionAvail().y - 8.f));
            } else if ((rs.mode == 14 || rs.mode == 15) && r.view.kavl.nv12) {   // KAVL: the moving picture, as large as the column allows (the sound plays by itself)
                KAAL_PERF("rx kavl");
                const ImVec2 room = ImGui::GetContentRegionAvail();
                kaalapp::drawKavlReceived(r.view.kavl, r.backend, a.window, room.x, room.y - 4.f);
            } else if (r.view.tv && r.autoRx) {   // KAAN-TV: the picture, as large as the column allows
                KAAL_PERF("rx tv");
                kaalapp::TvScreenIn ti;
                ti.frames = r.autoRx->tvFrames();
                ti.backend = r.backend;
                ti.window = a.window;
                ti.title = r.view.stationName;
                ti.about = std::string(r.view.tvPortrait ? "Portrait" : "Landscape") + (r.view.tvColour ? ", colour" : ", black and white") + (r.view.nowPlaying.empty() ? "" : "  -  " + r.view.nowPlaying);
                const ImVec2 room = ImGui::GetContentRegionAvail();
                kaalapp::drawTvScreen(ti, room.x, room.y - 4.f);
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
        if (rs.sampleRateHz < 512e3) {   // KAAN-TV and KAHY-TV are 470 kHz wide: they can only be found from 512 kS/s up
            ImGui::SameLine();
            ImGui::BeginDisabled(busy);
            if (ImGui::SmallButton("For KAAN-TV")) want = 1.024e6;
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("KAAN-TV and KAHY-TV are 470 kHz wide: they need 1.024 MS/s (more than 512 kS/s) to be found and shown.");
        }
        newSampleRate(r, a, want);
        {   // automatic, or one kind of signal only
            ImGui::SetNextItemWidth(150);
            const ModeEntry* cur = modeByRx(rs.mode);
            if (ImGui::BeginCombo("Mode", cur ? cur->name : "Automatic", ImGuiComboFlags_HeightLarge)) {   // Automatic, then the groups of mode_groups.h
                int pick = rs.mode;
                if (ImGui::Selectable("Automatic", rs.mode == kRxModeAutomatic)) pick = kRxModeAutomatic;
                for (const ModeGroup& g : kModeGroups) {
                    ImGui::SeparatorText(g.title);
                    for (int i = 0; i < g.count; i++) {
                        if (g.modes[i].rxMode < 0) continue;   // transmit only (USB)
                        ImGui::Indent();
                        if (ImGui::Selectable(g.modes[i].name, rs.mode == g.modes[i].rxMode)) pick = g.modes[i].rxMode;
                        ImGui::Unindent();
                    }
                }
                ImGui::EndCombo();
                if (pick != rs.mode) { rs.mode = pick; if (r.autoRx) r.autoRx->setMode(pick); }
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Automatic finds the kind of signal by itself.\nPick one to listen for only that kind (it also uses less processor).");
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
            r.mhz = std::min(hi, std::max(lo, r.mhz));
            newBand(r, a);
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

// ---- the API (api_run.h) --------------------------------------------------------------------------------------------------------------------------------

namespace kaalapp {

namespace {

std::string object(const std::string& fields) { return "{" + (fields.empty() ? "" : fields.substr(1)) + "}"; }
std::string shortNumber(double v) { char b[32]; snprintf(b, sizeof b, "%.10g", v); return b; }

// What /api/listen/set and /api/listen/start ask for, used only once the whole request is found good
struct Draft {
    bool on = false;
    std::string host;
    int port = 0;
    double mhz = 0, stepKhz = 0, gain = 0, ppm = 0, rate = 0, converter = 0, volume = 0;
    int sampling = 0, service = -1, mode = 0;
    double kamsOffset = 0;
    int kaanAm = 9;
    bool muted = false, record = false;
    bool hasPosition = false;
    std::string position;
};
Draft& draft() { static Draft d; return d; }

void loadDraft(const Rx& r, const Settings& g) {
    Draft& d = draft();
    if (d.on) return;
    d = Draft();
    d.on = true;
    d.host = r.host; d.port = r.port; d.mhz = r.mhz; d.stepKhz = r.stepKhz; d.gain = r.gain; d.ppm = r.ppm; d.volume = r.volume; d.muted = r.muted; d.record = r.record;
    d.rate = g.rx.sampleRateHz; d.converter = g.rx.upconverterMhz; d.sampling = g.rx.directSampling; d.mode = g.rx.mode; d.kamsOffset = g.rx.kamsOffsetHz; d.kaanAm = g.rx.kaanAmWidth;
}

void applyDraft(AppState& a) {
    Draft& d = draft();
    if (!d.on) return;
    d.on = false;
    Rx& r = R();
    RxSettings& rs = a.settings.rx;
    std::string e;
    const bool on = r.in.connected();
    if (d.host != r.host || d.port != r.port) {
        snprintf(r.host, sizeof r.host, "%s", d.host.c_str());
        r.port = d.port;
        rs.host = r.host; rs.port = r.port;
        if (on || r.in.link() == dect2::KaalRtlInput::Link::Connecting) listenOff(r, true);
    }
    r.stepKhz = d.stepKhz;
    if (d.rate != rs.sampleRateHz) newSampleRate(r, a, d.rate);
    if (d.sampling != rs.directSampling || d.converter != rs.upconverterMhz) { rs.directSampling = d.sampling; rs.upconverterMhz = d.converter; newBand(r, a); }
    const bool still = r.in.connected();
    if (d.kamsOffset != rs.kamsOffsetHz) { rs.kamsOffsetHz = d.kamsOffset; if (r.autoRx) r.autoRx->setKamsCentre(rs.kamsOffsetHz); }
    if (d.kaanAm != rs.kaanAmWidth) { rs.kaanAmWidth = d.kaanAm; if (r.autoRx) r.autoRx->setKaanAmWidth(rs.kaanAmWidth); }
    if (d.mode != rs.mode) { rs.mode = d.mode; if (r.autoRx) r.autoRx->setMode(rs.mode); }
    if (d.mhz != r.mhz) { r.mhz = d.mhz; tune(r); }
    if ((float)d.gain != r.gain) { r.gain = (float)d.gain; if (still) r.in.setGain(r.gain, e); }
    if ((float)d.ppm != r.ppm) { r.ppm = (float)d.ppm; if (still) r.in.setPpm(r.ppm, e); }
    r.volume = (float)d.volume;
    r.muted = d.muted;
    if (still) { r.in.decoder().setVolume(r.volume); r.in.decoder().setMuted(r.muted); }
    if (d.record != r.record) { r.record = d.record; if (still && r.autoRx) r.autoRx->setRecording(r.record); }
    if (d.service >= 0) pickService(r, d.service);
    if (d.hasPosition) setMyListenPosition(d.position);
}

const KaalmFile& receivedFile(const AutoView& v) { return v.file.data.empty() ? v.hf.file : v.file; }

std::string guideJson(const dect2::kaalm::GuideView& g) {
    std::string next;
    for (const auto& e : g.upcoming) next += (next.empty() ? "" : ",") + object(jsonText("title", e.title) + jsonNumber("duration", e.durationSec));
    return object(jsonNumber("song", g.trackIndex) + jsonNumber("songs", g.trackCount) + jsonNumber("elapsed", std::round(g.elapsedSec * 10) / 10) + jsonNumber("duration", g.durationSec) + jsonRaw("upcoming", "[" + next + "]"));
}

bool setListen(Rx& r, const Settings& g, const RemoteCommand& c, ApiOutcome& o) {
    loadDraft(r, g);
    Draft& d = draft();
    const std::string &n = c.key, &v = c.value;
    const double num = atof(v.c_str());
    if (n == "host") {
        if (v.empty() || v.find(' ') != std::string::npos) return o.refuse(400, "bad_request", "host is the address of an rtl_tcp server, for example 127.0.0.1");
        d.host = v;
    }
    else if (n == "port") d.port = (int)num;
    else if (n == "frequency") d.mhz = num;
    else if (n == "step") d.stepKhz = num;
    else if (n == "gain") d.gain = num;
    else if (n == "ppm") d.ppm = num;
    else if (n == "samplerate") d.rate = num;
    else if (n == "directsampling") d.sampling = apiChoice(kApiSamplings, v);
    else if (n == "mode") d.mode = apiChoice(kApiRxModes, v);
    else if (n == "kaanamlisten") d.kaanAm = std::atoi(v.c_str());
    else if (n == "kamslisten") d.kamsOffset = num;
    else if (n == "converter") d.converter = num;
    else if (n == "volume") d.volume = num / 100;
    else if (n == "mute") d.muted = v == "1";
    else if (n == "record") d.record = v == "1";
    else if (n == "service") {
        const int count = r.view.kind == AutoKind::Searching ? 8 : (int)channelTabs(r.view).size();
        if ((int)num > count) return o.refuse(404, "not_found", "There is no service " + v + ": the station has " + std::to_string(count) + ".");
        d.service = (int)num - 1;
    }
    else if (n == "myposition") {
        double lat = 0, lon = 0;
        if (!v.empty() && !parsePosition(v, lat, lon)) return o.refuse(400, "bad_request", "myposition must be latitude, longitude, for example 25.2048, 55.2708");
        d.position = v; d.hasPosition = true;
    }
    return true;
}

}  // namespace

void rxTick(AppState& a) {
    Rx& r = R();
    if (!r.addrLoaded) {   // the server used last time: nobody wants to type it again at every start
        r.addrLoaded = true;
        snprintf(r.host, sizeof r.host, "%s", a.settings.rx.host.c_str());
        r.port = a.settings.rx.port;
    }
    { KAAL_PERF("rx poll"); poll(r, a); }
    if (r.reconnect && r.in.link() == dect2::KaalRtlInput::Link::Idle) { r.reconnect = false; std::string e; r.msg = startRx(r, a, e) ? "" : e; }
    if (r.reconnect) a.live = true;
}

int rxLink(std::string& why) {
    using L = dect2::KaalRtlInput::Link;
    const Rx& r = R();
    const L l = r.in.link();
    if (r.reconnect || l == L::Connecting || l == L::Disconnecting || l == L::Failed) return 0;
    if (l == L::Connected) return 1;
    why = r.msg;
    return -1;
}

bool rxFinish(AppState& a, bool good) {
    if (good) applyDraft(a); else draft().on = false;
    return R().reconnect || R().in.link() == dect2::KaalRtlInput::Link::Connecting;
}

kaalapp::KamsView rxKamsView(bool* listening) { const Rx& r = R(); if (listening) *listening = r.in.connected() && r.autoRx; return r.view.kams; }
void rxSetKamsOffset(AppState& a, double hz) { a.settings.rx.kamsOffsetHz = hz; if (R().autoRx) R().autoRx->setKamsCentre(hz); }

std::string rxSetting(AppState& a, const std::string& n) {
    const Rx& r = R();
    const RxSettings& rs = a.settings.rx;
    if (n == "host") return r.host;
    if (n == "port") return std::to_string(r.port);
    if (n == "frequency") return shortNumber(r.mhz);
    if (n == "step") return shortNumber(r.stepKhz);
    if (n == "gain") return shortNumber(std::round((double)r.gain * 100) / 100);
    if (n == "ppm") return shortNumber(std::round((double)r.ppm * 100) / 100);
    if (n == "samplerate") return shortNumber(rs.sampleRateHz);
    if (n == "directsampling") return apiChoiceName(kApiSamplings, rs.directSampling);
    if (n == "mode") return apiChoiceName(kApiRxModes, rs.mode);
    if (n == "kaanamlisten") return std::to_string(rs.kaanAmWidth);
    if (n == "kamslisten") return shortNumber(rs.kamsOffsetHz);
    if (n == "converter") return shortNumber(rs.upconverterMhz);
    if (n == "volume") return shortNumber(std::round((double)r.volume * 1000) / 10);
    if (n == "mute") return r.muted ? "1" : "0";
    if (n == "record") return r.record ? "1" : "0";
    if (n == "service") return std::to_string((r.slot >= 0 ? r.slot : r.view.selected) + 1);
    if (n == "myposition") return myListenPosition();
    return "";
}

bool rxRun(AppState& a, const RemoteCommand& c, ApiOutcome& o) {
    Rx& r = R();
    const std::string& n = c.action;
    if (n == "listenset") return setListen(r, a.settings, c, o);
    const bool on = r.in.connected();
    if (n == "listen/start") {
        applyDraft(a);
        o.until = ApiOutcome::Until::Listening;
        using L = dect2::KaalRtlInput::Link;
        if (r.in.link() == L::Disconnecting) { r.reconnect = true; return true; }
        std::string e;
        if (!r.reconnect && r.in.link() != L::Connected && r.in.link() != L::Connecting) { r.in.acknowledgeFailure(); r.msg = startRx(r, a, e) ? "" : e; }
        return true;
    }
    if (n == "listen/stop") { o.until = ApiOutcome::Until::NotListening; r.msg.clear(); listenOff(r, false); return true; }
    if (n == "listen/step") {
        r.mhz = std::min(2000.0, std::max(0.001, r.mhz + c.song * r.stepKhz / 1e3));
        tune(r);
        o.fields += jsonNumber("frequency", r.mhz);
        return o.say("The frequency is " + shortNumber(r.mhz) + " MHz");
    }
    if (n == "listen/picture") {
        if (c.song < 0 || c.song >= (int)r.view.pictures.size()) return o.refuse(404, "not_found", "No such picture was received: see pictures in /api/listen.");
        const auto& j = r.view.pictures[(size_t)c.song].jpeg;
        o.raw = true; o.type = "image/jpeg"; o.body.assign(j.begin(), j.end());
        return true;
    }
    if (n == "listen/kams") {
        std::string list;
        for (const auto& m : r.view.kams.msgs ? *r.view.kams.msgs : std::vector<kaalapp::KamsMsg>())
            list += (list.empty() ? "" : ",") + object(jsonText("call", m.call) + jsonText("text", m.text) + jsonNumber("speed", m.speed) + jsonNumber("snr", std::round(m.snrDb * 10) / 10) + jsonNumber("offset", std::round(m.freqHz)) + jsonNumber("heard", std::round(m.heardSec * 10) / 10));
        o.fields += jsonRaw("messages", "[" + list + "]");
        return o.say(std::to_string(r.view.kams.count()) + " messages heard");
    }
    if (n == "listen/file") {
        const KaalmFile& f = receivedFile(r.view);
        if (f.data.empty()) return o.refuse(404, "not_found", "No file was received.");
        if (c.value == "1") {
            std::string path;
            if (!saveReceivedFile(f, path)) return o.refuse(500, "not_saved", "The file could not be saved.");
            o.fields += jsonText("file", path);
            return o.say("Saved " + f.name);
        }
        o.raw = true; o.type = "application/octet-stream"; o.body.assign(f.data.begin(), f.data.end());
        return true;
    }
    if (!on || !r.autoRx) return o.refuse(409, "not_connected", "The receiver is not connected: use /api/listen/start first.");
    if (n == "listen/skip") {
        const SkipButtons b = skipButtons(r.view.skip);
        if (!b.skip) return o.refuse(409, "not_possible", "This service does not let you skip songs.");
        if (!b.enabled || !r.autoRx->skip()) return o.refuse(409, "not_possible", "The next song is still on its way.");
        return o.say(b.tip.substr(0, b.tip.size() - 1));
    }
    if (n == "listen/live") {
        if (!r.autoRx->backToLive()) return o.say("You hear what is on air already");
        return o.say("Back to what is on air");
    }
    return o.refuse(400, "unknown_command", "unknown command");
}

std::string rxJson(AppState& a, bool whole) {
    const Rx& r = R();
    const AutoView& v = r.view;
    using L = dect2::KaalRtlInput::Link;
    const L l = r.in.link();
    const bool on = l == L::Connected, found = v.kind != AutoKind::Searching;
    std::string o = jsonText("state", r.reconnect || l == L::Connecting ? "connecting" : l == L::Disconnecting ? "disconnecting" : !on ? "off" : found ? "receiving" : "searching") +
                    jsonText("message", !r.msg.empty() ? r.msg : on ? (v.status.empty() ? r.st.message : v.status) : "") + jsonNumber("frequency", r.mhz) + jsonText("station", v.broadcastName.empty() ? v.stationName : v.broadcastName) +
                    jsonText("callsign", v.callsign) + jsonText("nowPlaying", v.nowPlaying) + jsonNumber("snrDb", std::round((double)v.snrDb * 10) / 10) +
                    jsonText("alert", alertKindKey(v.alert.kind)) + jsonText("alertText", v.alert.text);
    if (!whole) return object(o);
    o = jsonFlag("ok", true) + o;
    o += jsonText("hint", v.searchNote) + jsonNumber("signal", std::round((double)v.signal * 100) / 100) + jsonText("format", v.format) + jsonText("quality", v.quality) + jsonText("protection", v.levelName) + jsonText("sentWith", v.sentWith) +
         jsonNumber("widthHz", v.bandwidthHz > 0 ? v.bandwidthHz : v.detectedWidthHz) + jsonNumber("needDb", v.needDb) + jsonNumber("repairedFrames", (double)v.concealed) + jsonNumber("soundGaps", (double)v.soundGaps) + jsonNumber("droppedSamples", (double)r.st.dropped) +
         jsonText("bio", v.bio) + jsonText("country", v.country) + jsonText("language", v.language) + jsonNumber("service", v.selected + 1);
    std::string list;
    if (found) {
        const std::vector<AutoStationTab> tabs = channelTabs(v);
        for (size_t i = 0; i < tabs.size(); i++) {
            const AutoStationTab& t = tabs[i];
            std::string one = jsonNumber("number", (double)i + 1) + jsonText("name", t.name) + jsonText("callsign", t.callsign) + jsonText("nowPlaying", t.nowPlaying) + jsonText("bio", t.serviceBio) + jsonText("format", t.format) +
                              jsonFlag("live", t.live) + jsonFlag("playing", (int)i == v.selected);
            if (t.guide.valid) one += jsonRaw("guide", guideJson(t.guide));
            list += (i ? "," : "") + object(one);
        }
    }
    o += jsonRaw("services", "[" + list + "]");
    if (v.guide.valid) o += jsonRaw("guide", guideJson(v.guide));
    if (v.selected >= 0 && v.selected < 8 && !v.lyrics[v.selected].empty() && v.guide.valid && v.lyrics[v.selected].song == v.guide.counter) {
        const Lyrics& ly = v.lyrics[v.selected];
        const int at = ly.lineAt(v.guide.elapsedSec);
        std::string lines;
        for (const auto& x : ly.lines) lines += (lines.empty() ? "" : ",") + object(jsonNumber("at", x.at) + jsonText("text", x.text));
        o += jsonText("lyric", at >= 0 ? ly.lines[(size_t)at].text : "") + jsonRaw("lyrics", "[" + lines + "]");
    }
    o += jsonRaw("skip", object(jsonFlag("offered", v.skip.offered) + jsonFlag("possible", v.skip.possible) + jsonFlag("ahead", v.skip.ahead) + jsonText("title", v.skip.title)));
    std::vector<std::string> shows;
    for (const Show& s : v.info.schedule) shows.push_back(showText(s));
    o += jsonRaw("info", object(jsonText("website", v.info.website) + jsonText("email", v.info.email) + jsonText("social", v.info.social) + jsonText("weather", v.info.weather) +
                                jsonText("position", v.info.hasPosition ? shortNumber(v.info.lat) + ", " + shortNumber(v.info.lon) : "") + jsonTexts("schedule", shows)));
    std::string pics;
    for (size_t i = 0; i < v.pictures.size(); i++) pics += (i ? "," : "") + object(jsonNumber("number", (double)i + 1) + jsonText("title", v.pictures[i].title) + jsonNumber("for", v.pictures[i].owner) + jsonFlag("slide", v.pictures[i].slide) + jsonNumber("bytes", (double)v.pictures[i].jpeg.size()));
    o += jsonRaw("pictures", "[" + pics + "]");
    const KaalmFile& f = receivedFile(v);
    o += jsonRaw("file", f.data.empty() ? "null" : object(jsonText("name", f.name) + jsonNumber("bytes", (double)f.data.size())));
    o += jsonRaw("lite", object(jsonFlag("on", v.lite.on) + jsonFlag("voice", v.lite.receiving) + jsonText("speed", v.lite.speed) + jsonText("callsign", v.lite.callsign) + jsonTexts("messages", v.lite.texts)));
    o += jsonRaw("kacw", object(jsonText("morse", v.kacw.morse) + jsonText("ear", v.kacw.ear) + jsonTexts("machine", v.kacw.machine) + jsonNumber("pitchHz", std::round(v.kacw.pitchHz)) + jsonNumber("wpm", std::round(v.kacw.wpm))));
    std::string kp;
    for (size_t i = 0; i < v.kasi.pictures.size(); i++) kp += (i ? "," : "") + object(jsonText("callsign", v.kasi.pictures[i].callsign) + jsonText("size", v.kasi.pictures[i].mode) + jsonNumber("width", v.kasi.pictures[i].w) + jsonNumber("height", v.kasi.pictures[i].h) + jsonText("quality", apiChoiceName(kApiKasiQualities, v.kasi.pictures[i].quality)) + jsonText("reach", apiChoiceName(kApiKasiReaches, v.kasi.pictures[i].reach)) + jsonNumber("snr", std::round(v.kasi.pictures[i].snrDb * 10) / 10) + jsonNumber("heard", std::round(v.kasi.pictures[i].heard * 1000) / 1000) + jsonNumber("takes", v.kasi.pictures[i].takes));
    o += jsonRaw("kasi", object(jsonNumber("stage", v.kasi.stage) + jsonNumber("arriving", v.kasi.arriving ? 1 : 0) + jsonNumber("arrivingHeard", v.kasi.arriving ? std::round(v.kasi.live.heard * 1000) / 1000 : 0) + jsonRaw("pictures", "[" + kp + "]")));
    o += jsonRaw("hf", object(jsonTexts("messages", v.hf.texts) + jsonText("speed", v.hf.speed) + jsonNumber("pieces", v.hf.have) + jsonNumber("ofPieces", v.hf.need)));
    o += jsonTexts("data", on ? r.data->lines() : std::vector<std::string>()) + jsonFlag("recording", v.recording) + jsonText("recordFile", v.recordPath);
    std::string set;
    for (const ApiSetting& t : apiSettings()) if (t.scope == ApiScope::Listen) set += jsonText(t.name, rxSetting(a, t.name));
    return object(o + jsonRaw("settings", object(set)));
}

}  // namespace kaalapp
