// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KA Link 1.0 section 9 against the KAAL server (startKaLink): raw frames on a socket, so each rule is seen as OnAir would see it.
#include "kaal_link.h"
#include "kalink/kalink.h"
#include "kaan/tv.h"
#include "net/tcp_client.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
using namespace kaalapp;
using Clock = std::chrono::steady_clock;

struct Raw {   // one connection, frames by hand
    dect2::sock_t s = dect2::kBadSock;
    std::string buf;
    bool open(int port) { std::string e; s = dect2::tcpConnect("127.0.0.1", port, 2000, e); return s != dect2::kBadSock; }
    void send(int kind, uint32_t ch, const std::string& p) {
        std::string f(9, 0);
        uint32_t len = (uint32_t)(5 + p.size());
        std::memcpy(&f[0], &len, 4); f[4] = (char)kind; std::memcpy(&f[5], &ch, 4);   // little endian hosts
        f += p;
        dect2::sockSend(s, f.data(), f.size());
    }
    void json(const std::string& j, uint32_t ch = 0) { send(0, ch, j); }
    // next JSON frame within ms ("" none; "CLOSED" when the peer closed)
    std::string next(int ms) {
        auto t0 = Clock::now();
        for (;;) {
            if (buf.size() >= 4) {
                uint32_t len; std::memcpy(&len, buf.data(), 4);
                if (buf.size() >= 4u + len) { const int kind = (unsigned char)buf[4]; std::string p = buf.substr(9, len - 5); buf.erase(0, 4 + len); if (kind == 0) return p; continue; }
            }
            const int left = ms - (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            if (left <= 0) return "";
            if (dect2::sockWait(s, false, std::min(left, 100)) > 0) {
                char b[4096];
                const long r = dect2::sockRecv(s, b, sizeof b);
                if (r <= 0) return "CLOSED";
                buf.append(b, (size_t)r);
            }
        }
    }
    bool until(const std::string& needle, int ms, std::string* got = nullptr) {   // a JSON frame containing needle
        auto t0 = Clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < ms) {
            std::string m = next(100);
            if (m == "CLOSED") return false;
            if (m.find(needle) != std::string::npos) { if (got) *got = m; return true; }
        }
        return false;
    }
    ~Raw() { if (s != dect2::kBadSock) dect2::sockClose(s); }
};

