// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// What the OpenGL back end (app/gfx/gfx_gl.cpp, Linux and Windows) takes from the rest of the OnAir program, as no-ops for onair-kaal: the Wayland
// flag (OnAir's main window sets it; here the swap interval stays at 1) and the frame statistics of render_caps.cpp (DECT2_FRAMETIME, software
// renderer detection), which need OnAir's settings store and App. Local to this repository: tools/sync_from_onair.sh never touches app/release.
#include "gfx/render_caps.h"

bool gWayland = false;

namespace rcaps {
void detect(const char*) {}
double frameStart() { return 0; }
void frameDone(double) {}
}   // namespace rcaps
