// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: carrying out what the API asks for, on the window thread (docs/API.md). api_run.cpp does the broadcast and the program, rx_panel.cpp the receiver.
#pragma once
#include "app_state.h"
#include "remote.h"
#include <string>
#include <vector>

namespace kaalapp {

struct ApiSetting;

// What became of a request; it turns into the JSON answer.
struct ApiOutcome {
    int status = 200;
    std::string code, error;          // error: nothing was done, and why
    std::vector<std::string> done;    // what was done, one sentence each
    std::string fields;               // further fields, as JSON: ",\"name\":value" each
    bool raw = false;                 // body and type are the whole answer
    std::string body, type = "application/json";
    enum class Until { Now, OnAir, Off, Listening, NotListening, LinkTested } until = Until::Now;   // the answer waits for this

    bool refuse(int s, const std::string& c, const std::string& why) { status = s; code = c; error = why; return false; }
    bool say(const std::string& what) { done.push_back(what); return true; }
    bool json(const std::string& object) { raw = true; body = object; return true; }
};

ApiOutcome apiRunRequest(AppState& a, const RemoteRequest& q);   // one request on the window thread (the link uses it for OnAir's settings)
std::string jsonText(const char* name, const std::string& v);    // ,"name":"v"
std::string jsonNumber(const char* name, double v);
std::string jsonFlag(const char* name, bool v);
std::string jsonRaw(const char* name, const std::string& v);      // v is JSON
std::string jsonTexts(const char* name, const std::vector<std::string>& v);

// rx_panel.cpp, the receiver
void rxTick(AppState& a);                                              // every frame, also when another tab is open: what the connection came to
bool rxRun(AppState& a, const RemoteCommand& c, ApiOutcome& r);        // "listen/..." and "listenset"
bool rxFinish(AppState& a, bool good);                                 // after the last command of a request: uses the new settings, or forgets them. True: it connects again
std::string rxSetting(AppState& a, const std::string& name);           // the value of a setting of ApiScope::Listen
std::string rxJson(AppState& a, bool whole);                           // /api/listen; not whole: the few fields of /api/state
int rxLink(std::string& why);                                          // 1 connected, 0 on its way, -1 not (why: the reason, or "")

}  // namespace kaalapp
