// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "now_playing.h"
#include "update_check.h"
#include "settings.h"
#include "net/netcompat.h"
#include "dect2/net/netgate.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace kaalapp {

namespace {

std::filesystem::path fsPath(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

int64_t nowSec() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string lower(std::string s) { for (char& c : s) c = (char)std::tolower((unsigned char)c); return s; }

std::vector<std::string> splitTabs(const std::string& line) {
    std::vector<std::string> f;
    size_t a = 0;
    for (;;) {
        const size_t t = line.find('\t', a);
        f.push_back(line.substr(a, t == std::string::npos ? std::string::npos : t - a));
        if (t == std::string::npos) break;
        a = t + 1;
    }
    return f;
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\r')) i++;
    return s.substr(i);
}

// ---- JSON
struct JsonReader {
    const std::string& t;
    size_t i = 0;
    bool ok = true;
    void ws() { while (i < t.size() && std::isspace((unsigned char)t[i])) i++; }
    static void utf8(std::string& o, uint32_t c) {
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xC0 | (c >> 6)); o += (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { o += (char)(0xE0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
        else { o += (char)(0xF0 | (c >> 18)); o += (char)(0x80 | ((c >> 12) & 0x3F)); o += (char)(0x80 | ((c >> 6) & 0x3F)); o += (char)(0x80 | (c & 0x3F)); }
    }
    uint32_t hex4() {
        if (i + 4 > t.size()) { ok = false; return 0; }
        const uint32_t v = (uint32_t)std::strtoul(t.substr(i, 4).c_str(), nullptr, 16);
        i += 4;
        return v;
    }
    std::string str() {
        std::string o;
        i++;   // the opening quote
        while (i < t.size() && t[i] != '"') {
            char c = t[i++];
            if (c != '\\') { o += c; continue; }
            if (i >= t.size()) { ok = false; break; }
            c = t[i++];
            switch (c) {
                case 'n': o += '\n'; break;
                case 't': o += '\t'; break;
                case 'r': o += '\r'; break;
                case 'b': o += '\b'; break;
                case 'f': o += '\f'; break;
                case 'u': {
                    uint32_t u = hex4();
                    if (u >= 0xD800 && u < 0xDC00 && i + 1 < t.size() && t[i] == '\\' && t[i + 1] == 'u') {
                        i += 2;
                        const uint32_t lo = hex4();
                        u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8(o, u);
                    break;
                }
                default: o += c;
            }
        }
        if (i >= t.size()) ok = false;
        i++;   // the closing quote
        return o;
    }
    Json value(int depth) {
        Json j;
        ws();
        if (i >= t.size() || depth > 64) { ok = false; return j; }
        const char c = t[i];
        if (c == '{') {
            j.type = Json::Object;
            i++; ws();
            if (i < t.size() && t[i] == '}') { i++; return j; }
            while (ok) {
                ws();
                if (i >= t.size() || t[i] != '"') { ok = false; break; }
                const std::string k = str();
                ws();
                if (i >= t.size() || t[i] != ':') { ok = false; break; }
                i++;
                j.o[k] = value(depth + 1);
                ws();
                if (i < t.size() && t[i] == ',') { i++; continue; }
                if (i < t.size() && t[i] == '}') { i++; break; }
                ok = false;
            }
        } else if (c == '[') {
            j.type = Json::Array;
            i++; ws();
            if (i < t.size() && t[i] == ']') { i++; return j; }
            while (ok) {
                j.a.push_back(value(depth + 1));
                ws();
                if (i < t.size() && t[i] == ',') { i++; continue; }
                if (i < t.size() && t[i] == ']') { i++; break; }
                ok = false;
            }
        } else if (c == '"') { j.type = Json::String; j.s = str(); }
        else if (t.compare(i, 4, "true") == 0) { j.type = Json::Bool; j.b = true; i += 4; }
        else if (t.compare(i, 5, "false") == 0) { j.type = Json::Bool; i += 5; }
        else if (t.compare(i, 4, "null") == 0) { i += 4; }
        else {
            char* e = nullptr;
            j.n = std::strtod(t.c_str() + i, &e);
            if (e == t.c_str() + i) { ok = false; return j; }
            j.type = Json::Number;
            i = (size_t)(e - t.c_str());
        }
        return j;
    }
};

const Json& nullJson() { static const Json n; return n; }

std::string artistsOf(const Json& item) {
    std::string a;
    for (const Json& x : item["artists"].a) {
        if (x["name"].s.empty()) continue;
        if (!a.empty()) a += ", ";
        a += x["name"].s;
    }
    if (a.empty()) a = item["show"]["name"].s;   // a podcast episode
    return a;
}

std::string titleOf(const Json& item) {
    const std::string a = artistsOf(item), t = item["name"].s;
    return a.empty() ? t : a + " - " + t;
}

// the picture closest to 300 pixels wide: big enough for the cover, small enough to fetch quickly
std::string imageOf(const Json& images) {
    std::string best;
    double bw = 1e9;
    for (const Json& im : images.a) {
        const double w = im["width"].n > 0 ? im["width"].n : 640;
        const double d = std::fabs(w - 300);
        if (!im["url"].s.empty() && d < bw) { bw = d; best = im["url"].s; }
    }
    return best;
}

// ---- running curl with what must not show in the process list (tokens) in a config file only this user can read
std::string curlConfig(const std::vector<std::pair<std::string, std::string>>& lines, long& http) {
    static std::atomic<unsigned> seq{0};
    const std::string path = configDir() + "/spotify_req_" + std::to_string(++seq) + ".txt";
    {
        std::ofstream f(fsPath(path), std::ios::binary | std::ios::trunc);
        if (!f) { http = 0; return ""; }
#ifndef _WIN32
        ::chmod(path.c_str(), 0600);
#endif
        for (const auto& kv : lines) {
            std::string v;
            for (char c : kv.second) { if (c == '"' || c == '\\') v += '\\'; if (c != '\n' && c != '\r') v += c; }
            f << kv.first << " = \"" << v << "\"\n";
        }
        f << "write-out = \"\\n%{http_code}\"\n";
    }
    std::string out = runCapture("curl -s -m 15 -K \"" + path + "\"");
    std::error_code ec;
    std::filesystem::remove(fsPath(path), ec);
    const size_t nl = out.rfind('\n');
    http = nl == std::string::npos ? 0 : std::atol(out.c_str() + nl + 1);
    if (nl != std::string::npos) out.resize(nl);
    return out;
}

std::string randomKey(size_t n) {
    static const char* k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    std::random_device rd;
    std::string s;
    for (size_t i = 0; i < n; i++) s += k[rd() % 66];
    return s;
}

std::string urlDecode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '+') o += ' ';
        else if (s[i] == '%' && i + 2 < s.size()) { o += (char)std::strtol(s.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
        else o += s[i];
    }
    return o;
}

std::string param(const std::string& query, const std::string& key) {
    size_t a = 0;
    while (a < query.size()) {
        size_t e = query.find('&', a);
        if (e == std::string::npos) e = query.size();
        const std::string kv = query.substr(a, e - a);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos && kv.substr(0, eq) == key) return urlDecode(kv.substr(eq + 1));
        a = e + 1;
    }
    return "";
}

bool takeTokens(const std::string& body, long http, SpotifyTokens& t, std::string& why) {
    const Json j = Json::parse(body);
    if (http != 200 || j["access_token"].s.empty()) {
        why = j["error_description"].s.empty() ? (http ? "Spotify said no (" + std::to_string(http) + ")." : "No answer from Spotify (is there a network?).")
                                               : "Spotify: " + j["error_description"].s;
        return false;
    }
    t.access = j["access_token"].s;
    if (!j["refresh_token"].s.empty()) t.refresh = j["refresh_token"].s;
    t.expires = nowSec() + (int64_t)(j["expires_in"].n > 0 ? j["expires_in"].n : 3600) - 60;
    return true;
}

#ifdef _WIN32
// the PowerShell script as -EncodedCommand (UTF-16LE in base64): nothing to quote
std::string encodedPowerShell(const std::string& script) {
    std::string u16;
    for (unsigned char c : script) { u16 += (char)c; u16 += '\0'; }   // the script is ASCII
    static const char* b = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    size_t i = 0;
    for (; i + 2 < u16.size(); i += 3) {
        const uint32_t v = (uint8_t)u16[i] << 16 | (uint8_t)u16[i + 1] << 8 | (uint8_t)u16[i + 2];
        o += b[v >> 18]; o += b[(v >> 12) & 63]; o += b[(v >> 6) & 63]; o += b[v & 63];
    }
    if (i + 1 == u16.size()) { const uint32_t v = (uint8_t)u16[i] << 16; o += b[v >> 18]; o += b[(v >> 12) & 63]; o += "=="; }
    else if (i + 2 == u16.size()) { const uint32_t v = (uint8_t)u16[i] << 16 | (uint8_t)u16[i + 1] << 8; o += b[v >> 18]; o += b[(v >> 12) & 63]; o += b[(v >> 6) & 63]; o += '='; }
    return o;
}
#endif

}  // namespace

// ---------------------------------------------------------------- pure helpers

std::string NowPlaying::text() const { return artist.empty() ? title : artist + " - " + title; }

const Json& Json::operator[](const std::string& key) const {
    if (type != Object) return nullJson();
    const auto it = o.find(key);
    return it == o.end() ? nullJson() : it->second;
}
const Json& Json::operator[](size_t i) const { return type == Array && i < a.size() ? a[i] : nullJson(); }
Json Json::parse(const std::string& text) {
    JsonReader r{text};
    Json j = r.value(0);
    return r.ok ? j : Json();
}

NowPlaying parsePlayerLine(const std::string& line, double timeScale) {
    NowPlaying n;
    const std::vector<std::string> f = splitTabs(trim(line));
    const std::string st = lower(f[0]);
    if (f.size() < 2 || st == "none" || st == "stopped" || st == "closed" || st.empty()) return n;
    n.title = f[1];
    n.artist = f.size() > 2 ? f[2] : "";
    n.album = f.size() > 3 ? f[3] : "";
    n.durationSec = f.size() > 4 ? (int)std::lround(std::atof(f[4].c_str()) * timeScale) : 0;
    n.positionSec = f.size() > 5 ? (int)std::lround(std::atof(f[5].c_str()) * timeScale) : 0;
    n.artUrl = f.size() > 6 ? f[6] : "";
    n.playing = st == "playing";
    n.found = !n.title.empty();
    return n;
}

NowPlaying parseSpotifyCurrent(const std::string& json) {
    NowPlaying n;
    const Json j = Json::parse(json);
    const Json& item = j["item"];
    if (item.type != Json::Object || item["name"].s.empty()) return n;
    n.found = true;
    n.playing = j["is_playing"].b;
    n.title = item["name"].s;
    n.artist = artistsOf(item);
    n.album = item["album"]["name"].s;
    n.durationSec = (int)std::lround(item["duration_ms"].n / 1000);
    n.positionSec = (int)std::lround(j["progress_ms"].n / 1000);
    n.artUrl = imageOf(item["album"]["images"]);
    if (n.artUrl.empty()) n.artUrl = imageOf(item["images"]);
    return n;
}

std::vector<std::string> parseSpotifyQueue(const std::string& json, size_t max) {
    std::vector<std::string> v;
    const Json j = Json::parse(json);
    for (const Json& it : j["queue"].a) {
        if (v.size() >= max) break;
        if (!it["name"].s.empty()) v.push_back(titleOf(it));
    }
    return v;
}

std::string sha256(const std::string& data) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::string m = data;
    const uint64_t bits = (uint64_t)data.size() * 8;
    m += (char)0x80;
    while (m.size() % 64 != 56) m += '\0';
    for (int i = 7; i >= 0; i--) m += (char)(bits >> (i * 8));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)(uint8_t)m[off + 4 * i] << 24 | (uint32_t)(uint8_t)m[off + 4 * i + 1] << 16 | (uint32_t)(uint8_t)m[off + 4 * i + 2] << 8 | (uint8_t)m[off + 4 * i + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25), ch = (e & f) ^ (~e & g), t1 = hh + S1 + ch + K[i] + w[i];
            const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22), mj = (a & b) ^ (a & c) ^ (b & c), t2 = S0 + mj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    std::string o;
    for (uint32_t v : h) { o += (char)(v >> 24); o += (char)(v >> 16); o += (char)(v >> 8); o += (char)v; }
    return o;
}

