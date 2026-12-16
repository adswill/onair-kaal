// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Web addresses as listeners paste them, from a small web server on this computer: HLS whose segments have names FFmpeg turns away by itself, a .pls and a
// plain .m3u link, and the ones that cannot work, which must say why.
#include "playlist_source.h"
#include "net/netcompat.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int fails = 0;

static std::string slurp(const std::string& p) { std::ifstream f(p, std::ios::binary); return {std::istreambuf_iterator<char>(f), {}}; }

int main() {
    using namespace kaalapp;
    CHECK(playlistLink("[playlist]\r\nNumberOfEntries=1\r\nFile1=http://a.example/live \r\nTitle1=x\r\n") == "http://a.example/live");
    CHECK(playlistLink("#EXTM3U\n#EXTINF:-1,Radio\nhttps://a.example/x?y=1\n") == "https://a.example/x?y=1");
    CHECK(playlistLink("\n\nhttp://a.example/z") == "http://a.example/z");
    CHECK(playlistLink("<html><a href=\"http://a.example\">") == "" && playlistLink("") == "" && playlistLink(std::string("\0\1http://", 9)) == "");

    // KAAL_WEB_URL: one real address by hand, such as an https one
    if (const char* u = std::getenv("KAAL_WEB_URL")) {
        TrackDecoder d;
        std::string err;
        std::vector<float> b(2 * 4800);
        double sec = 0;
        if (d.open(u, 48000, err)) for (int k; sec < 10 && (k = d.read(b.data(), 4800)) > 0;) sec += k / 48000.0;
        std::printf("%s: %.1f s %s\n", u, sec, err.c_str());
        return sec > 9 ? 0 : 1;
    }

    {   // a station that changes its sound on the way, as for advertisements: 2 s each of 44.1 kHz stereo, 44.1 kHz mono, 48 kHz mono and 44.1 kHz stereo, always 1 kHz
        TrackDecoder d;
        std::string err;
        CHECK(d.open(std::string(KAAL_AAC_DATA) + "/../change/changes.mp3", 48000, err));
        std::vector<float> all, b(2 * 4800);
        for (int k; (k = d.read(b.data(), 4800)) > 0;) all.insert(all.end(), b.begin(), b.begin() + 2 * k);
        std::printf("changes: %.2f s\n", all.size() / 96000.0);
        CHECK(std::fabs(all.size() / 96000.0 - 8) < 0.4);
        for (int part = 0; part < 4; part++)
            for (int side = 0; side < 2; side++) {
                const size_t from = (size_t)((2 * part + 0.6) * 48000), to = from + 48000;
                int cross = 0;
                float peak = 0;
                for (size_t i = from; i < to && 2 * i + 3 < all.size(); i++) { cross += (all[2 * i + side] < 0) != (all[2 * i + 2 + side] < 0); peak = std::max(peak, std::fabs(all[2 * i + side])); }
                std::printf("part %d side %d: %d Hz, peak %.2f\n", part, side, cross / 2, peak);
                CHECK(std::abs(cross / 2 - 1000) < 10 && peak > 0.15f && peak < 0.35f   /* mono plays 3 dB lower on each side */);
            }
    }

    dect2::netInit();
    const dect2::sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    if (!(dect2::netgate::bind(s, (const sockaddr*)&a, sizeof a) == 0 && listen(s, 8) == 0 && getsockname(s, (sockaddr*)&a, &n) == 0)) { std::printf("FAIL server\n"); return 1; }
    const std::string root = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port));
    const std::string dir = KAAL_AAC_DATA;
    std::string agent;
    std::atomic<bool> quit{false};
    std::atomic<int> refusals{1};   // the first request of /part1 fails once
    std::thread server([&] {
        while (!quit) {
            if (dect2::sockWait(s, false, 20) <= 0) continue;
            const dect2::sock_t c = accept(s, nullptr, nullptr);
            std::string req;
            char b[2048];
            while (req.find("\r\n\r\n") == std::string::npos) { const long long k = dect2::sockRecv(c, b, sizeof b); if (k <= 0) break; req.append(b, (size_t)k); }
            const size_t from = req.find(' ') + 1;
            const std::string path = req.substr(from, req.find(' ', from) - from);
            if (const size_t u = req.find("User-Agent: "); u != std::string::npos) agent = req.substr(u + 12, req.find("\r\n", u) - u - 12);
            std::string body, type = "application/octet-stream", status = "200 OK";
            if (path == "/live") { body = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,\nseg.php?n=0\n#EXTINF:1,\npart1\n#EXTINF:1,\nthird.jpg\n#EXT-X-ENDLIST\n"; type = "text/plain"; }
            else if (path == "/seg.php?n=0") body = slurp(dir + "/seg0.ts");
            else if (path == "/part1" && refusals-- > 0) status = "503 Service Unavailable";
            else if (path == "/part1") body = slurp(dir + "/seg1.ts");
            else if (path == "/third.jpg") { body = slurp(dir + "/seg2.ts"); type = "image/jpeg"; }
            else if (path == "/radio.pls") body = "[playlist]\nFile1=" + root + "/live\n";
            else if (path == "/radio.m3u") body = "#EXTM3U\n" + root + "/live\n";
            else if (path == "/loop.pls") body = "[playlist]\nFile1=" + root + "/loop.pls?again\n";
            else if (path == "/loop.pls?again") body = "[playlist]\nFile1=" + root + "/loop.pls\n";
            else if (path == "/page") { body = "<html><body>" + std::string(3000, 'x') + "</body></html>"; type = "text/html"; }
            else status = "404 Not Found";
            const std::string r = "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            for (size_t at = 0; at < r.size();) { const long long k = dect2::sockSend(c, r.data() + at, r.size() - at); if (k <= 0) break; at += (size_t)k; }
            dect2::sockClose(c);
        }
    });
    for (const char* path : {"/live", "/radio.pls", "/radio.m3u"}) {
        TrackDecoder d;
        std::string err;
        refusals = 1;
        const bool ok = d.open(root + path, 48000, err);
        if (!ok && err.find("AAC cannot be decoded") != std::string::npos) { std::printf("%s: no AAC decoder here, skipped\n", path); continue; }
        std::vector<float> b(2 * 4800);
        double sec = 0;
        float peak = 0;
        for (int k; ok && (k = d.read(b.data(), 4800)) > 0; sec += k / 48000.0) for (int i = 0; i < 2 * k; i++) peak = std::max(peak, std::fabs(b[(size_t)i]));
        std::printf("%s: %s %.2f s, peak %.2f\n", path, ok ? "opened," : err.c_str(), sec, peak);
        CHECK(ok && sec > 2.8 && peak > 0.05f);
    }
    CHECK(agent == "OnAir-KAAL");
    struct { const char* path; const char* why; } bad[] = {{"/gone", "404"}, {"/page", "no sound stream"}, {"/loop.pls", "no sound stream"}};
    for (const auto& x : bad) {
        TrackDecoder d;
        std::string err;
        const bool ok = d.open(root + x.path, 48000, err);
        std::printf("%s: %s\n", x.path, err.c_str());
        CHECK(!ok && err.find(x.why) != std::string::npos);
    }
    quit = true;
    server.join();
    dect2::sockClose(s);
    {   // nobody there any more
        TrackDecoder d;
        std::string err;
        CHECK(!d.open(root + "/live", 48000, err));
        std::printf("server gone: %s\n", err.c_str());
        CHECK(err.find("connection") != std::string::npos || err.find("does not answer") != std::string::npos);   // Windows tries again until the time is up
    }
    std::printf(fails ? "FAILED\n" : "ok\n");
    return fails ? 1 : 0;
}
