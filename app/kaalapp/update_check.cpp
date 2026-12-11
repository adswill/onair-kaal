// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "update_check.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace kaalapp {
namespace {

std::mutex gMu;
std::string gNewer;

std::vector<long> numbers(const std::string& v) {
    std::vector<long> out;
    size_t i = !v.empty() && (v[0] == 'v' || v[0] == 'V') ? 1 : 0;
    while (i < v.size() && std::isdigit((unsigned char)v[i])) {
        char* end = nullptr;
        out.push_back(std::strtol(v.c_str() + i, &end, 10));
        i = (size_t)(end - v.c_str());
        if (i < v.size() && v[i] == '.') i++;
        else break;
    }
    return out;
}

// the output of curl; "" when there is no curl or no network
std::string fetch(const char* url) { return runCapture(std::string("curl -s -L -m 10 -H \"User-Agent: onair-kaal\" ") + url); }

}  // namespace

std::string runCapture(const std::string& cmd) {
    std::string out;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return out;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    PROCESS_INFORMATION pi{};
    std::vector<char> line(cmd.begin(), cmd.end());
    line.push_back(0);
    const BOOL ok = CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);   // no console window flashes up
    CloseHandle(wr);
    if (ok) {
        char b[4096];
        DWORD n = 0;
        while (out.size() < (1u << 20) && ReadFile(rd, b, sizeof b, &n, nullptr) && n) out.append(b, n);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(rd);
#else
    if (FILE* p = popen((cmd + " 2>/dev/null").c_str(), "r")) {
        char b[4096];
        size_t n;
        while (out.size() < (1u << 20) && (n = fread(b, 1, sizeof b, p)) > 0) out.append(b, n);
        pclose(p);
    }
#endif
    return out;
}

bool isNewerVersion(const std::string& tag, const std::string& current) {
    std::vector<long> a = numbers(tag), b = numbers(current);
    if (a.empty() || b.empty()) return false;
    const size_t n = a.size() > b.size() ? a.size() : b.size();
    a.resize(n);
    b.resize(n);
    return a > b;
}

std::string tagFromReleaseJson(const std::string& json) {
    size_t i = json.find("\"tag_name\"");
    if (i == std::string::npos) return "";
    i = json.find(':', i);
    if (i == std::string::npos) return "";
    i = json.find('"', i);
    const size_t j = i == std::string::npos ? i : json.find('"', i + 1);
    if (j == std::string::npos || j - i > 32) return "";
    return json.substr(i + 1, j - i - 1);
}

void startUpdateCheck(const std::string& current) {
    std::thread([current] {
        const std::string tag = tagFromReleaseJson(fetch("https://api.github.com/repos/adswill/onair-kaal/releases/latest"));
        if (!isNewerVersion(tag, current)) return;
        std::lock_guard<std::mutex> l(gMu);
        gNewer = tag[0] == 'v' ? tag.substr(1) : tag;
    }).detach();
}

std::string newerRelease() {
    std::lock_guard<std::mutex> l(gMu);
    return gNewer;
}

void openInBrowser(const char* url) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", url, nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    const std::string c = std::string("open '") + url + "' >/dev/null 2>&1 &";
    (void)!std::system(c.c_str());
#else
    const std::string c = std::string("xdg-open '") + url + "' >/dev/null 2>&1 &";
    (void)!std::system(c.c_str());
#endif
}

}  // namespace kaalapp
