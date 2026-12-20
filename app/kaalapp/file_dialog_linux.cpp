// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the file panels on Linux, through the desktop's own dialog program: zenity (GNOME and most others) or kdialog (KDE).
// With neither installed the panels return nothing and the typed path fields are used.
#include "file_dialog.h"
#include "file_dialog_images.h"
#include <cstdio>
#include <cstdlib>

namespace kaalapp {
namespace {

bool has(const char* program) { return std::system((std::string("command -v ") + program + " >/dev/null 2>&1").c_str()) == 0; }

// every argument is a fixed text of this file: nothing the user typed reaches the shell
std::vector<std::string> run(const std::string& cmd) {
    std::vector<std::string> out;
    FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r");
    if (!p) return out;
    std::string line;
    for (int c; (c = fgetc(p)) != EOF;) {
        if (c == '\n') { if (!line.empty()) out.push_back(line); line.clear(); }
        else line += (char)c;
    }
    if (!line.empty()) out.push_back(line);
    if (pclose(p) != 0) out.clear();   // cancelled
    return out;
}

enum class Kind { Open, OpenMany, Folder, Save };

std::vector<std::string> show(Kind kind, const std::string& title, const std::string& patterns) {
    if (has("zenity")) {
        std::string c = "zenity --file-selection --title='" + title + "'";
        if (kind == Kind::OpenMany) c += " --multiple --separator='\n'";
        if (kind == Kind::Folder) c += " --directory";
        if (kind == Kind::Save) c += " --save --filename=playlist.m3u8";
        if (!patterns.empty()) c += " --file-filter='" + patterns + "' --file-filter='*'";
        return run(c);
    }
    if (has("kdialog")) {
        const std::string filter = patterns.empty() ? "" : " '" + patterns + "'";
        std::string c = "kdialog --title '" + title + "' ";
        if (kind == Kind::Folder) c += "--getexistingdirectory \"$HOME\"";
        else if (kind == Kind::Save) c += "--getsavefilename \"$HOME/playlist.m3u8\"" + filter;
        else c += std::string(kind == Kind::OpenMany ? "--multiple --separate-output " : "") + "--getopenfilename \"$HOME\"" + filter;
        return run(c);
    }
    return {};
}

std::string first(const std::vector<std::string>& v) { return v.empty() ? std::string() : v.front(); }
const char* const kAudio = "*.wav *.flac *.mp3 *.ogg *.oga *.opus *.mka *.aiff *.aif *.m4a *.aac *.WAV *.FLAC *.MP3";

}  // namespace

std::string pickAudioFile() { return first(show(Kind::Open, "Choose an audio file to transmit", kAudio)); }
std::vector<std::string> pickAudioFiles() { return show(Kind::OpenMany, "Choose the songs to add", kAudio); }
std::string pickDocument() { return first(show(Kind::Open, "Choose a document to send", "*.pdf *.txt *.md *.csv *.ics *.jpg *.jpeg *.png *.gif *.epub")); }
std::string pickVideoFile() { return first(show(Kind::Open, "Choose a video to send", "*.mp4 *.mov *.m4v *.mkv *.webm *.avi *.MP4 *.MOV")); }
std::string pickFolder() { return first(show(Kind::Folder, "Choose a folder with songs", "")); }
std::string pickPlaylistToOpen() { return first(show(Kind::Open, "Open a playlist", "*.txt *.m3u8 *.m3u")); }
std::string pickPlaylistToSave() { return first(show(Kind::Save, "Save the playlist", "*.m3u8")); }
std::string pickImageFile() { return first(show(Kind::Open, "Choose a picture for the station", "*.png *.jpg *.jpeg *.bmp *.gif")); }

}  // namespace kaalapp
