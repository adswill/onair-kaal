// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#pragma once
#include "app_state.h"

namespace kaalapp {

// The whole window: the tabs Transmit, SimTX link, Receive and Settings. Saves the settings when they change.
void drawUi(AppState& s);
void loadSettings(AppState& s);
void saveSettingsNow(AppState& s);
void closeKaalmTx(AppState& s);   // kaalm_tx_ui.cpp: saves the Transmit page and stops its broadcast (the app is closing)   // writes the settings file if anything changed since the last save

}  // namespace kaalapp
