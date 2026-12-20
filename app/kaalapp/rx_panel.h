// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The receive panel of the onair-kaal app: rtl_tcp connection, tuning, spectrum and waterfall, lock readout, heard stations, decoded text, audio.
// English only (the app has no translations).
#pragma once

#include "auto_rx.h"
namespace kaalapp { struct AppState; }
namespace gfx { struct Backend; }

// Gives the panel the drawing back end for the waterfall texture (once, after the window exists; without it the waterfall is not drawn).
void rxPanelSetBackend(gfx::Backend* b);
// Draws the panel into the current ImGui window.
void drawRxPanel(kaalapp::AppState& a);
// KAMS chat: the messages heard, whether the radio is on, and where the receiver looks (applies at once)
namespace kaalapp {
KamsView rxKamsView(bool* listening);
void rxSetKamsOffset(AppState& a, double hz);
}
// Disconnects the radio (at exit).
void rxPanelShutdown();
