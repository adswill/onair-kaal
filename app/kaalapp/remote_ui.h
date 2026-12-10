// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: remote control in the window (kaalm_tx_ui.cpp)
#pragma once
#include "app_state.h"

namespace kaalapp {
void remoteTick(AppState& s);             // every frame: runs the commands that arrived and publishes the state
void drawRemoteSettings(AppState& s);     // the section of the Settings tab
}  // namespace kaalapp
