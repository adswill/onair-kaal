// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

#include "process.h"

#include <cstdlib>
#include <filesystem>
#include <system_error>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace {

std::string ownDirectory() {
#if defined(_WIN32)
    char buf[4096];
    const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof(buf));
    if (n == 0 || n >= sizeof(buf)) return std::string();
    return std::filesystem::path(std::string(buf, n)).parent_path().string();
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t sz = sizeof(buf);
    if (_NSGetExecutablePath(buf, &sz) != 0) return std::string();
    std::error_code ec;
    const auto p = std::filesystem::weakly_canonical(buf, ec);
    return ec ? std::string() : p.parent_path().string();
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return std::string();
    return std::filesystem::path(std::string(buf, static_cast<size_t>(n))).parent_path().string();
#endif
}

bool isFile(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec);
}

#ifdef _WIN32
// cmd.exe drops the first and the last quote of a command that starts with one: a second pair keeps it whole
std::string forShell(const std::string& c) { return "\"" + c + "\""; }
#else
const std::string& forShell(const std::string& c) { return c; }
#endif

}  // namespace

std::string findTool(const char* name) {
    std::string file = name;
#ifdef _WIN32
    if (file.size() < 4 || file.compare(file.size() - 4, 4, ".exe") != 0) file += ".exe";
    const char sep = ';';
#else
    const char sep = ':';
#endif
    const std::string own = ownDirectory();
    if (!own.empty() && isFile(std::filesystem::path(own) / file)) return (std::filesystem::path(own) / file).string();
    std::string dirs;
    if (const char* path = std::getenv("PATH")) dirs = path;
#ifdef __APPLE__
    dirs += std::string(1, sep) + "/opt/homebrew/bin" + sep + "/usr/local/bin";
#endif
    size_t pos = 0;
    while (pos <= dirs.size()) {
        size_t e = dirs.find(sep, pos);
        if (e == std::string::npos) e = dirs.size();
        const std::string d = dirs.substr(pos, e - pos);
        if (!d.empty() && isFile(std::filesystem::path(d) / file)) return (std::filesystem::path(d) / file).string();
        pos = e + 1;
    }
    return std::string();
}

std::string ffmpegMissingMessage() {
    return "Sending video needs the ffmpeg program. Put it next to the app or install it (for example: sudo apt install ffmpeg) and try again.";
}

std::string shellQuote(const std::string& s) {
#ifdef _WIN32
    std::string o = "\"";
    for (char c : s) o += c == '"' ? std::string("\\\"") : std::string(1, c);
    return o + "\"";
#else
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
#endif
}

const char* nullDevice() {
#ifdef _WIN32
    return "NUL";
#else
    return "/dev/null";
#endif
}

FILE* processOpen(const std::string& cmd) {
#ifdef _WIN32
    return _popen(forShell(cmd).c_str(), "r");
#else
    return popen(cmd.c_str(), "r");
#endif
}

int processClose(FILE* p) {
#ifdef _WIN32
    return _pclose(p);
#else
    const int st = pclose(p);
    return st != -1 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}

int processRun(const std::string& cmd) {
#ifdef _WIN32
    return std::system(forShell(cmd).c_str());
#else
    const int st = std::system(cmd.c_str());
    return st != -1 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}
