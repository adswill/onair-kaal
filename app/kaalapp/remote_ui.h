// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: remote control in the window (api_run.cpp)
#pragma once
#include "app_state.h"

namespace kaalapp {
void remoteTick(AppState& s);             // every frame, also of a minimised window: runs the requests that arrived, answers them and publishes the state
void remoteShutdown();                    // before the window system ends; answers that are ready still go out
void setRemoteWake(void (*fn)());         // called from another thread when a request arrives: wakes a window that waits for events
void drawRemoteSettings(AppState& s);     // the section of the Settings tab
}  // namespace kaalapp