std::string base64Url(const std::string& d) {
    static const char* b = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string o;
    size_t i = 0;
    for (; i + 2 < d.size(); i += 3) {
        const uint32_t v = (uint8_t)d[i] << 16 | (uint8_t)d[i + 1] << 8 | (uint8_t)d[i + 2];
        o += b[v >> 18]; o += b[(v >> 12) & 63]; o += b[(v >> 6) & 63]; o += b[v & 63];
    }
    if (i + 1 == d.size()) { const uint32_t v = (uint8_t)d[i] << 16; o += b[v >> 18]; o += b[(v >> 12) & 63]; }
    else if (i + 2 == d.size()) { const uint32_t v = (uint8_t)d[i] << 16 | (uint8_t)d[i + 1] << 8; o += b[v >> 18]; o += b[(v >> 12) & 63]; o += b[(v >> 6) & 63]; }
    return o;
}

std::string pkceChallenge(const std::string& verifier) { return base64Url(sha256(verifier)); }

std::string urlEncode(const std::string& s) {
    std::string o;
    char h[4];
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') o += (char)c;
        else { std::snprintf(h, sizeof h, "%%%02X", c); o += h; }
    }
    return o;
}

// ---------------------------------------------------------------- this computer's player

NowPlaying readThisComputer(std::string& why) {
    why.clear();
    if (!dect2::netgate::programAllowed()) { why = dect2::netgate::kNoProgram; return {}; }
#if defined(__APPLE__)
    // pgrep first: an AppleScript for an app that is not installed would ask where it is
    auto running = [](const char* name) { return !trim(runCapture(std::string("pgrep -x ") + name + " 2>/dev/null")).empty(); };
    auto ask = [](const char* app, const char* lenExpr, const char* art) {
        const std::string q = std::string("osascript") +
            " -e 'tell application \"" + app + "\"'" +
            " -e 'set s to player state as string'" +
            " -e 'if s is \"stopped\" then return \"stopped\"'" +
            " -e 'set t to current track'" +
            " -e 'return s & tab & (name of t) & tab & (artist of t) & tab & (album of t) & tab & (" + lenExpr + ") & tab & ((player position) as integer) & tab & " + art + "'" +
            " -e 'end tell' 2>/dev/null";
        return runCapture(q);
    };
    if (running("Spotify")) {
        const NowPlaying n = parsePlayerLine(ask("Spotify", "(duration of t) div 1000", "(artwork url of t)"), 1.0);
        if (n.found) return n;
    }
    if (running("Music")) {
        const NowPlaying n = parsePlayerLine(ask("Music", "(duration of t) as integer", "\"\""), 1.0);
        if (n.found) return n;
    }
    why = "Nothing is playing in Spotify or Music on this computer. (The first time, macOS asks whether OnAir KAAL may read the player: say OK.)";
    return {};
#elif defined(_WIN32)
    static const std::string script = encodedPowerShell(
        "[Console]::OutputEncoding=[Text.Encoding]::UTF8;"
        "Add-Type -AssemblyName System.Runtime.WindowsRuntime;"
        "$at=([System.WindowsRuntimeSystemExtensions].GetMethods()|?{$_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'})[0];"
        "function W($o,$t){$k=$at.MakeGenericMethod($t).Invoke($null,@($o));$k.Wait(-1)|Out-Null;$k.Result};"
        "$M=[Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager,Windows.Media.Control,ContentType=WindowsRuntime];"
        "$P=[Windows.Media.Control.GlobalSystemMediaTransportControlsSessionMediaProperties,Windows.Media.Control,ContentType=WindowsRuntime];"
        "$s=(W ($M::RequestAsync()) $M).GetCurrentSession();if(-not $s){'none';exit};"
        "$p=W ($s.TryGetMediaPropertiesAsync()) $P;$l=$s.GetTimelineProperties();$st=$s.GetPlaybackInfo().PlaybackStatus;"
        "$st.ToString()+\"`t\"+$p.Title+\"`t\"+$p.Artist+\"`t\"+$p.AlbumTitle+\"`t\"+[int]$l.EndTime.TotalSeconds+\"`t\"+[int]$l.Position.TotalSeconds+\"`t\"");
    const NowPlaying n = parsePlayerLine(runCapture("powershell -NoProfile -NonInteractive -EncodedCommand " + script), 1.0);
    if (!n.found) why = "Nothing is playing on this computer (Spotify, a browser or any player that shows in the Windows media controls).";
    return n;
#else
    const std::string out = runCapture("playerctl -p spotify,%any metadata --format '{{status}}\t{{title}}\t{{artist}}\t{{album}}\t{{mpris:length}}\t{{position}}\t{{mpris:artUrl}}' 2>/dev/null");
    const NowPlaying n = parsePlayerLine(out, 1e-6);
    if (!n.found) why = out.empty() && trim(runCapture("command -v playerctl 2>/dev/null")).empty()
        ? "Install playerctl (it reads Spotify and other players): sudo apt install playerctl"
        : "Nothing is playing on this computer.";
    return n;
#endif
}

