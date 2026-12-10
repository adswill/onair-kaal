// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The rtl_tcp protocol helpers over bytes and text with no socket: the 12 byte greeting, the tuner gain tables and names, the 5 byte command packet
// and the "host:port" form. Implemented in app/kaalapp/lean_source.cpp; the callers (source_rtltcp.cpp) keep the sockets, the threads and the state.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dect2::netp {

struct RtlGreeting { std::string magic; uint32_t tuner = 0, nGains = 0; bool other = false; };   // other: not an RTL-SDR
bool rtlGreeting(const unsigned char* hdr, size_t n, RtlGreeting& g);   // the 12 byte greeting; false: not an rtl_tcp server
std::vector<int> rtlTunerGains(int tuner);                 // tenths of a dB
std::string rtlTunerName(int tuner);
std::string rtlCommand(uint8_t cmd, uint32_t value);       // 5 bytes
bool splitHostPort(const std::string& addr, std::string& host, int& port);   // "host:port", "[::1]:1234"; the port 1 to 65535

} // namespace dect2::netp
