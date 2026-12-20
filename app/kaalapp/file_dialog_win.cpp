// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the file panels on Windows (the system's own, IFileDialog). Paths in and out are UTF-8.
#include "file_dialog.h"
#include "file_dialog_images.h"
#include "app_log.h"
#include <windows.h>
#include <shobjidl.h>
#include <thread>

namespace kaalapp {
namespace {

std::string utf8(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s((size_t)n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string itemPath(IShellItem* item) {
    std::string out;
    PWSTR w = nullptr;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &w)) && w) { out = utf8(w); CoTaskMemFree(w); }
    return out;
}

enum class Kind { Open, OpenMany, Folder, Save };

std::vector<std::string> showHere(Kind kind, const wchar_t* title, const wchar_t* typeName, const wchar_t* pattern, HWND owner) {
    std::vector<std::string> out;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    IFileDialog* d = nullptr;
    const CLSID cls = kind == Kind::Save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (SUCCEEDED(CoCreateInstance(cls, nullptr, CLSCTX_INPROC_SERVER, IID_IFileDialog, (void**)&d))) {
        DWORD opt = 0;
        d->GetOptions(&opt);
        opt |= FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR;
        if (kind == Kind::OpenMany) opt |= FOS_ALLOWMULTISELECT;
        if (kind == Kind::Folder) opt |= FOS_PICKFOLDERS;
        d->SetOptions(opt);
        d->SetTitle(title);
        if (pattern) {
            const COMDLG_FILTERSPEC types[] = {{typeName, pattern}, {L"All files", L"*.*"}};
            d->SetFileTypes(2, types);
        }
        if (kind == Kind::Save) { d->SetFileName(L"playlist.m3u8"); d->SetDefaultExtension(L"m3u8"); }
        logLine("file window: showing");
        const HRESULT shown = d->Show(owner);
        logLine("file window: closed, code " + std::to_string((long)shown));
        if (SUCCEEDED(shown)) {
            if (kind == Kind::OpenMany) {
                IFileOpenDialog* od = nullptr;
                IShellItemArray* all = nullptr;
                if (SUCCEEDED(d->QueryInterface(IID_IFileOpenDialog, (void**)&od)) && SUCCEEDED(od->GetResults(&all))) {
                    DWORD n = 0;
                    all->GetCount(&n);
                    for (DWORD i = 0; i < n; i++) {
                        IShellItem* it = nullptr;
                        if (SUCCEEDED(all->GetItemAt(i, &it))) { const std::string p = itemPath(it); if (!p.empty()) out.push_back(p); it->Release(); }
                    }
                    all->Release();
                }
                if (od) od->Release();
            } else {
                IShellItem* it = nullptr;
                if (SUCCEEDED(d->GetResult(&it))) { const std::string p = itemPath(it); if (!p.empty()) out.push_back(p); it->Release(); }
            }
        }
        d->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return out;
}

// The panel runs on a thread of its own. It needs a single-threaded COM apartment, and the window's thread may already be multithreaded
// (the audio library sets that), where the panel stops responding. Meanwhile this thread keeps answering the window's messages.
std::vector<std::string> show(Kind kind, const wchar_t* title, const wchar_t* typeName, const wchar_t* pattern) {
    const HWND owner = GetActiveWindow();
    logLine("file window: opening \"" + utf8(title) + "\"");
    const HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::vector<std::string> out;
    std::thread t([&] { out = showHere(kind, title, typeName, pattern, owner); SetEvent(done); });
    while (MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    t.join();
    CloseHandle(done);
    logLine("file window: " + std::to_string(out.size()) + " file(s) chosen");
    return out;
}

std::string first(const std::vector<std::string>& v) { return v.empty() ? std::string() : v.front(); }
const wchar_t* const kAudio = L"*.wav;*.flac;*.mp3;*.ogg;*.oga;*.opus;*.mka;*.aiff;*.aif;*.m4a;*.aac";

}  // namespace

std::string pickAudioFile() { return first(show(Kind::Open, L"Choose an audio file to transmit", L"Audio files", kAudio)); }
std::vector<std::string> pickAudioFiles() { return show(Kind::OpenMany, L"Choose the songs to add", L"Audio files", kAudio); }
std::string pickDocument() { return first(show(Kind::Open, L"Choose a document to send", L"Documents", L"*.pdf;*.txt;*.md;*.csv;*.ics;*.jpg;*.jpeg;*.png;*.gif;*.epub")); }
std::string pickVideoFile() { return first(show(Kind::Open, L"Choose a video to send", L"Videos", L"*.mp4;*.mov;*.m4v;*.mkv;*.webm;*.avi")); }
std::string pickFolder() { return first(show(Kind::Folder, L"Choose a folder with songs", nullptr, nullptr)); }
std::string pickPlaylistToOpen() { return first(show(Kind::Open, L"Open a playlist", L"Playlists", L"*.txt;*.m3u8;*.m3u")); }
std::string pickPlaylistToSave() { return first(show(Kind::Save, L"Save the playlist", L"Playlists", L"*.m3u8")); }
std::string pickImageFile() { return first(show(Kind::Open, L"Choose a picture for the station", L"Pictures", L"*.png;*.jpg;*.jpeg;*.bmp;*.gif")); }

}  // namespace kaalapp
