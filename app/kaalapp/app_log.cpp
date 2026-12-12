// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "app_log.h"
#include "dect2/common/u8file.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <windows.h>

#endif

// localtime() shares one buffer between threads: use the thread-safe forms
static std::tm localTm(std::time_t t) {
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    return lt;
}

namespace kaalapp {
namespace {

std::mutex mu;
FILE* file = nullptr;
std::string path, last;   // the last line written: what the program was doing when it stopped
std::atomic<double> alive{0};
std::thread watcher;
std::mutex quitMu;
std::condition_variable quitCv;
bool quit = false;
// The program can end without logStop() (the restart with software graphics does): a thread still running then would abort it. Declared
// last, so it is cleared up before everything it uses.
struct AtExit { ~AtExit() { logStop(); } } atExit;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// crash: called from the crash handler, maybe on a thread that holds mu already; it does not wait for the lock (that hung the crash).
void write(const std::string& text, bool remember, bool crash = false) {
    std::unique_lock<std::mutex> l(mu, std::defer_lock);
    if (crash) { if (!l.try_lock()) return; } else l.lock();
    if (!file) return;
    if (!crash && std::ftell(file) > (long)(4u << 20)) {   // a long run: the log turns over at 4 MB instead of growing for weeks
        std::fclose(file);
        std::error_code ec;
        const std::filesystem::path p = dect2::u8file(path);
        std::filesystem::rename(p, std::filesystem::path(p).replace_filename("kaal.old.log"), ec);
        file = dect2::u8fopen(path, "ab");
        if (!file) return;
    }
    const std::time_t t = std::time(nullptr);
    char at[32] = "";
    const std::tm lt = localTm(t);
    std::strftime(at, sizeof at, "%Y-%m-%d %H:%M:%S", &lt);
    std::fprintf(file, "%s  %s\n", at, text.c_str());
    std::fflush(file);   // a frozen or crashed program has already written everything
    if (remember) last = text;
}

void watch(double hangSec) {
    bool hung = false;
    double since = 0;
    std::unique_lock<std::mutex> l(quitMu);
    while (!quitCv.wait_for(l, std::chrono::duration<double>(hangSec / 5), [] { return quit; })) {
        const double a = alive.load(), quiet = now() - a;
        if (!hung && quiet > hangSec) {
            std::string was;
            { std::lock_guard<std::mutex> g(mu); was = last; }
            write("NOT RESPONDING: the window has not been redrawn for " + std::to_string((int)(quiet + 0.5)) + " s. Last thing done: " + was, false);
            hung = true;
            since = a;
        } else if (hung && a != since) {
            write("responding again after " + std::to_string((int)(a - since + 0.5)) + " s", false);
            hung = false;
        }
    }
}

#ifdef _WIN32
LONG WINAPI crashed(EXCEPTION_POINTERS* e) {
    char b[128];
    HMODULE m = nullptr;
    wchar_t name[MAX_PATH] = L"?";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)e->ExceptionRecord->ExceptionAddress, &m);
    if (m) GetModuleFileNameW(m, name, MAX_PATH);
    const wchar_t* base = wcsrchr(name, L'\\');
    std::snprintf(b, sizeof b, "CRASHED: error 0x%08lX in %ls at offset 0x%llX", (unsigned long)e->ExceptionRecord->ExceptionCode, base ? base + 1 : name,
                  (unsigned long long)((char*)e->ExceptionRecord->ExceptionAddress - (char*)m));
    write(b, false, true);
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

}  // namespace

void logStart(const std::string& dir, const std::string& version, double hangSec) {
    logStop();
    std::error_code ec;
    const std::filesystem::path d = dect2::u8file(dir);
    std::filesystem::create_directories(d, ec);
    if (std::filesystem::file_size(d / "kaal.log", ec) > (1u << 20) && !ec) std::filesystem::rename(d / "kaal.log", d / "kaal.old.log", ec);
    {
        std::lock_guard<std::mutex> l(mu);
        path = dir + "/kaal.log";
        file = dect2::u8fopen(path, "ab");
    }
    std::string system = "unknown system";
#ifdef _WIN32
    system = "Windows";
    typedef LONG(WINAPI * Fn)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (Fn f = (Fn)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"); f && f(&v) == 0) system += " build " + std::to_string(v.dwBuildNumber);
    SetUnhandledExceptionFilter(crashed);
#elif defined(__APPLE__)
    system = "macOS";
#else
    system = "Linux";
#endif
    write("---- OnAir KAAL " + version + " started, " + system + " ----", true);
    alive = now();
    quit = false;
    watcher = std::thread(watch, hangSec);
}

void logStop() {
    if (watcher.joinable()) {
        { std::lock_guard<std::mutex> l(quitMu); quit = true; }
        quitCv.notify_all();
        watcher.join();
        write("closed normally", true);
    }
    std::lock_guard<std::mutex> l(mu);
    if (file) std::fclose(file);
    file = nullptr;
}

void logLine(const std::string& text) { write(text, true); }
void logAlive() { alive = now(); }
std::string logPath() { std::lock_guard<std::mutex> l(mu); return file ? path : std::string(); }

}  // namespace kaalapp
