// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "updater.h"
#include "update_check.h"
#include "dect2/common/u8file.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace fs = std::filesystem;

namespace kaalapp::update {
namespace {

// ---- SHA-256 (FIPS 180-4) ----
struct Sha {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t blk[64] = {};
    size_t used = 0;
    uint64_t bits = 0;
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            const uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void add(const uint8_t* p, size_t n) {
        bits += (uint64_t)n * 8;
        while (n) {
            const size_t k = std::min(n, 64 - used);
            std::copy(p, p + k, blk + used);
            used += k; p += k; n -= k;
            if (used == 64) { block(blk); used = 0; }
        }
    }
    std::string hex() {
        const uint64_t total = bits;
        const uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (used != 56) add(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(total >> (56 - 8 * i));
        add(len, 8);
        static const char* d = "0123456789abcdef";
        std::string out;
        for (uint32_t v : h) for (int s = 28; s >= 0; s -= 4) out += d[(v >> s) & 15];
        return out;
    }
};

#ifndef _WIN32
std::string q(const std::string& s) {   // a POSIX shell word
    std::string o = "'";
    for (char c : s) { if (c == '\'') o += "'\\''"; else o += c; }
    return o + "'";
}
#endif

std::string exePath() {
#ifdef _WIN32
    wchar_t b[32768];
    const DWORD n = GetModuleFileNameW(nullptr, b, 32768);
    if (!n || n >= 32768) return "";
    const std::u8string u = fs::path(std::wstring(b, n)).u8string();
    return std::string(u.begin(), u.end());
#elif defined(__APPLE__)
    char b[4096];
    uint32_t n = sizeof b;
    if (_NSGetExecutablePath(b, &n) != 0) return "";
    std::error_code ec;
    const fs::path p = fs::canonical(b, ec);
    return ec ? std::string(b) : p.string();
#else
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? "" : p.string();
#endif
}

bool writable(const fs::path& dir) {
    std::error_code ec;
    const fs::path t = dir / ".onair-kaal-write-test";
    FILE* f = dect2::u8fopen(t.string(), "wb");
    if (!f) return false;
    std::fclose(f);
    fs::remove(t, ec);
    return true;
}

fs::path stageDir() { return fs::temp_directory_path() / "onair-kaal-update"; }

std::mutex gMu;
Status gSt;
std::string gNewRoot;   // the unpacked new copy, once Ready
std::atomic<bool> gBusy{false};
std::string gFile;
long long gSize = -1;

void fail(const std::string& m) { std::lock_guard<std::mutex> l(gMu); gSt.state = State::Failed; gSt.message = m; }

void run(std::string version) {
    const std::string name = assetName(version);
    std::error_code ec;
    const fs::path dir = stageDir();
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    if (ec) return fail("Cannot make a folder for the download.");
    const std::string json = runCapture("curl -s -L -m 15 -H \"User-Agent: onair-kaal\" https://api.github.com/repos/adswill/onair-kaal/releases/tags/v" + version);
    const std::string base = "https://github.com/adswill/onair-kaal/releases/download/v" + version + "/";
    const std::string sums = runCapture("curl -s -L -f -m 30 " + base + "SHA256SUMS");
    const std::string want = sumFor(sums, name);
    if (want.empty()) return fail("The release has no checksum for this system's package.");
    const fs::path file = dir / name;
    { std::lock_guard<std::mutex> l(gMu); gFile = file.string(); gSize = assetSize(json, name); }
    runCapture("curl -s -L -f -m 1800 -o \"" + file.string() + "\" " + base + name);
    if (!fs::exists(file, ec) || fs::file_size(file, ec) == 0) return fail("The download did not finish (check the internet connection).");
    { std::lock_guard<std::mutex> l(gMu); gSt.state = State::Verifying; gSt.progress = 1; }
    if (sha256File(file.string()) != want) return fail("The download is damaged (its checksum does not match). Try again.");
    const fs::path out = dir / "new";
    fs::create_directories(out, ec);
#ifdef _WIN32
    runCapture("tar -xf \"" + file.string() + "\" -C \"" + out.string() + "\"");
#elif defined(__APPLE__)
    runCapture("ditto -x -k " + q(file.string()) + " " + q(out.string()));
#else
    runCapture("tar -xzf " + q(file.string()) + " -C " + q(out.string()));
#endif
    fs::path root;
    for (const auto& e : fs::directory_iterator(out, ec)) {
        if (!e.is_directory()) continue;
#ifdef __APPLE__
        if (e.path().extension() == ".app") root = e.path();
#else
        root = e.path();
#endif
    }
#ifdef _WIN32
    const bool ok = !root.empty() && fs::exists(root / "onair-kaal.exe", ec);
#elif defined(__APPLE__)
    const bool ok = !root.empty() && fs::exists(root / "Contents" / "MacOS" / "onair-kaal", ec);
#else
    const bool ok = !root.empty() && fs::exists(root / "onair-kaal", ec);
#endif
    if (!ok) return fail("The package could not be unpacked.");
    std::lock_guard<std::mutex> l(gMu);
    gNewRoot = root.string();
    gSt.state = State::Ready;
}

}  // namespace

std::string assetName(const std::string& version) {
#ifdef _WIN32
    return "onair-kaal-" + version + "-windows-x86_64.zip";
#elif defined(__APPLE__)
    return "onair-kaal-" + version + "-macos-arm64.zip";
#else
    return "onair-kaal-" + version + "-linux-x86_64.tar.gz";
#endif
}

std::string sha256(const uint8_t* data, size_t n) { Sha s; s.add(data, n); return s.hex(); }

std::string sha256File(const std::string& path) {
    FILE* f = dect2::u8fopen(path, "rb");
    if (!f) return "";
    Sha s;
    std::vector<uint8_t> b(1 << 16);
    size_t k;
    while ((k = std::fread(b.data(), 1, b.size(), f)) > 0) s.add(b.data(), k);
    const bool err = std::ferror(f);
    std::fclose(f);
    return err ? "" : s.hex();
}

std::string sumFor(const std::string& sums, const std::string& name) {
    size_t at = 0;
    while (at < sums.size()) {
        size_t end = sums.find('\n', at);
        if (end == std::string::npos) end = sums.size();
        std::string line = sums.substr(at, end - at);
        at = end + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t sp = line.find(' ');
        if (sp != 64) continue;
        size_t n = sp;
        while (n < line.size() && (line[n] == ' ' || line[n] == '*')) n++;
        if (line.substr(n) != name) continue;
        std::string h = line.substr(0, 64);
        for (char& c : h) c = (char)std::tolower((unsigned char)c);
        return h;
    }
    return "";
}

long long assetSize(const std::string& json, const std::string& name) {
    const size_t i = json.find("\"name\":\"" + name + "\"") != std::string::npos ? json.find("\"name\":\"" + name + "\"") : json.find("\"name\": \"" + name + "\"");
    if (i == std::string::npos) return -1;
    const size_t s = json.find("\"size\"", i);
    if (s == std::string::npos) return -1;
    const size_t c = json.find(':', s);
    if (c == std::string::npos) return -1;
    return std::strtoll(json.c_str() + c + 1, nullptr, 10);
}

std::string installTarget() {
    const std::string exe = exePath();
    if (exe.empty()) return "";
    std::error_code ec;
    fs::path p = dect2::u8file(exe);
#ifdef __APPLE__
    // .../OnAir KAAL.app/Contents/MacOS/onair-kaal: only a copy inside an app bundle updates itself
    const fs::path app = p.parent_path().parent_path().parent_path();
    if (app.extension() != ".app" || p.parent_path().filename() != "MacOS") return "";
    if (!writable(app.parent_path()) || !writable(app / "Contents")) return "";
    return app.string();
#else
    const fs::path dir = p.parent_path();
    if (fs::exists(dir / "CMakeCache.txt", ec) || fs::exists(dir.parent_path() / "CMakeCache.txt", ec)) return "";   // a build folder
    if (!writable(dir)) return "";
#ifndef _WIN32
    if (!writable(dir.parent_path())) return "";   // the folder is replaced whole
#endif
    const std::u8string u = dir.u8string();
    return std::string(u.begin(), u.end());
#endif
}

std::string installScript(const std::string& target, const std::string& newRoot, long pid, const std::string& relaunch) {
#ifdef _WIN32
    const std::string p = std::to_string(pid);
    return "@echo off\r\n"
           ":wait\r\n"
           "tasklist /FI \"PID eq " + p + "\" 2>NUL | find /I \"onair-kaal\" >NUL && (timeout /t 1 /nobreak >NUL & goto wait)\r\n"
           "robocopy \"" + newRoot + "\" \"" + target + "\" /E /NFL /NDL /NJH /NJS /NP >NUL\r\n" +
           relaunch + "\r\n";
#else
    return "#!/bin/sh\n"
           "# OnAir KAAL update: runs once the old copy has ended\n"
           "while kill -0 " + std::to_string(pid) + " 2>/dev/null; do sleep 0.2; done\n"
           "T=" + q(target) + "\nN=" + q(newRoot) + "\n"
           "rm -rf \"$T.old\"\n"
           "if mv \"$T\" \"$T.old\"; then\n"
           "  if mv \"$N\" \"$T\"; then rm -rf \"$T.old\"; else mv \"$T.old\" \"$T\"; fi\n"
           "fi\n" +
           relaunch + "\n";
#endif
}

bool canUpdate() {
    static const bool can = !installTarget().empty();
    return can;
}

void startDownload(const std::string& version) {
    {
        std::lock_guard<std::mutex> l(gMu);
        if (gBusy.load() || gSt.state == State::Ready) return;
        gSt = Status();
        gSt.state = State::Downloading;
        gFile.clear(); gSize = -1;
    }
    gBusy = true;
    std::thread([version] { run(version); gBusy = false; }).detach();
}

Status status() {
    std::lock_guard<std::mutex> l(gMu);
    Status s = gSt;
    if (s.state == State::Downloading && gSize > 0 && !gFile.empty()) {
        std::error_code ec;
        const auto n = fs::file_size(dect2::u8file(gFile), ec);
        if (!ec) s.progress = std::min(1.0, (double)n / (double)gSize);
    }
    return s;
}

bool startInstall() {
    std::string root;
    { std::lock_guard<std::mutex> l(gMu); if (gSt.state != State::Ready) return false; root = gNewRoot; }
    const std::string target = installTarget();
    if (target.empty()) { fail("This copy cannot update itself: download the new version instead."); return false; }
    std::error_code ec;
#ifdef _WIN32
    const fs::path script = stageDir() / "install.cmd";
    const std::string s = installScript(target, root, (long)GetCurrentProcessId(), "start \"\" \"" + target + "\\onair-kaal.exe\"");
#else
    const fs::path script = stageDir() / "install.sh";
#ifdef __APPLE__
    const std::string relaunch = "open \"$T\"";
#else
    const std::string relaunch = "cd \"$T\" && nohup ./onair-kaal >/dev/null 2>&1 &";
#endif
    const std::string s = installScript(target, root, (long)getpid(), relaunch);
#endif
    FILE* f = dect2::u8fopen(script.string(), "wb");
    if (!f) { fail("Cannot write the install step."); return false; }
    const bool wrote = std::fwrite(s.data(), 1, s.size(), f) == s.size();
    std::fclose(f);
    if (!wrote) { fail("Cannot write the install step."); return false; }
#ifdef _WIN32
    std::wstring cmd = L"cmd.exe /c \"" + script.wstring() + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) { fail("Cannot start the install step."); return false; }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
#else
    if (std::system(("nohup /bin/sh " + q(script.string()) + " >/dev/null 2>&1 &").c_str()) != 0) { fail("Cannot start the install step."); return false; }
#endif
    return true;
}

}  // namespace kaalapp::update
