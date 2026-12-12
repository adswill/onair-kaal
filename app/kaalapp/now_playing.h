// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The song information of a station that plays through an audio cable, taken from where the music comes from, with nothing to set up:
//   - this computer's player: Spotify or Music on macOS (AppleScript), any player on Windows (the system media controls) and on Linux
//     (MPRIS through playerctl): title, artist, album, the song's length and time played, and the cover where the player gives one;
//   - the station owner's Spotify account (the Spotify Web API, with the owner's own Client ID): the same plus the songs that come next.
// A NowPlayingFeed polls the chosen source on its own thread and writes into the station's ApiSong (the now-playing text and the song
// guide) and a cover picture file.
#pragma once
#include "api_song.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace kaalapp {

enum class SongInfoSource { Off = 0, ThisComputer = 1, Spotify = 2 };

struct NowPlaying {
    bool found = false;      // a player has a song (playing or paused)
    bool playing = false;
    std::string title, artist, album, artUrl;
    int durationSec = 0, positionSec = 0;
    std::vector<std::string> next;   // "Artist - Title", in play order (Spotify account only)
    std::string text() const;        // "Artist - Title", or the title alone
};

// ---- pure helpers (tested)
// One line "state<TAB>title<TAB>artist<TAB>album<TAB>length<TAB>position<TAB>art url" (the system readers print it); timeScale turns the
// two times into seconds (1 for seconds, 1e-6 for microseconds). "none" or "stopped": nothing found.
NowPlaying parsePlayerLine(const std::string& line, double timeScale);
// The Spotify Web API answers of /v1/me/player/currently-playing and /v1/me/player/queue
NowPlaying parseSpotifyCurrent(const std::string& json);
std::vector<std::string> parseSpotifyQueue(const std::string& json, size_t max = 8);

std::string sha256(const std::string& data);          // 32 raw bytes
std::string base64Url(const std::string& data);       // no padding
std::string pkceChallenge(const std::string& verifier);   // base64Url(sha256(verifier))
std::string urlEncode(const std::string& s);

// A small JSON reader: objects, arrays, strings (with \u escapes), numbers, true, false, null.
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> a;
    std::map<std::string, Json> o;
    const Json& operator[](const std::string& key) const;   // a Null when it is not there
    const Json& operator[](size_t i) const;
    static Json parse(const std::string& text);              // a Null when it does not parse
};

// ---- the readers (they run other programs: call them from a worker thread)
NowPlaying readThisComputer(std::string& why);   // why: what is missing when nothing can be read

constexpr int kSpotifyPort = 8899;   // the redirect address the owner adds to their Spotify app: http://127.0.0.1:8899/callback
std::string spotifyRedirect();

struct SpotifyTokens {
    std::string access, refresh;
    int64_t expires = 0;   // steady seconds
};
bool spotifyRefresh(const std::string& clientId, SpotifyTokens& t, std::string& why);
NowPlaying readSpotify(const std::string& clientId, SpotifyTokens& t, std::string& why);

// The "Connect Spotify" sign-in: opens the browser at Spotify's page, takes the answer on 127.0.0.1:8899, swaps it for the tokens.
class SpotifyLogin {
public:
    ~SpotifyLogin();
    bool start(const std::string& clientId, std::string& why);   // false: the port is taken or there is no Client ID
    void cancel();
    // 0 waiting, 1 done (refreshToken() is set), -1 failed (why())
    int state() const;
    std::string why() const;
    std::string refreshToken() const;
    bool running() const { return th_.joinable() && state() == 0; }
private:
    void run(std::string clientId, std::string verifier, std::string stateKey, long long listener);
    std::thread th_;
    std::atomic<bool> quit_{false};
    mutable std::mutex mu_;
    int state_ = 0;
    std::string why_, refresh_;
};

// Polls the chosen source every few seconds and keeps the station's ApiSong and cover picture up to date.
class NowPlayingFeed {
public:
    explicit NowPlayingFeed(std::shared_ptr<ApiSong> song, std::string coverDir);
    ~NowPlayingFeed();
    // Starts (or changes) the source; Off stops it and clears the song it set.
    void configure(SongInfoSource src, const std::string& clientId, const std::string& refreshToken);
    struct Status {
        SongInfoSource src = SongInfoSource::Off;
        NowPlaying now;
        std::string why;            // why nothing is shown, or ""
        std::string refreshToken;   // Spotify may give a new one: the window saves it
    };
    Status status() const;
    // A song path whose cover is the current song's picture ("<dir>/np<n>.song" with "<dir>/np<n>.jpg" beside it), or "" without one.
    std::string coverSong() const;
private:
    void run(uint64_t gen);
    void startThread();   // under mu_
    std::shared_ptr<ApiSong> song_;
    std::string coverDir_;
    // A change of source never waits for the old reader on the window thread (a curl in flight took up to 75 s): the old thread is
    // told by gen_ that it is out of date, finishes on its own and is joined later.
    struct Reader { std::thread th; std::shared_ptr<std::atomic<bool>> done; };
    std::vector<Reader> readers_;   // guarded by mu_; the last one is current
    uint64_t gen_ = 0;              // guarded by mu_
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool quit_ = false;
    SongInfoSource src_ = SongInfoSource::Off;
    std::string clientId_;
    SpotifyTokens tokens_;
    Status st_;
    std::string artUrl_, cover_;
    int coverN_ = 0;
    bool setSong_ = false;
};

}  // namespace kaalapp