// ---------------------------------------------------------------- Spotify account

std::string spotifyRedirect() { return "http://127.0.0.1:" + std::to_string(kSpotifyPort) + "/callback"; }

bool spotifyRefresh(const std::string& clientId, SpotifyTokens& t, std::string& why) {
    if (t.refresh.empty()) { why = "Not connected to Spotify."; return false; }
    if (!dect2::netgate::urlAllowed("https://accounts.spotify.com/api/token")) { why = "The network is off in incognito."; return false; }
    long http = 0;
    const std::string body = curlConfig({{"url", "https://accounts.spotify.com/api/token"},
                                         {"data", "grant_type=refresh_token&refresh_token=" + urlEncode(t.refresh) + "&client_id=" + urlEncode(clientId)}}, http);
    return takeTokens(body, http, t, why);
}

NowPlaying readSpotify(const std::string& clientId, SpotifyTokens& t, std::string& why) {
    why.clear();
    if ((t.access.empty() || nowSec() >= t.expires) && !spotifyRefresh(clientId, t, why)) return {};
    auto get = [&](const char* url, long& http) {
        std::string b = curlConfig({{"url", url}, {"header", "Authorization: Bearer " + t.access}}, http);
        if (http == 401 && spotifyRefresh(clientId, t, why)) b = curlConfig({{"url", url}, {"header", "Authorization: Bearer " + t.access}}, http);
        return b;
    };
    long http = 0;
    const std::string cur = get("https://api.spotify.com/v1/me/player/currently-playing?additional_types=episode", http);
    if (http == 204) { why = "Nothing is playing on your Spotify account."; return {}; }
    if (http == 429) { why = "Spotify asks to wait a little."; return {}; }
    if (http != 200) { if (why.empty()) why = http ? "Spotify said no (" + std::to_string(http) + ")." : "No answer from Spotify (is there a network?)."; return {}; }
    NowPlaying n = parseSpotifyCurrent(cur);
    if (!n.found) { why = "Nothing is playing on your Spotify account."; return n; }
    long hq = 0;
    const std::string q = get("https://api.spotify.com/v1/me/player/queue", hq);
    if (hq == 200) n.next = parseSpotifyQueue(q);
    return n;
}

