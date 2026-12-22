// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// What to do when no window with OpenGL 3 can be opened (virtual machines, remote desktop, very old graphics drivers).
#pragma once

namespace kaalapp {
// Windows: runs the copy of the program in software-graphics\ (it has Mesa's software OpenGL beside it), waits for it and returns its exit
// code; -1 when there is none, or when this already is that copy. Elsewhere: -1.
int runWithSoftwareGraphics();
// Tells the user on stderr and (Windows, box) in a message box. A hidden run has nobody to press OK: no box there.
void showStartError(const char* text, bool box);
}  // namespace kaalapp
