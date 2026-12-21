// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA Link discovery (docs/KA-LINK.md section 1): the manifest folder, parsing <app>.json, and "is the pid still running".
#include "dect2/kalink/kalink.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <signal.h>
#endif

namespace dect2::kalink {
namespace fs = std::filesystem;

std::string defaultManifestDir() {
    auto env = [](const char* k) { const char* v = std::getenv(k); return std::string(v ? v : ""); };
#if defined(_WIN32)
    std::string b = env("LOCALAPPDATA");
    return b.empty() ? std::string() : (fs::path(b) / "KA Link" / "apps").string();
#elif defined(__APPLE__)
    std::string h = env("HOME");
    return h.empty() ? std::string() : (fs::path(h) / "Library" / "Application Support" / "KA Link" / "apps").string();
#else
    std::string x = env("XDG_RUNTIME_DIR");
    if (!x.empty()) return (fs::path(x) / "ka-link" / "apps").string();
    std::string h = env("HOME");
    return h.empty() ? std::string() : (fs::path(h) / ".local" / "state" / "ka-link" / "apps").string();
#endif
}

bool parseManifest(const std::string& text, Manifest& out, std::string& err) {
    mcp::Json j;
    if (!mcp::parseJson(text, j, err)) return false;
    if (!j.isObj()) { err = "manifest is not an object"; return false; }
    Manifest m;
    m.app = j.strOr("app");
    m.name = j.strOr("name", m.app);
    m.version = j.strOr("version");
    m.token = j.strOr("token");
    double port = j.numOr("port", 0), pid = j.numOr("pid", 0);
    if (port < 1 || port > 65535) { err = "bad port"; return false; }
    if (pid < 1) { err = "bad pid"; return false; }
    m.port = int(port);
    m.pid = long(pid);
    const mcp::Json* pr = j.get("protocol");
    if (pr && pr->isArr() && !pr->arr.empty()) {
        m.protoMajor = int(pr->arr[0].num);
        m.protoMinor = pr->arr.size() > 1 ? int(pr->arr[1].num) : 0;
    }
    if (m.app.empty()) { err = "no app id"; return false; }
    out = m;
    return true;
}

bool pidRunning(long pid) {
    if (pid < 1) return false;
#ifdef _WIN32
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, DWORD(pid));
    if (!h) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
#else
    return kill(pid_t(pid), 0) == 0 || errno == EPERM;   // EPERM: it exists but belongs to someone else
#endif
}

std::vector<Manifest> scanManifests(const std::string& dir) {
    std::vector<Manifest> out;
    if (dir.empty()) return out;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (p.extension() != ".json") continue;
        std::ifstream f(p, std::ios::binary);
        if (!f) continue;
        std::ostringstream ss;
        ss << f.rdbuf();
        Manifest m;
        std::string err;
        if (!parseManifest(ss.str(), m, err)) continue;
        if (!pidRunning(m.pid)) continue;   // a stale file left by a crashed app
        m.appId = p.stem().string();
        out.push_back(m);
    }
    return out;
}

std::vector<ModeInfo> parseModes(const mcp::Json& arr) {
    std::vector<ModeInfo> out;
    if (!arr.isArr()) return out;
    auto strs = [](const mcp::Json* a) { std::vector<std::string> v; if (a && a->isArr()) for (auto& e : a->arr) if (e.isStr()) v.push_back(e.str); return v; };
    for (const mcp::Json& m : arr.arr) {
        if (!m.isObj()) continue;
        ModeInfo mi;
        mi.id = m.strOr("id");
        if (mi.id.empty()) continue;
        mi.name = m.strOr("name", mi.id);
        mi.family = m.strOr("family");
        mi.group = m.strOr("group", "KA modes");
        mi.help = m.strOr("help");
        mi.rx = m.boolOr("rx", false);
        mi.tx = m.boolOr("tx", false);
        mi.rate = m.numOr("rate", 0);
        mi.width = m.numOr("width", 0);
        if (const mcp::Json* r = m.get("rates"); r && r->isArr()) for (auto& e : r->arr) if (e.isNum()) mi.rates.push_back(e.num);
        mi.outputs = strs(m.get("outputs"));
        mi.txInputs = strs(m.get("tx_inputs"));
        if (const mcp::Json* s = m.get("settings"); s && s->isArr()) mi.settings = s->arr;
        out.push_back(std::move(mi));
    }
    return out;
}

}  // namespace dect2::kalink