SpotifyLogin::~SpotifyLogin() { cancel(); }

void SpotifyLogin::cancel() {
    quit_ = true;
    if (th_.joinable()) th_.join();
    quit_ = false;
}

int SpotifyLogin::state() const { std::lock_guard<std::mutex> l(mu_); return state_; }
std::string SpotifyLogin::why() const { std::lock_guard<std::mutex> l(mu_); return why_; }
std::string SpotifyLogin::refreshToken() const { std::lock_guard<std::mutex> l(mu_); return refresh_; }

bool SpotifyLogin::start(const std::string& clientId, std::string& why) {
    cancel();
    if (trim(clientId).empty()) { why = "Paste your Spotify Client ID first."; return false; }
    if (!dect2::netgate::programAllowed()) { why = dect2::netgate::kNoProgram; return false; }
    dect2::netInit();
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == dect2::kBadSock) { why = "No network."; return false; }
#ifndef _WIN32
    const int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)kSpotifyPort);
    if (dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) != 0 || listen(s, 4) != 0) {
        dect2::sockClose(s);
        why = "Port " + std::to_string(kSpotifyPort) + " is used by another program: close it and try again.";
        return false;
    }
    const std::string verifier = randomKey(64), key = randomKey(16), id = trim(clientId);
    {
        std::lock_guard<std::mutex> l(mu_);
        state_ = 0; why_.clear(); refresh_.clear();
    }
    const std::string url = "https://accounts.spotify.com/authorize?response_type=code&client_id=" + urlEncode(id) +
                            "&scope=" + urlEncode("user-read-currently-playing user-read-playback-state") + "&redirect_uri=" + urlEncode(spotifyRedirect()) +
                            "&state=" + key + "&code_challenge_method=S256&code_challenge=" + pkceChallenge(verifier);
    th_ = std::thread(&SpotifyLogin::run, this, id, verifier, key, (long long)s);
    openInBrowser(url.c_str());
    return true;
}

