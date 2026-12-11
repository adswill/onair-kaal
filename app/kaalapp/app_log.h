// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: a plain text log (kaal.log in the settings folder) for finding out why the program froze or crashed on someone's computer.
// It records what the program was doing, and a watching thread writes a line when the window stops being redrawn. It never leaves the computer.
#pragma once
#include <string>

namespace kaalapp {

// Starts the log in `dir`. A log over 1 MB is moved to kaal.old.log first. hangSec: how long without logAlive() counts as not responding.
void logStart(const std::string& dir, const std::string& version, double hangSec = 5.0);
void logStop();
void logLine(const std::string& text);   // from any thread; does nothing before logStart
void logAlive();                         // the window thread calls this every time round its loop
std::string logPath();                   // "" before logStart

}  // namespace kaalapp
