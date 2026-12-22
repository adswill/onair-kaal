// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "gl_fallback.h"
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#include <string>
#endif

namespace kaalapp {

int runWithSoftwareGraphics() {
#ifdef _WIN32
    if (GetEnvironmentVariableW(L"ONAIR_KAAL_SOFTWARE_GL", nullptr, 0) != 0) return -1;
    wchar_t self[32768];
    const DWORD n = GetModuleFileNameW(nullptr, self, 32768);
    if (n == 0 || n >= 32768) return -1;
    std::wstring dir(self, n);
    dir.resize(dir.find_last_of(L'\\') + 1);
    const std::wstring exe = dir + L"software-graphics\\onair-kaal.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return -1;
    SetEnvironmentVariableW(L"ONAIR_KAAL_SOFTWARE_GL", L"1");
    SetEnvironmentVariableW(L"GALLIUM_DRIVER", L"llvmpipe");
    std::wstring cmd = GetCommandLineW();
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) return -1;
    fprintf(stderr, "onair-kaal: this computer's graphics cannot open the window, using software graphics\n");
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
#else
    return -1;
#endif
}

void showStartError(const char* text, [[maybe_unused]] bool box) {
    fprintf(stderr, "onair-kaal: %s\n", text);
#ifdef _WIN32
    if (box) MessageBoxA(nullptr, text, "OnAir KAAL", MB_OK | MB_ICONERROR);
#endif
}

}  // namespace kaalapp