void SpotifyLogin::run(std::string clientId, std::string verifier, std::string stateKey, long long listener) {
    const dect2::sock_t ls = (dect2::sock_t)listener;
    const int64_t until = nowSec() + 300;
    auto fail = [&](const std::string& w) { std::lock_guard<std::mutex> l(mu_); state_ = -1; why_ = w; };
    std::string code, err;
    while (!quit_ && code.empty() && err.empty()) {
        if (nowSec() > until) { fail("The sign-in took too long. Press Connect Spotify again."); dect2::sockClose(ls); return; }
        if (dect2::sockWait(ls, false, 200) <= 0) continue;
        const dect2::sock_t c = accept(ls, nullptr, nullptr);
        if (c == dect2::kBadSock) continue;
        std::string req;
        char b[2048];
        while (req.find("\r\n") == std::string::npos && req.size() < 8192 && dect2::sockWait(c, false, 2000) > 0) {
            const long long n = dect2::sockRecv(c, b, sizeof b);
            if (n <= 0) break;
            req.append(b, (size_t)n);
        }
        // "GET /callback?code=...&state=... HTTP/1.1"
        const size_t sp = req.find(' '), sp2 = sp == std::string::npos ? sp : req.find(' ', sp + 1);
        const std::string target = sp2 == std::string::npos ? "" : req.substr(sp + 1, sp2 - sp - 1);
        std::string page;
        if (target.rfind("/callback", 0) == 0) {
            const size_t qm = target.find('?');
            const std::string q = qm == std::string::npos ? "" : target.substr(qm + 1);
            if (param(q, "state") != stateKey) err = "The answer did not come from this sign-in. Press Connect Spotify again.";
            else if (!param(q, "error").empty()) err = "Spotify: " + param(q, "error") + (param(q, "error") == "access_denied" ? " (you pressed Cancel)" : "");
            else code = param(q, "code");
            page = err.empty() ? "<h2>OnAir KAAL is connected to Spotify.</h2><p>You can close this tab.</p>" : "<h2>Not connected</h2><p>" + err + "</p>";
        }
        const std::string head = page.empty() ? "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
                                              : "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " + std::to_string(page.size()) + "\r\nConnection: close\r\n\r\n";
        const std::string all = head + page;
        dect2::sockSend(c, all.data(), all.size());
        dect2::sockClose(c);
    }
    dect2::sockClose(ls);
    if (quit_) { fail("Cancelled."); return; }
    if (!err.empty()) { fail(err); return; }
    long http = 0;
    const std::string body = curlConfig({{"url", "https://accounts.spotify.com/api/token"},
                                         {"data", "grant_type=authorization_code&code=" + urlEncode(code) + "&redirect_uri=" + urlEncode(spotifyRedirect()) +
                                                      "&client_id=" + urlEncode(clientId) + "&code_verifier=" + urlEncode(verifier)}}, http);
    SpotifyTokens t;
    std::string why;
    if (!takeTokens(body, http, t, why) || t.refresh.empty()) { fail(why.empty() ? "Spotify gave no lasting key." : why); return; }
    std::lock_guard<std::mutex> l(mu_);
    refresh_ = t.refresh;
    state_ = 1;
}

