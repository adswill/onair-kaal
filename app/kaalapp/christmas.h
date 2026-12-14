// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the look of a service with the Christmas theme (dect2::kaalm::ServiceTheme) on the Listen page. A string of lights on top, snow falling
// behind the text, a snow bank at the bottom, red, green and gold accents. Everything is drawn in code with ImGui draw lists and nothing takes a click.
// Window thread only. Order in one frame: begin(), the page top, scene() (it draws the lights and the snow, so what is drawn later stands in front),
// the page body in lightsHeight() less space, the bank's bankHeight(), end().
#pragma once
#include "imgui.h"

namespace kaalapp::christmas {

enum class Motion { Moving, Still, Off };   // Still: the lights and the snow on the ground, nothing moves

// The setting (Settings::serviceThemes: 0 not chosen yet, 1 on, 2 still, 3 off). Not chosen: on, or still when the system asks for less motion.
Motion motionOf(int setting);
bool systemReducedMotion();   // asked once; false where the system has no such question

// The look comes and goes over one second. asked: the selected service carries the theme.
void begin(bool asked, Motion m);
void end();
float amount();               // 0 not there .. 1 all of it
float lightsHeight();         // the room the light string and the snow bank need; 0 without the theme
float bankHeight();
void scene(ImVec2 a, ImVec2 b);   // from the top of the light string to the foot of the snow bank; draws into the current window, nothing at amount 0

// v blended to the theme's colour by amount()
ImVec4 songBar(ImVec4 v);
ImVec4 title(ImVec4 v);

}  // namespace kaalapp::christmas
