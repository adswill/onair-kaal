// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// One KA Link connection with frames written and read by hand (little endian hosts), shared by the section 9 tests: kalinkrules, kalinkframes.
#pragma once
#include "net/tcp_client.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

namespace kalinkraw {
using Clock = std::chrono::steady_clock;

struct Frame { int kind = 0; uint32_t ch = 0; std::string payload; };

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
    // next frame of any kind within ms (false: none in time; closed: the peer closed)
    bool closed = false;
    bool frame(Frame& out, int ms) {
        auto t0 = Clock::now();
        for (;;) {
            if (buf.size() >= 4) {
                uint32_t len; std::memcpy(&len, buf.data(), 4);
                if (buf.size() >= 4u + len) {
                    out.kind = (unsigned char)buf[4]; std::memcpy(&out.ch, &buf[5], 4);
                    out.payload = buf.substr(9, len - 5); buf.erase(0, 4 + len);
                    return true;
                }
            }
            const int left = ms - (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            if (left <= 0) return false;
            if (dect2::sockWait(s, false, std::min(left, 100)) > 0) {
                char b[65536];
                const long r = dect2::sockRecv(s, b, sizeof b);
                if (r <= 0) { closed = true; return false; }
                buf.append(b, (size_t)r);
            }
        }
    }
    // next JSON frame within ms ("" none; "CLOSED" when the peer closed); other kinds are skipped
    std::string next(int ms) {
        auto t0 = Clock::now();
        Frame f;
        for (;;) {
            const int left = ms - (int)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count();
            if (left <= 0) return "";
            if (frame(f, left)) { if (f.kind == 0) return f.payload; continue; }
            if (closed) return "CLOSED";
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
}  // namespace kalinkraw