// ---------------------------------------------------------------- the feed

NowPlayingFeed::NowPlayingFeed(std::shared_ptr<ApiSong> song, std::string coverDir) : song_(std::move(song)), coverDir_(std::move(coverDir)) {}

NowPlayingFeed::~NowPlayingFeed() {
    std::vector<Reader> rs;
    { std::lock_guard<std::mutex> l(mu_); quit_ = true; rs.swap(readers_); }
    cv_.notify_all();
    for (auto& r : rs) if (r.th.joinable()) r.th.join();
}

void NowPlayingFeed::startThread() {
    // join the old readers that have finished; the rest end on their own (they see gen_ moved on)
    for (auto it = readers_.begin(); it != readers_.end();) {
        if (*it->done) { if (it->th.joinable()) it->th.join(); it = readers_.erase(it); } else ++it;
    }
    if (src_ == SongInfoSource::Off) return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    const uint64_t g = gen_;
    readers_.push_back({std::thread([this, g, done] { run(g); *done = true; }), done});
}

void NowPlayingFeed::configure(SongInfoSource src, const std::string& clientId, const std::string& refreshToken) {
    std::lock_guard<std::mutex> l(mu_);
    const bool running = !readers_.empty() && !*readers_.back().done;
    if (src == src_ && clientId == clientId_ && refreshToken == tokens_.refresh && (running || src == SongInfoSource::Off)) return;
    gen_++;   // the reader in flight is now out of date: it writes nothing more and stops
    cv_.notify_all();
    src_ = src;
    clientId_ = clientId;
    if (refreshToken != tokens_.refresh) tokens_ = SpotifyTokens{};
    tokens_.refresh = refreshToken;
    st_ = Status{};
    st_.src = src;
    st_.refreshToken = refreshToken;
    if (setSong_) { song_->set("", 0, 0, {}); setSong_ = false; }
    cover_.clear(); artUrl_.clear();
    startThread();
}

