// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rig_settings.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace kaalapp {

namespace {
template <class T> T clampv(T v, T lo, T hi) { return std::max(lo, std::min(hi, v)); }
std::string flat(std::string s) { for (char& c : s) if (c == '\n' || c == '\r' || c == ';' || c == ',') c = ' '; return s; }
}  // namespace

std::vector<RigPreset> RigSettings::defaultPresets() {
    return {{"160 m", 1.9e6}, {"80 m", 3.7e6}, {"40 m", 7.1e6}, {"30 m", 10.13e6}, {"20 m", 14.2e6}, {"17 m", 18.1e6}, {"15 m", 21.2e6}, {"10 m", 28.4e6}};
}

void RigSettings::sanitize() {
    kind = clampv(kind, 0, 4);
    if (host.empty()) host = "127.0.0.1";
    host = flat(host); serialPort = flat(serialPort);
    audioDevice = flat(audioDevice); inputDevice = flat(inputDevice);
    port = clampv(port, 0, 65535);
    auto fin = [](double v, double d) { return std::isfinite(v) ? v : d; };
    leadSec = clampv(fin(leadSec, 0.15), 0.0, 5.0);
    tailSec = clampv(fin(tailSec, 0.15), 0.0, 5.0);
    watchdogSec = clampv(fin(watchdogSec, 600.0), 0.0, 7200.0);   // 0: no watchdog
    level = clampv(std::isfinite(level) ? level : 0.5f, 0.05f, 1.f);
    tuneHz = clampv(fin(tuneHz, 1500.0), 50.0, 3500.0);
    tuneLevel = clampv(std::isfinite(tuneLevel) ? tuneLevel : 0.25f, 0.01f, 1.f);
    tuneSeconds = clampv(fin(tuneSeconds, 10.0), 0.1, 120.0);
    if (presets.size() > 24) presets.resize(24);
    for (auto& q : presets) { q.name = flat(q.name).substr(0, 16); q.hz = clampv(fin(q.hz, 0.0), 0.0, 1e9); }
}

RigConfig RigSettings::config() const {
    RigConfig c;
    c.kind = (RigKind)clampv(kind, 0, 4);
    c.host = host;
    c.port = port > 0 ? port : rigDefaultPort(c.kind);
    c.serialPort = serialPort;
    return c;
}

RigTxConfig RigSettings::tx() const { RigTxConfig c; c.leadSec = leadSec; c.tailSec = tailSec; c.watchdogSec = watchdogSec; return c; }

std::string RigSettings::presetsText() const {
    std::ostringstream o;
    o.precision(10);
    for (size_t i = 0; i < presets.size(); i++) o << (i ? ";" : "") << flat(presets[i].name) << "," << presets[i].hz;
    return o.str();
}

std::vector<RigPreset> RigSettings::parsePresets(const std::string& t) {
    std::vector<RigPreset> out;
    std::istringstream ps(t);
    for (std::string item; std::getline(ps, item, ';');) {
        const size_t c = item.rfind(',');
        if (c == std::string::npos) continue;
        char* e = nullptr;
        const double hz = strtod(item.c_str() + c + 1, &e);
        if (e != item.c_str() + c + 1 && *e == 0) out.push_back({item.substr(0, c), hz});
    }
    return out;
}

std::string RigSettings::text() const {
    std::ostringstream o;
    o.precision(10);
    o << "rigkind=" << kind << "\nrighost=" << flat(host) << "\nrigport=" << port << "\nrigserial=" << flat(serialPort) << "\nrigaudio=" << flat(audioDevice) << "\nrigin=" << flat(inputDevice)
      << "\nriglead=" << leadSec << "\nrigtail=" << tailSec << "\nrigwatchdog=" << watchdogSec << "\nriglevel=" << level
      << "\nrigtonehz=" << tuneHz << "\nrigtonelevel=" << tuneLevel << "\nrigtoneseconds=" << tuneSeconds << "\nrigpresets=";
    o << presetsText() << "\nrigcentre=" << (int)centre << "\n";
    return o.str();
}

RigSendPlan rigSendPlan(bool audioBand, double widthHz) {
    RigSendPlan p;
    if (audioBand) return p;
    p.shiftHz = widthHz / 2 + 100;
    const double need = 2 * (p.shiftHz + widthHz / 2) * 1.05;
    p.rateHz = 192000;
    for (double r : {48000.0, 96000.0, 192000.0}) if (r >= need) { p.rateHz = r; break; }
    return p;
}

double rigAudioCentreHz(bool audioBand, const RigSendPlan& p) { return audioBand ? kRigAudioCentreHz : p.shiftHz; }
double rigShownHz(double dialHz, double offsetHz, bool centre) { return centre ? dialHz + offsetHz : dialHz; }
double rigDialFor(double shownHz, double offsetHz, bool centre) { return centre ? shownHz - offsetHz : shownHz; }

std::string rigWidthMessage(double widthHz) {
    if (widthHz <= 3000) return "";
    char b[200];
    snprintf(b, sizeof b, "This signal is %.1f kHz wide. A radio's voice filter passes about 3 kHz, so part of it will be cut off. Use a narrower signal, or a wider filter on the radio.", widthHz / 1000);
    return b;
}

}  // namespace kaalapp
