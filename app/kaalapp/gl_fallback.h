// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// What to do when no window with OpenGL 3 can be opened (virtual machines, remote desktop, very old graphics drivers).
#pragma once

namespace kaalapp {
// Windows: runs the copy of the program in software-graphics\ (it has Mesa's software OpenGL beside it), waits for it and returns its exit
// code; -1 when there is none, or when this already is that copy. Elsewhere: -1.
int runWithSoftwareGraphics();
// Tells the user in a message box (Windows) and on stderr.
void showStartError(const char* text);
}  // namespace kaalapp
