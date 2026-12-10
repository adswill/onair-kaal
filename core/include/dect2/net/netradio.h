// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The rtl_tcp radio's link statistics, for the status line.
#pragma once
#include "dect2/source/source.h"
#include <string>

namespace dect2 {

// What an rtl_tcp stream measured over its last second (valid = a window completed), for the status line
struct RtlTcpThroughput { bool valid = false; double mbitPerSec = 0, achievedHz = 0, askedHz = 0; uint64_t bytes = 0, lostBytes = 0; };
bool rtlTcpThroughput(const std::string& addr, RtlTcpThroughput& out);   // addr = DeviceInfo::nativeArgs of the rtl_tcp radio

} // namespace dect2
