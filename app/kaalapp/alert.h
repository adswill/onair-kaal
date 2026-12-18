// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A station's alert: an emergency, traffic or weather warning, or another announcement, shown on every listener's screen while it lasts.
// KAAL-M (and the digital part of KAAL-AM and KAAL-FM) sends it as a small record in the picture carousel (content type kContentAlert),
// repeated after every picture so that it arrives within seconds; "kind=none" ends it. KAAN stereo sends it as a packet of its own
// (kaan_data.h). The record is "key=value" lines, unknown keys ignored.
#pragma once
#include <cstdint>
#include <string>

namespace kaalapp {

constexpr int kContentAlert = 7;
constexpr int kAlertIdBit = 0x0800;       // picture ids 0x0800 .. 0x0FFF
constexpr size_t kAlertTextMax = 200;
constexpr int kAlertEndSeconds = 60;      // an ended alert says so this long, for those who heard it start

enum class AlertKind : uint8_t { None = 0, Emergency, Traffic, Weather, Announcement };
constexpr const char* kApiAlertKinds = "none|emergency|traffic|weather|announcement";   // in the order of AlertKind

struct Alert {
    AlertKind kind = AlertKind::None;
    std::string text;
    bool active() const { return kind != AlertKind::None; }
    bool operator==(const Alert& o) const { return kind == o.kind && text == o.text; }
};

inline const char* alertKindName(AlertKind k) {
    switch (k) {
    case AlertKind::Emergency: return "Emergency";
    case AlertKind::Traffic: return "Traffic";
    case AlertKind::Weather: return "Weather warning";
    case AlertKind::Announcement: return "Announcement";
    default: return "";
    }
}
inline const char* alertKindKey(AlertKind k) {
    switch (k) {
    case AlertKind::Emergency: return "emergency";
    case AlertKind::Traffic: return "traffic";
    case AlertKind::Weather: return "weather";
    case AlertKind::Announcement: return "announcement";
    default: return "none";
    }
}
inline AlertKind alertKindFromKey(const std::string& s) {
    for (int i = 1; i <= 4; i++) if (s == alertKindKey((AlertKind)i)) return (AlertKind)i;
    return AlertKind::None;
}
// one line, at most kAlertTextMax bytes (not cut inside a UTF-8 character)
inline std::string alertText(std::string t) {
    for (char& c : t) if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    if (t.size() > kAlertTextMax) { size_t n = kAlertTextMax; while (n > 0 && ((uint8_t)t[n] & 0xC0) == 0x80) n--; t.resize(n); }
    return t;
}
inline std::string packAlert(const Alert& a) { return std::string("kind=") + alertKindKey(a.kind) + "\ntext=" + alertText(a.text) + "\n"; }
inline Alert parseAlert(const std::string& s) {
    Alert a;
    size_t at = 0;
    while (at < s.size()) {
        size_t end = s.find('\n', at);
        if (end == std::string::npos) end = s.size();
        const std::string line = s.substr(at, end - at);
        if (line.rfind("kind=", 0) == 0) a.kind = alertKindFromKey(line.substr(5));
        else if (line.rfind("text=", 0) == 0) a.text = alertText(line.substr(5));
        at = end + 1;
    }
    if (!a.active()) a.text.clear();
    return a;
}

}  // namespace kaalapp
