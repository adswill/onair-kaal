// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL engine: helper programs (ffmpeg, ffprobe) and running them, the same on macOS, Linux and Windows.
#pragma once
#include <cstdio>
#include <string>

// A helper program: the copy next to the app first, then the folders of PATH (and on macOS the Homebrew folders, an app started from the Finder has a
// short PATH). The full path, or "" when it is not found. No ffmpeg is bundled.
std::string findTool(const char* name);
// The words when ffmpeg is not found (the same style as the video file reader).
std::string ffmpegMissingMessage();
// One argument for a command line (single quotes for the shell, double quotes on Windows).
std::string shellQuote(const std::string& s);
// The empty output (/dev/null, NUL).
const char* nullDevice();
// A command through the shell, reading its output (popen) and waiting for it (system). processClose and processRun give the exit code (-1: it could not
// be run, or ended in another way).
FILE* processOpen(const std::string& cmd);
int processClose(FILE* p);
int processRun(const std::string& cmd);
