// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The station's information card: links, transmitter position, show schedule and weather. It is sent as a small text object in the picture
// carousel (content type kContentStationInfo): one "key=value" line each, unknown keys ignored, so more can be added later.
#pragma once
#include <string>
#include <vector>

namespace kaalapp {

constexpr int kContentJpeg = 0, kContentStationInfo = 1;
constexpr int kContentNoCover = 2;        // this service's current song has no cover
constexpr int kContentLyrics = 3;         // the synced lyrics of a service's current song (lyrics.h)
constexpr int kContentThumbs = 5;         // the small covers of a service's next songs (thumbs.h)
constexpr int kContentFile = 4;           // a small document; its name is the record's title (send_file.h)
constexpr int kContentSlide = 6;          // a slideshow picture (JPEG): receivers show the slides in turn, each for the record's display time
// A slide's display time travels in 4 bits as steps of 4 seconds: 1 .. 15 is 4 .. 60 s, 0 is the default.
constexpr int kSlideMinSeconds = 4, kSlideMaxSeconds = 60, kSlideDefaultSeconds = 12;
inline int slideSecondsCode(int seconds) { const int c = (seconds + 2) / 4; return c < 1 ? 1 : c > 15 ? 15 : c; }
inline int slideSecondsFrom(int code) { code &= 15; return code ? code * 4 : kSlideDefaultSeconds; }
constexpr int kFileIdBit = 0x2000;        // picture ids 0x2000 .. 0x3FFF are files
constexpr int kCoverIdBit = 0x8000;       // picture ids 0x8000 .. 0xBFFF are song covers: the newest one of a service counts
constexpr int kLyricsIdBits = 0xC000;     // picture ids from 0xC000 are lyrics
constexpr int kCoverTargetBytes = 6000;   // small, so it arrives early in the song
constexpr size_t kMaxShows = 24;

struct Show {
    int minute = 0;     // start, minutes after midnight (the station's time)
    std::string name;   // 48
};

struct StationInfo {
    std::string website, email, social;   // 100 each
    std::string weather;                  // 200
    bool hasPosition = false;
    double lat = 0, lon = 0;              // degrees
    std::vector<Show> schedule;           // kept in time order

    bool empty() const { return website.empty() && email.empty() && social.empty() && weather.empty() && !hasPosition && schedule.empty(); }
    std::string text() const;
    static StationInfo parse(const std::string& text);   // never fails: bad lines are skipped
};

// "07:30 Morning Show" <-> a Show. parseShow is false for a line without a valid time and a name.
bool parseShow(const std::string& line, Show& out);
std::string showText(const Show& s);
// Index of the show on air at `minute` of the day (the last one started; before the first one the day's last show is still on). -1: no schedule.
int showAt(const std::vector<Show>& schedule, int minute);
// Great circle distance (km) and initial bearing (degrees from north, clockwise) from the listener to the transmitter.
double distanceKm(double lat1, double lon1, double lat2, double lon2);
double bearingDeg(double lat1, double lon1, double lat2, double lon2);
// "51.5, -0.12" -> true when both are in range.
bool parsePosition(const std::string& s, double& lat, double& lon);

}  // namespace kaalapp
