// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The station information card: text round trip, schedule, distance and bearing.
#undef NDEBUG
#include "station_info.h"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace kaalapp;
int main() {
    StationInfo a;
    a.website = "https://on-air.dev"; a.email = "hi@example.org"; a.weather = "Sunny, 31 C\nwind light";
    a.hasPosition = true; a.lat = 25.2048; a.lon = 55.2708;
    Show s;
    assert(parseShow("22:00 Jazz Hour", s)); a.schedule.push_back(s);
    assert(parseShow(" 7:30  Morning Show ", s) && s.minute == 450 && s.name == "Morning Show"); a.schedule.push_back(s);
    assert(!parseShow("25:00 x", s) && !parseShow("10:00", s) && !parseShow("hello", s));
    const StationInfo b = StationInfo::parse(a.text() + "junk\nfuture=1\n");
    assert(b.website == a.website && b.email == a.email && b.weather == "Sunny, 31 C wind light" && b.hasPosition && std::fabs(b.lat - a.lat) < 1e-4);
    assert(b.schedule.size() == 2 && b.schedule[0].name == "Morning Show");
    assert(showAt(b.schedule, 500) == 0 && showAt(b.schedule, 1380) == 1 && showAt(b.schedule, 60) == 1 && showAt({}, 5) == -1);
    const double d = distanceKm(25.2048, 55.2708, 24.4539, 54.3773);   // Dubai to Abu Dhabi
    assert(d > 115 && d < 130);
    const double br = bearingDeg(25.2048, 55.2708, 24.4539, 54.3773);
    assert(br > 220 && br < 240);
    assert(StationInfo().text().empty() && StationInfo::parse("pos=99,0").hasPosition == false);
    puts("OK");
}