NowPlayingFeed::Status NowPlayingFeed::status() const { std::lock_guard<std::mutex> l(mu_); return st_; }
std::string NowPlayingFeed::coverSong() const { std::lock_guard<std::mutex> l(mu_); return cover_; }

void NowPlayingFeed::run(uint64_t gen) {
    for (;;) {
        SongInfoSource src;
        std::string clientId;
        SpotifyTokens tok;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_ || gen != gen_) return;
            src = src_; clientId = clientId_; tok = tokens_;
        }
        std::string why;
        const NowPlaying n = src == SongInfoSource::Spotify ? readSpotify(clientId, tok, why) : readThisComputer(why);
        // a new cover: fetched beside a song path of its own, so the transmitter sees a new song and sends the new picture
        std::string cover, artNow;
        int k = 0;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_ || gen != gen_) return;
            cover = n.artUrl == artUrl_ ? cover_ : std::string();
            artNow = artUrl_;
            k = coverN_ + 1;
        }
        if (n.found && !n.artUrl.empty() && n.artUrl != artNow) {
            std::error_code ec;
            std::filesystem::create_directories(fsPath(coverDir_), ec);
            const std::string base = coverDir_ + "/np" + std::to_string(k);
            bool ok = false;
            // curl runs through a shell: inside double quotes it still expands $(...) and `...`, and a web page sets its own artwork
            // address (any MPRIS player on Linux). Only the characters an address needs may pass.
            const bool plain = n.artUrl.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789:/._~%?&=+-#,;@") == std::string::npos;
            if (n.artUrl.rfind("https://", 0) == 0 && plain && dect2::netgate::urlAllowed(n.artUrl)) {
                runCapture("curl -s -L -m 15 -o \"" + base + ".jpg\" \"" + n.artUrl + "\"");
                ok = std::filesystem::file_size(fsPath(base + ".jpg"), ec) > 0 && !ec;
            } else if (n.artUrl.rfind("file://", 0) == 0) {
                std::filesystem::copy_file(fsPath(urlDecode(n.artUrl.substr(7))), fsPath(base + ".jpg"),
                                           std::filesystem::copy_options::overwrite_existing, ec);
                ok = !ec;
            }
            if (ok) {
                std::lock_guard<std::mutex> l(mu_);
                if (gen != gen_) { std::filesystem::remove(fsPath(base + ".jpg"), ec); return; }
                std::filesystem::remove(fsPath(coverDir_ + "/np" + std::to_string(coverN_) + ".jpg"), ec);
                coverN_ = k;
                cover = base + ".song";
            }
        }
        {
            std::lock_guard<std::mutex> l(mu_);
            if (quit_ || gen != gen_) return;
            if (src == SongInfoSource::Spotify && !tok.refresh.empty()) { tokens_ = tok; st_.refreshToken = tok.refresh; }
            st_.now = n;
            st_.why = why;
            if (n.found) {
                song_->set(n.text().substr(0, 120), n.durationSec, n.positionSec, n.next);
                setSong_ = true;
                artUrl_ = n.artUrl;
                cover_ = cover;
            } else if (setSong_) {
                song_->set("", 0, 0, {});
                setSong_ = false;
                artUrl_.clear(); cover_.clear();
            }
        }
        std::unique_lock<std::mutex> l(mu_);
#ifdef _WIN32
        const int wait = 5;   // a PowerShell start costs more there
#else
        const int wait = src == SongInfoSource::Spotify ? 5 : 3;
#endif
        cv_.wait_for(l, std::chrono::seconds(wait), [&] { return quit_ || gen != gen_; });
        if (quit_ || gen != gen_) return;
    }
}

}  // namespace kaalapp
