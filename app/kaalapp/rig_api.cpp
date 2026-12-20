// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rig_api.h"
#include "api_settings.h"
#include "dect2/tx/tx_netsink.h"
#include "kaalm_tx_panel.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace kaalapp {

namespace {
std::string num(double v) { char b[40]; snprintf(b, sizeof b, "%.10g", v); return b; }
}  // namespace

std::string rigSettingValue(const RigSettings& g, const std::string& n) {
    if (n == "rigkind") return apiChoiceName(kRigKindWords, g.kind);
    if (n == "righost") return g.host;
    if (n == "rigport") return std::to_string(g.port);
    if (n == "rigserial") return g.serialPort;
    if (n == "rigaudio") return g.audioDevice;
    if (n == "rigin") return g.inputDevice;
    if (n == "riglead") return num(g.leadSec);
    if (n == "rigtail") return num(g.tailSec);
    if (n == "rigwatchdog") return num(g.watchdogSec);
    if (n == "riglevel") return num(g.level);
    if (n == "rigtonehz") return num(g.tuneHz);
    if (n == "rigtonelevel") return num(g.tuneLevel);
    if (n == "rigtoneseconds") return num(g.tuneSeconds);
    if (n == "rigpresets") return g.presetsText();
    if (n == "rigcentre") return g.centre ? "1" : "0";
    return "";
}

bool rigSetSetting(AppState& a, const std::string& n, const std::string& v, ApiOutcome& r) {
    RigSettings& g = a.settings.rig;
    const double d = atof(v.c_str());
    if (n == "rigkind") g.kind = apiChoice(kRigKindWords, v);
    else if (n == "righost") g.host = v;
    else if (n == "rigport") g.port = atoi(v.c_str());
    else if (n == "rigserial") g.serialPort = v;
    else if (n == "rigaudio") g.audioDevice = v;
    else if (n == "rigin") g.inputDevice = v;
    else if (n == "riglead") g.leadSec = d;
    else if (n == "rigtail") g.tailSec = d;
    else if (n == "rigwatchdog") g.watchdogSec = d;
    else if (n == "riglevel") g.level = (float)d;
    else if (n == "rigtonehz") g.tuneHz = d;
    else if (n == "rigtonelevel") g.tuneLevel = (float)d;
    else if (n == "rigtoneseconds") g.tuneSeconds = d;
    else if (n == "rigpresets") {
        if (!v.empty() && RigSettings::parsePresets(v).empty()) return r.refuse(400, "bad_request", "rigpresets must look like 40 m,7100000;20 m,14200000");
        g.presets = RigSettings::parsePresets(v);
    }
    else if (n == "rigcentre") g.centre = v == "1";
    return true;
}

bool rigTuneStart(AppState& a, std::string& err) {
    const RigSettings g = a.settings.rig;
    if (panel(a).ctl.running()) { err = "The broadcast is on air: stop it before tuning."; return false; }
    a.rig->startIfChanged(g.config());
    dect2::TxAudioConfig ac;
    ac.device = g.audioDevice; ac.mono = true; ac.level = g.level;
    RigTxConfig tc = g.tx();
    tc.meter = a.rigMeter;
    return a.tune.start(a.rig, [ac] { return dect2::makeAudioTxSink(ac); }, tc, g.tuneHz, g.tuneLevel, g.tuneSeconds, err);
}

bool rigRun(AppState& a, const RemoteCommand& c, ApiOutcome& r) {
    const RigSettings g = a.settings.rig;
    if (c.action == "rigfreq" || c.action == "rigmode") {
        const RigKind kind = (RigKind)g.kind;
        if (kind != RigKind::Rigctld && kind != RigKind::Flrig) return r.refuse(409, "not_possible", std::string("This control (") + apiChoiceName(kRigKindWords, g.kind) + ") cannot set the frequency or the mode. Use rigctld or flrig.");
        a.rig->startIfChanged(g.config());
        if (c.action == "rigfreq") { a.rig->setFreqAsync(atof(c.value.c_str()) * 1e6); return r.say("Frequency " + c.value + " MHz asked of the radio"); }
        a.rig->setModeAsync(c.value);
        return r.say("Mode " + c.value + " asked of the radio");
    }
    if (c.action == "rigtune") {
        if (c.value == "0") { a.tune.stop(); return r.say("Tuning stopped"); }
        std::string err;
        if (!rigTuneStart(a, err)) return r.refuse(409, "not_possible", err);
        return r.say("Tuning: a tone for " + num(g.tuneSeconds) + " seconds");
    }
    return r.refuse(400, "bad_request", "unknown radio command");
}

std::string rigJson(AppState& a) {
    const RigSettings& g = a.settings.rig;
    a.rig->startIfChanged(g.config());
    const RigStatus st = a.rig->status();
    std::string o = jsonFlag("ok", true) + jsonFlag("connected", st.connected) + jsonText("kind", apiChoiceName(kRigKindWords, g.kind)) + jsonText("error", st.error) +
                    jsonFlag("canTune", st.canTune) + jsonNumber("frequency", st.freqHz / 1e6) + jsonText("mode", st.mode) + jsonFlag("ptt", st.ptt) + jsonFlag("centre", g.centre);
    if (st.haveSwr) o += jsonNumber("swr", st.swr);
    if (st.havePower) o += jsonNumber("power", st.power);
    if (st.haveSMeter) o += jsonNumber("sMeterDb", st.sMeterDb);
    o += jsonFlag("tuning", a.tune.running()) + jsonText("tuneResult", a.tune.result()) + jsonNumber("level", a.rigMeter->load());
    if (a.tune.maxSwr() > 0) o += jsonNumber("tuneMaxSwr", a.tune.maxSwr());
    return "{" + o.substr(1) + "}";
}

}  // namespace kaalapp
