// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The song information from a player or a Spotify account: the parts that need no player and no network (hashes, the sign-in challenge,
// the JSON reader, the answers of Spotify and of the system players).
#include "now_playing.h"
#include <cstdio>
#include <string>

using namespace kaalapp;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static std::string hex(const std::string& b) {
    std::string o;
    char h[3];
    for (unsigned char c : b) { std::snprintf(h, sizeof h, "%02x", c); o += h; }
    return o;
}

int main() {
    // SHA-256 (FIPS 180-2 examples) and the PKCE example of RFC 7636, appendix B
    CHECK(hex(sha256("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "sha256 abc");
    CHECK(hex(sha256("")) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "sha256 empty");
    CHECK(hex(sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")) == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "sha256 two blocks");
    CHECK(pkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk") == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM", "PKCE challenge %s",
          pkceChallenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk").c_str());
    CHECK(urlEncode("http://127.0.0.1:8899/callback") == "http%3A%2F%2F127.0.0.1%3A8899%2Fcallback", "urlEncode");
    CHECK(base64Url("\xfb\xff") == "-_8", "base64Url");

    // JSON
    const Json j = Json::parse(R"({"a":[1,2.5,{"b":"x\"y"}],"t":true,"n":null,"u":"café 🎵"})");
    CHECK(j.type == Json::Object && j["a"].a.size() == 3 && j["a"][1].n == 2.5 && j["a"][2]["b"].s == "x\"y" && j["t"].b, "JSON structure");
    CHECK(j["u"].s == "caf\xc3\xa9 \xf0\x9f\x8e\xb5", "JSON unicode '%s'", j["u"].s.c_str());
    CHECK(j["missing"]["deeper"].type == Json::Null, "JSON missing key");
    CHECK(Json::parse("{\"a\":").type == Json::Null && Json::parse("").type == Json::Null, "broken JSON gives null");

    // Spotify: what is playing (a track and a podcast episode) and the queue
    const std::string cur = R"({"timestamp":1,"progress_ms":83500,"is_playing":true,"currently_playing_type":"track",
        "item":{"name":"Virtual Insanity","duration_ms":340600,"artists":[{"name":"Jamiroquai"}],
        "album":{"name":"Travelling Without Moving","images":[{"url":"https://i.scdn.co/image/big","width":640,"height":640},
                 {"url":"https://i.scdn.co/image/mid","width":300,"height":300},{"url":"https://i.scdn.co/image/small","width":64,"height":64}]}}})";
    const NowPlaying n = parseSpotifyCurrent(cur);
    std::printf("spotify: '%s' %d of %d s, art %s, playing %d\n", n.text().c_str(), n.positionSec, n.durationSec, n.artUrl.c_str(), (int)n.playing);
    CHECK(n.found && n.playing && n.text() == "Jamiroquai - Virtual Insanity" && n.album == "Travelling Without Moving", "Spotify track");
    CHECK(n.durationSec == 341 && n.positionSec == 84 && n.artUrl == "https://i.scdn.co/image/mid", "Spotify times and cover");
    const NowPlaying ep = parseSpotifyCurrent(R"({"is_playing":false,"progress_ms":0,"item":{"name":"Episode 4","duration_ms":60000,"show":{"name":"A Podcast"},"images":[{"url":"https://x/p","width":640}]}})");
    CHECK(ep.found && !ep.playing && ep.text() == "A Podcast - Episode 4" && ep.artUrl == "https://x/p", "Spotify episode '%s'", ep.text().c_str());
    CHECK(!parseSpotifyCurrent("").found && !parseSpotifyCurrent(R"({"item":null})").found, "nothing playing");
    const std::vector<std::string> q = parseSpotifyQueue(R"({"currently_playing":{"name":"Now"},"queue":[
        {"name":"Cosmic Girl","artists":[{"name":"Jamiroquai"}]},{"name":"Alright","artists":[{"name":"Jamiroquai"},{"name":"Guest"}]},{"name":"Third","artists":[]}]})", 2);
    CHECK(q.size() == 2 && q[0] == "Jamiroquai - Cosmic Girl" && q[1] == "Jamiroquai, Guest - Alright", "Spotify queue");

    // the system players' lines: macOS (seconds), Linux playerctl (microseconds), Windows (seconds, "Playing")
    const NowPlaying mac = parsePlayerLine("playing\tTitle One\tSome Artist\tAn Album\t215\t12\thttps://i.scdn.co/image/abc\n", 1.0);
    CHECK(mac.found && mac.playing && mac.text() == "Some Artist - Title One" && mac.durationSec == 215 && mac.positionSec == 12 && mac.artUrl == "https://i.scdn.co/image/abc", "macOS line");
    const NowPlaying lin = parsePlayerLine("Paused\tSong\tBand\t\t215000000\t1500000\tfile:///tmp/a.png", 1e-6);
    CHECK(lin.found && !lin.playing && lin.durationSec == 215 && lin.positionSec == 2 && lin.artUrl == "file:///tmp/a.png", "Linux line");
    const NowPlaying win = parsePlayerLine("Playing\tTrack\t\tAlbum\t180\t30\t", 1.0);
    CHECK(win.found && win.text() == "Track" && win.durationSec == 180, "Windows line, no artist");
    CHECK(!parsePlayerLine("none", 1).found && !parsePlayerLine("stopped", 1).found && !parsePlayerLine("", 1).found, "nothing found");

    // the feed writes into the station's song information and clears what it set when switched off
    {
        auto song = std::make_shared<ApiSong>();
        NowPlayingFeed f(song, "/nonexistent");
        f.configure(SongInfoSource::Off, "", "");
        CHECK(!song->active() && f.coverSong().empty(), "an idle feed sets nothing");
    }
    if (fails) { std::printf("%d failed\n", fails); return 1; }
    std::printf("OK\n");
    return 0;
}
