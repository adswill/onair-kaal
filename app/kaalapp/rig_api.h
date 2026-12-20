// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the API's side of the radio (/api/rig, /api/rig/set, /api/rig/tune, rig* settings). No ImGui; the window thread only.
#pragma once
#include "api_run.h"
#include <string>

namespace kaalapp {

std::string rigSettingValue(const RigSettings& g, const std::string& name);                 // the value of a rig* setting as /api/settings shows it
bool rigSetSetting(AppState& a, const std::string& key, const std::string& value, ApiOutcome& r);   // a rig* setting, already checked by apiValue
bool rigRun(AppState& a, const RemoteCommand& c, ApiOutcome& r);                            // "rigfreq" (MHz), "rigmode", "rigtune" (1 start, 0 stop)
std::string rigJson(AppState& a);
bool rigTuneStart(AppState& a, std::string& err);   // the tune tone with the saved settings (the Radio tab and /api/rig/tune); err says why not                                                          // /api/rig

}  // namespace kaalapp
