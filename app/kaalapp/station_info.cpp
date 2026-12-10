// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "station_info.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace kaalapp {
namespace {
// one line, at most n bytes, never ending inside a UTF-8 character
std::string clean(std::string s, size_t n) {
    for (char& c : s) if ((unsigned char)c < 32) c = ' ';
    if (s.size() > n) {
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
        s.resize(n);
    }
    const size_t a = s.find_first_not_of(' '), b = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
constexpr double kRad = 3.14159265358979323846 / 180;
}  // namespace

bool parseShow(const std::string& line, Show& out) {
    int h = 0, m = 0, used = 0;
    if (std::sscanf(line.c_str(), " %d:%d %n", &h, &m, &used) < 2 || !used || h < 0 || h > 23 || m < 0 || m > 59) return false;
    const std::string name = clean(line.substr((size_t)used), 48);
    if (name.empty()) return false;
    out.minute = h * 60 + m;
    out.name = name;
    return true;
}

std::string showText(const Show& s) {
    char t[8];
    std::snprintf(t, sizeof t, "%02d:%02d ", s.minute / 60 % 24, s.minute % 60);
    return t + s.name;
}

std::string StationInfo::text() const {
    std::ostringstream o;
    const auto put = [&](const char* k, const std::string& v, size_t n) { const std::string c = clean(v, n); if (!c.empty()) o << k << '=' << c << '\n'; };
    put("web", website, 100);
    put("email", email, 100);
    put("social", social, 100);
    put("weather", weather, 200);
    if (hasPosition) { char b[64]; std::snprintf(b, sizeof b, "pos=%.5f,%.5f\n", lat, lon); o << b; }
    for (size_t i = 0; i < schedule.size() && i < kMaxShows; i++) o << "show=" << showText(schedule[i]) << '\n';
    return o.str();
}

StationInfo StationInfo::parse(const std::string& text) {
    StationInfo s;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "web") s.website = clean(v, 100);
        else if (k == "email") s.email = clean(v, 100);
        else if (k == "social") s.social = clean(v, 100);
        else if (k == "weather") s.weather = clean(v, 200);
        else if (k == "pos") s.hasPosition = parsePosition(v, s.lat, s.lon);
        else if (k == "show" && s.schedule.size() < kMaxShows) { Show sh; if (parseShow(v, sh)) s.schedule.push_back(sh); }
    }
    std::stable_sort(s.schedule.begin(), s.schedule.end(), [](const Show& a, const Show& b) { return a.minute < b.minute; });
    return s;
}

int showAt(const std::vector<Show>& schedule, int minute) {
    if (schedule.empty()) return -1;
    int at = (int)schedule.size() - 1;
    for (size_t i = 0; i < schedule.size(); i++) if (schedule[i].minute <= minute) at = (int)i;
    if (minute < schedule[0].minute) at = (int)schedule.size() - 1;
    return at;
}

bool parsePosition(const std::string& s, double& lat, double& lon) {
    double a = 0, b = 0;
    if (std::sscanf(s.c_str(), " %lf , %lf", &a, &b) != 2 || !(std::fabs(a) <= 90) || !(std::fabs(b) <= 180)) return false;
    lat = a; lon = b;
    return true;
}

double distanceKm(double lat1, double lon1, double lat2, double lon2) {
    const double dp = (lat2 - lat1) * kRad, dl = (lon2 - lon1) * kRad;
    const double h = std::pow(std::sin(dp / 2), 2) + std::cos(lat1 * kRad) * std::cos(lat2 * kRad) * std::pow(std::sin(dl / 2), 2);
    return 2 * 6371.0 * std::asin(std::sqrt(std::min(1.0, h)));
}

double bearingDeg(double lat1, double lon1, double lat2, double lon2) {
    const double dl = (lon2 - lon1) * kRad;
    const double y = std::sin(dl) * std::cos(lat2 * kRad);
    const double x = std::cos(lat1 * kRad) * std::sin(lat2 * kRad) - std::sin(lat1 * kRad) * std::cos(lat2 * kRad) * std::cos(dl);
    return std::fmod(std::atan2(y, x) / kRad + 360, 360);
}

}  // namespace kaalapp
