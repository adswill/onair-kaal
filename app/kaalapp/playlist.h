// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the per-slot model (service name, station callsign, now-playing text, song list) and the pure logic around it: play order with a seeded
// shuffle, repeat modes, name derivation, .m3u8 text. No GUI, no sound. Slot A is today's KAAL; slots A and B are the two slots of the KAAL-M music
// engine. SlotConfig is what that engine reads.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace kaalapp {

constexpr int kSlotCount = 2;                 // A and B
constexpr int kKaalmStationSlots = 8;         // the stations of the KAAL-M Transmit page
constexpr bool kSlotBAvailable = false;       // B is shown disabled until the KAAL-M engine exposes two slots
constexpr size_t kServiceNameMax = 16, kSlotCallsignMax = 12, kNowPlayingMax = 64, kMaxTracks = 1000;

constexpr int kEarlySameKbps = -1;             // SlotConfig::earlyKbps: the early copy at the service's own rate, whatever that is

enum class RepeatMode { List = 0, One = 1, Once = 2 };   // Repeat list (default), Repeat one, Play once

struct SlotConfig {
    std::string serviceName;      // up to 16 characters; used when useFileName is off
    bool useFileName = false;     // the service name follows the current track (title tag, else the file name)
    bool mono = false;            // send this station in mono: all of its bitrate goes to one channel
    int kbps = 0;                 // this service's own audio rate; 0: the one chosen for the whole signal
    int earlyKbps = 0;            // the song list also goes out some songs ahead, at this rate (4, 8, 16, 32, 72, 128 or kEarlySameKbps), so that listeners can skip; 0: not
    std::string callsign;         // station callsign of the slot, up to 12 characters
    bool web = false;             // a web stream (url) instead of songs
    std::string url;
    bool data = false;            // a data service: what arrives on dataPort is sent instead of sound
    int dataPort = 0;             // 0: kDataInPort + the service number
    std::string nowPlaying;       // follows the current track while playing (up to 64); not saved
    std::vector<std::string> tracks;
    bool shuffle = false;
    RepeatMode repeat = RepeatMode::List;
    uint32_t seed = 1;            // shuffle seed (the order is the same for the same seed)
    void sanitize();
};

// Cut at the limit without splitting a UTF-8 sequence; line breaks become spaces
std::string cutText(std::string s, size_t maxBytes);
// "/a/b/Song One.mp3" -> "Song One"
std::string fileStem(const std::string& path);
// The title from the file's tags when there is one, else the file name without its extension
std::string trackLabel(const std::string& path, const std::string& title);
// The service name to send: the typed one, or (useFileName) the current track's label; 16 characters at most
std::string serviceNameFor(const SlotConfig& c, const std::string& path, const std::string& title);
// "Artist - Title" when the file is tagged with an artist, else the title (or file name); 64 characters at most
std::string nowPlayingFor(const std::string& path, const std::string& title, const std::string& artist = "");
// The first line with text in a file another program writes the current song into; "" when there is none or it cannot be read
std::string nowPlayingFromFile(const std::string& path);
// The beacon text a track change sends: "service: now playing" (100 characters at most); the one alone when the other is empty
std::string beaconTextFor(const std::string& service, const std::string& nowPlaying);

// 0 .. n-1 in play order. Not shuffled: 0, 1, 2 ...; shuffled: a Fisher-Yates permutation that depends only on (n, seed, round).
std::vector<size_t> playOrder(size_t n, bool shuffle, uint32_t seed, uint32_t round = 0);
// The order a list plays in its round: playOrder, with the first two songs of a round swapped when it would start with the last song of the round before.
// Two songs always take turns. Rounds before the first one (Previous at the very start) have the first one's order.
std::vector<size_t> roundOrder(size_t n, bool shuffle, uint32_t seed, int64_t round);
// Where a song is in a list: at index `near`, else the nearest one with that path; -1 when it is not there
int findTrack(const std::vector<std::string>& tracks, const std::string& path, int near);

// Where the list is. usable(i) false skips a track (a missing file); every move returns the track index, or -1 when nothing can be played
// (the list ended in Play once, or no track is usable).
class PlaylistCursor {
public:
    PlaylistCursor() = default;
    PlaylistCursor(size_t n, bool shuffle, uint32_t seed, RepeatMode repeat, std::function<bool(size_t)> usable = nullptr);
    int start();                       // the first usable track in play order
    void jumpTo(size_t idx);           // make track idx the current one (the list was edited while it plays)
    int current() const { return cur_; }
    int next(bool manual = false);     // the track that follows; manual (the Skip button) leaves Repeat one
    int prev();                        // after the end of a Play once list: its last track
    int peekNext() const;              // what next() would give, without moving
    std::vector<int> peekAhead(size_t k) const;   // the next k tracks in play order (shuffle and repeat applied), without moving; shorter when the list ends
    bool finished() const { return finished_; }
    int64_t place() const { return round_ * (int64_t)n_ + pos_ + (finished_ ? 1 : 0); }   // counts on over the rounds: one place, one turn of one song
private:
    int land(long pos, int dir);
    size_t n_ = 0;
    bool shuffle_ = false;
    uint32_t seed_ = 1;
    int64_t round_ = 0;
    RepeatMode repeat_ = RepeatMode::List;
    std::function<bool(size_t)> usable_;
    std::vector<size_t> order_;
    long pos_ = -1;
    int cur_ = -1;
    bool finished_ = false;
};

// .m3u8 as plain text: one path per line, '#' lines are comments, blank lines and a UTF-8 BOM are ignored. A relative path is resolved against baseDir.
std::vector<std::string> parseM3u8(const std::string& text, const std::string& baseDir = "");
std::string saveM3u8Text(const std::vector<std::string>& tracks);
bool loadM3u8File(const std::string& file, std::vector<std::string>& tracks, std::string& err);
bool saveM3u8File(const std::string& file, const std::vector<std::string>& tracks, std::string& err);

bool isAudioFile(const std::string& path);                          // by extension: wav flac mp3 m4a ogg aiff aif
std::vector<std::string> listAudioFolder(const std::string& dir);   // the audio files of a folder, sorted by name (no sub-folders)
bool trackExists(const std::string& path);

}  // namespace kaalapp