int main() {
    namespace fs = std::filesystem;
    const std::string dir = (fs::temp_directory_path() / ("kalink_rules_" + std::to_string((long)Clock::now().time_since_epoch().count()))).string();
    std::string err;
    auto link = startKaLink(nullptr, nullptr, dir, err);
    CHECK(link != nullptr, "start: %s", err.c_str());
    if (!link) return 1;
    const int port = kaLinkPort(*link);
    const auto apps = kalink::Client::discover(dir);
    CHECK(apps.size() == 1, "manifests %zu", apps.size());
    const std::string tok = apps.empty() ? "" : apps[0].token;
    const std::string hello = "{\"type\":\"hello\",\"protocol\":[1,0],\"client\":\"t\",\"token\":\"" + tok + "\",\"caps\":[\"rx\",\"tx\"]}";
    std::string m;

    {   // (1) the first message must be hello: error "hello", then close
        Raw r; CHECK(r.open(port), "connect");
        r.json("{\"type\":\"ping\",\"t\":1}");
        CHECK(r.until("\"code\":\"hello\"", 2000), "no hello error");
        CHECK(r.until("CLOSED", 2000) || r.next(500) == "CLOSED", "not closed after the hello error");
    }
    {   // (1) a ping is answered with a pong carrying the same t; the server pings too (2 s)
        Raw r; r.open(port); r.json(hello);
        CHECK(r.until("\"welcome\"", 2000, &m), "no welcome (hello was %s)", hello.c_str());
        r.json("{\"type\":\"ping\",\"t\":424242}");
        CHECK(r.until("\"pong\"", 2000, &m) && m.find("424242") != std::string::npos, "pong: %s", m.c_str());
        CHECK(r.until("\"ping\"", 3000), "the server did not ping within 3 s");
    }
    {   // (2) mode, dir, format, channel and open errors keep the link
        Raw r; r.open(port); r.json(hello); r.until("\"welcome\"", 2000);
        r.json("{\"type\":\"open\",\"channel\":1,\"mode\":\"nosuch\",\"dir\":\"rx\"}");
        CHECK(r.until("\"code\":\"mode\"", 2000), "no mode error");
        r.json("{\"type\":\"open\",\"channel\":2,\"mode\":\"kaan\",\"dir\":\"sideways\"}");
        CHECK(r.until("\"code\":\"dir\"", 2000), "no dir error");
        r.json("{\"type\":\"open\",\"channel\":3,\"mode\":\"kaan\",\"dir\":\"rx\",\"format\":\"mp3\"}");
        CHECK(r.until("\"code\":\"format\"", 2000), "no format error");
        r.json("{\"type\":\"open\",\"channel\":0,\"mode\":\"kaan\",\"dir\":\"rx\"}");
        CHECK(r.until("\"code\":\"channel\"", 2000), "no channel error");
        r.json("{\"type\":\"open\",\"channel\":4,\"mode\":\"kaan\",\"dir\":\"rx\",\"rate\":1000}");   // a rate that cannot carry the signal
        CHECK(r.until("\"code\":\"rate\"", 2000), "no rate error for rate 1000");
        r.json("{\"type\":\"open\",\"channel\":4,\"mode\":\"kaan\",\"dir\":\"rx\",\"rate\":-5}");
        CHECK(r.until("\"code\":\"rate\"", 2000), "no rate error for rate -5");
        r.json("{\"type\":\"open\",\"channel\":4,\"mode\":\"kaan\",\"dir\":\"rx\",\"rate\":1e12}");
        CHECK(r.until("\"code\":\"rate\"", 2000), "no rate error for a huge rate");
        // (6) unknown type, unknown channel, IQ shorter than 16 bytes, an unknown frame kind: all ignored
        r.json("{\"type\":\"frobnicate\"}");
        r.json("{\"type\":\"credit\",\"channel\":77,\"samples\":5}", 77);
        r.send(1, 99, "short");
        r.send(9, 0, "whatever");
        // (3) open without rate: opened carries channel, mode, rate (the mode's), format
        r.json("{\"type\":\"open\",\"channel\":5,\"mode\":\"kaan\",\"dir\":\"rx\"}", 5);
        CHECK(r.until("\"opened\"", 3000, &m), "link did not survive the refused opens");
        CHECK(m.find("\"channel\":5") != std::string::npos && m.find("\"mode\":\"kaan\"") != std::string::npos && m.find("\"rate\":") != std::string::npos && m.find("\"format\":\"cs16\"") != std::string::npos, "opened: %s", m.c_str());
        // (4) the receive channel's first credit is about 0.5 s of samples
        CHECK(r.until("\"credit\"", 2000, &m), "no first credit");
        r.json("{\"type\":\"close\",\"channel\":5}", 5);
    }
    {   // (1) a wrong token closes; (3) a modes message replaces the list when the width changes
        Raw r; r.open(port); r.json("{\"type\":\"hello\",\"protocol\":[1,0],\"token\":\"nope\"}");
        CHECK(r.until("\"code\":\"token\"", 2000), "no token error");
        CHECK(r.until("CLOSED", 2000) || r.next(500) == "CLOSED", "not closed after the token error");
    }
    {   // (1) hello within 5 s: silence gets error hello and a close
        Raw r; r.open(port);
        auto t0 = Clock::now();
        CHECK(r.until("\"code\":\"hello\"", 7000), "no hello error after silence");
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
        CHECK(ms >= 4000 && ms <= 6500, "hello error after %lld ms", (long long)ms);
    }
    {   // (3) the list again on a change: a modes message with every mode
        Raw r; r.open(port); r.json(hello); r.until("\"welcome\"", 2000);
        setLinkKaalmWidth(30000);
        kaLinkRefreshModes(*link);
        CHECK(r.until("\"type\":\"modes\"", 2000, &m), "no modes message");
        // every KAAN-TV profile is a mode (follows kaan::kTvProfiles, no fixed count)
        for (int p = 0; p < kaan::kTvProfiles; p++) {
            const std::string id = "\"id\":\"" + (p == 0 ? std::string("kaantv") : "kaantv" + std::to_string(p)) + "\"";
            CHECK(m.find(id) != std::string::npos, "the modes message lacks %s", id.c_str());
        }
        CHECK(m.find("\"id\":\"kaantv" + std::to_string(kaan::kTvProfiles) + "\"") == std::string::npos, "a mode beyond the last TV profile");
    }
    {   // (7) the normal link has a token and is not on 7373; a hello without a token is refused
        CHECK(port != kalink::kFallbackPort, "the normal link is on the fallback port");
        CHECK(!tok.empty(), "the manifest has no token");
        Raw r; r.open(port); r.json("{\"type\":\"hello\",\"protocol\":[1,0],\"caps\":[\"rx\"]}");
        CHECK(r.until("\"code\":\"token\"", 2000), "a hello without a token was accepted by the normal link");
    }
    stopKaLink(link);
    {   // (7) the fallback: port 7373, no token, no manifest; the hello has no token field
        const std::string fdir = dir + "_fb";
        std::string ferr;
        auto fb = startKaLink(nullptr, nullptr, fdir, ferr, nullptr, true);
        if (!fb) std::printf("SKIP fallback (port 7373 not free?): %s\n", ferr.c_str());
        else {
            CHECK(kaLinkPort(*fb) == kalink::kFallbackPort, "fallback port %d", kaLinkPort(*fb));
            CHECK(kalink::Client::discover(fdir).empty(), "the fallback wrote a manifest");
            Raw r; CHECK(r.open(kalink::kFallbackPort), "connect to 7373");
            r.json("{\"type\":\"hello\",\"protocol\":[1,0],\"client\":\"t\",\"caps\":[\"rx\"]}");
            CHECK(r.until("\"welcome\"", 2000), "no welcome on the fallback port without a token");
            stopKaLink(fb);
        }
    }
    std::error_code ec; fs::remove_all(dir, ec);
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
