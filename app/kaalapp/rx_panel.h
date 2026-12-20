// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The receive panel of the onair-kaal app: rtl_tcp connection, tuning, spectrum and waterfall, lock readout, heard stations, decoded text, audio.
// English only (the app has no translations).
#pragma once

namespace kaalapp { struct AppState; }
namespace gfx { struct Backend; }

// Gives the panel the drawing back end for the waterfall texture (once, after the window exists; without it the waterfall is not drawn).
void rxPanelSetBackend(gfx::Backend* b);
// Draws the panel into the current ImGui window.
void drawRxPanel(kaalapp::AppState& a);
// Disconnects the radio (at exit).
void rxPanelShutdown();
