// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal playlists: play order, shuffle with a seed, repeat modes, name derivation, .m3u8, missing files, the settings round trip and the gapless
// source (two generated WAV files). No GUI, no sound.
#include "playlist_source.h"
#include "settings.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

namespace fs = std::filesystem;
using namespace kaalapp;

static void wav(const std::string& path, int rate, int frames, int16_t value) {
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto w16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    const uint32_t bytes = (uint32_t)frames * 4;
    f.write("RIFF", 4); w32(36 + bytes); f.write("WAVEfmt ", 8); w32(16); w16(1); w16(2); w32((uint32_t)rate); w32((uint32_t)rate * 4); w16(4); w16(16);
    f.write("data", 4); w32(bytes);
    for (int i = 0; i < frames; i++) { w16((uint16_t)value); w16((uint16_t)value); }
}

static std::vector<int> drain(PlaylistSource& src, int blocks, int blockFrames) {   // the track number (value / 1000) of every frame
    std::vector<int> out;
    std::vector<float> b((size_t)blockFrames * 2);
    for (int k = 0; k < blocks; k++) {
        src.pull(b.data(), blockFrames);
        for (int i = 0; i < blockFrames; i++) out.push_back((int)std::lround(b[(size_t)i * 2] * 32768.0 / 1000.0));
    }
    return out;
}

int main() {
    const fs::path dir = fs::temp_directory_path() / ("kaalapp_playlist_test_" + std::to_string((long)getpid()));
    fs::create_directories(dir);
    {   // order and shuffle
        CHECK(playOrder(4, false, 7) == (std::vector<size_t>{0, 1, 2, 3}));
        const auto a = playOrder(50, true, 42), b = playOrder(50, true, 42), c = playOrder(50, true, 43), r1 = playOrder(50, true, 42, 1);
        CHECK(a == b && a != c && a != r1);
        CHECK(std::set<size_t>(a.begin(), a.end()).size() == 50 && *std::max_element(a.begin(), a.end()) == 49);
        CHECK(a != playOrder(50, false, 42));
        CHECK(playOrder(0, true, 1).empty() && playOrder(1, true, 1) == std::vector<size_t>{0});
    }
    {   // repeat list: wraps; repeat one: stays unless skipped; play once: ends; prev wraps
        PlaylistCursor l(3, false, 1, RepeatMode::List);
        CHECK(l.start() == 0 && l.next() == 1 && l.next() == 2 && l.peekNext() == 0 && l.next() == 0 && l.prev() == 2 && l.prev() == 1);
        PlaylistCursor o(3, false, 1, RepeatMode::One);
        CHECK(o.start() == 0 && o.next() == 0 && o.next() == 0 && o.next(true) == 1 && o.next() == 1 && o.peekNext() == 1);
        PlaylistCursor once(2, false, 1, RepeatMode::Once);
        CHECK(once.start() == 0 && once.next() == 1 && once.peekNext() == -1 && once.next() == -1 && once.finished() && once.next() == -1);
        PlaylistCursor none(0, false, 1, RepeatMode::List);
        CHECK(none.start() == -1 && none.finished());
        // shuffled repeat list plays every track once per round
        PlaylistCursor s(6, true, 5, RepeatMode::List);
        std::set<int> seen;
        seen.insert(s.start());
        for (int i = 0; i < 5; i++) seen.insert(s.next());
        CHECK(seen.size() == 6);
    }
    {   // shuffle: every song once a round, the same order for the same seed, and never the same song twice in a row, forwards and backwards
        bool once = true, twice = false, back = true, same = true;
        for (int n = 2; n <= 10; n++)
            for (uint32_t seed = 1; seed <= 20; seed++) {
                PlaylistCursor c((size_t)n, true, seed, RepeatMode::List), d((size_t)n, true, seed, RepeatMode::List);
                std::vector<int> all = {c.start()};
                d.start();
                for (int i = 1; i < 50 * n; i++) { all.push_back(c.next(i % 3 == 0)); same = same && d.next() == all.back(); }
                for (int r = 0; r < 50; r++) once = once && std::set<int>(all.begin() + r * n, all.begin() + (r + 1) * n).size() == (size_t)n;
                for (size_t i = 1; i < all.size(); i++) twice = twice || all[i] == all[i - 1];
                for (int i = (int)all.size() - 2; i >= 0; i--) back = back && c.prev() == all[(size_t)i];
                int was = c.current();
                for (int i = 0; i < 3 * n; i++) { const int p = c.prev(); twice = twice || p == was; was = p; }   // and before the very first song
            }
        CHECK(once && same && back && !twice);
        // songs that cannot be played do not bring the same one twice either
        PlaylistCursor gaps(5, true, 1, RepeatMode::List, [](size_t i) { return i == 1 || i == 3; });
        int was = gaps.start();
        for (int i = 0; i < 100; i++) { const int p = gaps.next(); CHECK(p != was); was = p; }
    }
    {   // missing files are skipped
        const std::vector<bool> ok = {true, false, true, false};
        PlaylistCursor c(4, false, 1, RepeatMode::List, [&](size_t i) { return (bool)ok[i]; });
        CHECK(c.start() == 0 && c.next() == 2 && c.next() == 0 && c.prev() == 2);
        PlaylistCursor allBad(3, false, 1, RepeatMode::List, [](size_t) { return false; });
        CHECK(allBad.start() == -1 && allBad.finished());
        PlaylistCursor lastBad(3, false, 1, RepeatMode::Once, [](size_t i) { return i != 2; });
        CHECK(lastBad.start() == 0 && lastBad.next() == 1 && lastBad.next() == -1);
    }
    {   // names
        CHECK(fileStem("/a/b/Song One.mp3") == "Song One" && fileStem("C:\\m\\x.y.flac") == "x.y" && fileStem(".hidden") == ".hidden");
        CHECK(trackLabel("/a/Song.mp3", "") == "Song" && trackLabel("/a/Song.mp3", "  Real Title ") == "Real Title" && trackLabel("/a/Song.mp3", "   ") == "Song");
        SlotConfig c;
        c.serviceName = "Radio Alpha 123456789";
        CHECK(serviceNameFor(c, "/a/x.mp3", "T") == "Radio Alpha 1234");
        c.useFileName = true;
        CHECK(serviceNameFor(c, "/a/A very long file name here.mp3", "") == "A very long file");
        CHECK(serviceNameFor(c, "/a/x.mp3", "Tagged") == "Tagged");
        CHECK(serviceNameFor(c, "", "") == "Radio Alpha 1234");   // nothing playing: the typed name
        CHECK(nowPlayingFor("/a/" + std::string(100, 'q') + ".mp3", "").size() == 64 && nowPlayingFor("", "x").empty());
        CHECK(nowPlayingFor("/a/x.mp3", "Thunderstruck", "AC/DC") == "AC/DC - Thunderstruck");
        CHECK(nowPlayingFor("/a/AC_DC - TNT.mp3", "", "") == "AC_DC - TNT" && nowPlayingFor("/a/x.mp3", "Queen - Time", "Queen") == "Queen - Time");
        {   // now playing from a text file: the first line with text, trimmed
            const std::string f = "np_test.txt";
            FILE* o = std::fopen(f.c_str(), "wb");
            std::fputs("\xEF\xBB\xBF\r\n  New Order - Blue Monday  \r\nsecond\n", o);
            std::fclose(o);
            CHECK(nowPlayingFromFile(f) == "New Order - Blue Monday" && nowPlayingFromFile("no such file").empty());
            std::remove(f.c_str());
        }
        CHECK(cutText("\xC3\xA9\xC3\xA9\xC3\xA9", 5) == "\xC3\xA9\xC3\xA9");   // never half a character
        CHECK(beaconTextFor("Svc", "Song") == "Svc: Song" && beaconTextFor("", "Song") == "Song" && beaconTextFor("Svc", "") == "Svc");
        SlotConfig big;
        big.serviceName = std::string(40, 'a'); big.callsign = std::string(40, 'b'); big.nowPlaying = std::string(200, 'c');
        big.sanitize();
        CHECK(big.serviceName.size() == 16 && big.callsign.size() == 12 && big.nowPlaying.size() == 64);
    }
    {   // m3u8
        const auto t = parseM3u8("\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:1,x\r\n/music/a.mp3\r\n\r\n  /music/b b.flac  \r\nrel/c.wav\r\n", "/lists");
        CHECK(t.size() == 3 && t[0] == "/music/a.mp3" && t[1] == "/music/b b.flac" && t[2] == (std::filesystem::path("/lists") / "rel/c.wav").lexically_normal().string());
        CHECK(parseM3u8("# only a comment\n\n").empty());
        const std::vector<std::string> in = {"/x/1.mp3", "/x/two words.wav"};
        CHECK(parseM3u8(saveM3u8Text(in)) == in);
        const std::string f = (dir / "list.m3u8").string();
        std::string err;
        CHECK(saveM3u8File(f, in, err));
        std::vector<std::string> back;
        CHECK(loadM3u8File(f, back, err) && back == in);
        CHECK(!loadM3u8File((dir / "nope.m3u8").string(), back, err) && !err.empty());
    }
    {   // folder listing: audio only, sorted by name
        const fs::path d = dir / "folder";
        fs::create_directories(d / "sub");
        for (const char* n : {"b.wav", "A.mp3", "c.txt", "a2.flac"}) std::ofstream((d / n).string()) << "x";
        const auto l = listAudioFolder(d.string());
        CHECK(l.size() == 3 && fs::path(l[0]).filename() == "A.mp3" && fs::path(l[1]).filename() == "a2.flac" && fs::path(l[2]).filename() == "b.wav");
        CHECK(listAudioFolder((dir / "missing").string()).empty());
        CHECK(isAudioFile("x.MP3") && !isAudioFile("x.txt") && trackExists(l[0]) && !trackExists((d / "sub").string()));
    }
    {   // settings round trip
        Settings s;
        s.slots[0].serviceName = "My Station"; s.slots[0].callsign = "A1BC/P"; s.slots[0].useFileName = true; s.slots[0].shuffle = true;
        s.slots[0].repeat = RepeatMode::Once; s.slots[0].seed = 123456789u;
        s.slots[0].tracks = {"/m/one.mp3", "/m/with space.wav", "/gone/x.flac"};
        s.slots[1].serviceName = "B side"; s.slots[1].tracks = {"/m/b.mp3"};
        const Settings b = Settings::parse(s.text());
        CHECK(b.text() == s.text());
        CHECK(b.slots[0].tracks == s.slots[0].tracks && b.slots[0].serviceName == "My Station" && b.slots[0].callsign == "A1BC/P");
        CHECK(b.slots[0].useFileName && b.slots[0].shuffle && b.slots[0].repeat == RepeatMode::Once && b.slots[0].seed == 123456789u);
        CHECK(b.slots[1].serviceName == "B side" && b.slots[1].tracks.size() == 1 && !b.slots[1].shuffle && b.slots[1].repeat == RepeatMode::List);
        const Settings d = Settings::parse("slota.count=3\nslota.t0=/a.mp3\nslota.t2=/c.mp3\nslota.repeat=9\nslota.seed=-4\nslota.name=" + std::string(40, 'z') + "\n");
        CHECK(d.slots[0].tracks.size() == 2 && d.slots[0].repeat == RepeatMode::List && d.slots[0].seed == 1 && d.slots[0].serviceName.size() == 16);
        const Settings e;
        CHECK(!e.slots[0].shuffle && e.slots[0].repeat == RepeatMode::List);   // defaults: shuffle off, Repeat list
    }
    {   // a file that opens but holds no sound is skipped for good: it was reopened (and counted as a track change) up to 64 times a block
        const std::string e = (dir / "empty.wav").string();
        wav(e, 48000, 0, 0);
        SlotConfig sc;
        sc.tracks = {e};   // Repeat list: the only song has no sound
        PlaylistSource src(sc);
        drain(src, 10, 4800);
        CHECK(src.changeCount() < 6);
    }
    {   // the gapless source: 1000-frame track "1", 700-frame track "2", a missing file between, Repeat list
        const std::string a = (dir / "a.wav").string(), b = (dir / "b.wav").string(), c = (dir / "c.wav").string();
        wav(a, 48000, 1000, 1000); wav(b, 48000, 700, 2000);
        {
            SlotConfig sc;
            sc.tracks = {a, (dir / "missing.wav").string(), b};
            PlaylistSource src(sc);
            const auto v = drain(src, 1, 1);   // starts on track 1
            CHECK(v[0] == 1);
            const auto v2 = drain(src, 9, 300);   // 2700 frames after the first one
            std::vector<int> all = v;
            all.insert(all.end(), v2.begin(), v2.end());
            // 1000 x 1, 700 x 2, 1000 x 1, ... no zero anywhere
            bool ok = true;
            for (size_t i = 0; i < all.size(); i++) {
                const size_t m = i % 1700;
                const int want = m < 1000 ? 1 : 2;
                if (all[i] != want) { ok = false; fprintf(stderr, "frame %zu: %d want %d\n", i, all[i], want); break; }
            }
            CHECK(ok);
            const PlaylistStatus st = src.status();
            CHECK(st.cur.index == 2 || st.cur.index == 0);
            CHECK(st.changes >= 3 && !st.finished);
        }
        {   // play once ends in silence; skip and previous
            SlotConfig sc;
            sc.tracks = {a, b};
            sc.repeat = RepeatMode::Once;
            PlaylistSource src(sc);
            const auto v = drain(src, 1, 1900);
            CHECK(v[999] == 1 && v[1000] == 2 && v[1699] == 2 && v[1700] == 0 && v[1899] == 0);
            CHECK(src.status().finished);
            SlotConfig s2;
            s2.tracks = {a, b};
            PlaylistSource q(s2);
            drain(q, 1, 100);
            CHECK(q.status().cur.index == 0 && q.status().next.index == 1 && q.status().cur.label == "a");
            q.skip();
            const auto w = drain(q, 1, 10);
            CHECK(w[0] == 2 && q.status().cur.index == 1);
            q.previous();
            CHECK(drain(q, 1, 10)[0] == 1);
            CHECK(q.status().elapsed > 0 && q.status().cur.seconds > 0.01);
        }
        {   // repeat one stays on the track; nothing playable gives silence and finished
            SlotConfig sc;
            sc.tracks = {b};
            sc.repeat = RepeatMode::One;
            PlaylistSource src(sc);
            const auto v = drain(src, 1, 2100);
            bool ok = true;
            for (int x : v) ok = ok && x == 2;
            CHECK(ok);
            SlotConfig bad;
            bad.tracks = {(dir / "x.wav").string()};
            PlaylistSource q(bad);
            CHECK(drain(q, 1, 50)[0] == 0 && q.status().finished);
            std::ofstream((dir / "junk.mp3").string()) << "not audio at all";
            SlotConfig junk;
            junk.tracks = {(dir / "junk.mp3").string(), a};
            PlaylistSource j(junk);
            CHECK(drain(j, 1, 10)[0] == 1);   // an unreadable file is skipped
        }
        {   // edited while on air
            const std::string d = (dir / "d.wav").string();
            wav(d, 48000, 700, 4000);
            SlotConfig sc;
            sc.tracks = {a, b};
            PlaylistSource src(sc);
            drain(src, 1, 100);
            SlotConfig e = sc;
            e.tracks = {d, a, b};   // a song added in front: the one playing carries on where it was
            e.serviceName = "New name";
            src.update(e);
            const auto v = drain(src, 1, 950);
            CHECK(v[0] == 1 && v[899] == 1 && v[900] == 2);
            CHECK(src.config().serviceName == "New name" && src.status().cur.index == 2);
            e.tracks = {d, a};      // the playing song removed: the one now in its place starts at once
            src.update(e);
            CHECK(drain(src, 1, 10)[0] == 1 && src.status().cur.index == 1);
            e.tracks.clear();       // everything removed: silence
            src.update(e);
            CHECK(drain(src, 1, 10)[0] == 0 && src.status().finished);
            e.tracks = {d};         // and a song added to the empty list starts
            src.update(e);
            CHECK(drain(src, 1, 10)[0] == 4);
            SlotConfig none;        // a station that went on air empty
            PlaylistSource q(none);
            CHECK(drain(q, 1, 10)[0] == 0);
            none.tracks = {b};
            q.update(none);
            CHECK(drain(q, 1, 10)[0] == 2);
        }
        {   // the buttons, with two blocks waiting between the list and the air as on a real broadcast
            std::vector<std::string> t;
            for (int k = 1; k <= 6; k++) { t.push_back((dir / ("s" + std::to_string(k) + ".wav")).string()); wav(t.back(), 48000, 1000, (int16_t)(k * 1000)); }
            struct Air {
                PlaylistSource src;
                double sent = 0;
                std::vector<int> heard;   // every frame pulled, in order: heard[sent] is on the air
                explicit Air(const SlotConfig& c) : src(c) { src.setSent([this] { return sent / 48000; }); fill(); }
                void fill() { while (heard.size() < sent + 500) { const auto v = drain(src, 1, 250); heard.insert(heard.end(), v.begin(), v.end()); } }
                void run(int frames) { for (int i = 0; i < frames; i += 50) { sent += 50; fill(); check(); } }
                void check() { if (src.onAir().cur.index + 1 != heard[(size_t)sent]) wrong++; }   // "On air" is the song that is sent
                int song() { return src.onAir().cur.index + 1; }
                int next() { return src.onAir().next.index + 1; }
                int wrong = 0;
            };
            SlotConfig sc;
            sc.tracks = t;
            {   // one click: the next song, named at once, from its start to its end
                Air a(sc);
                a.run(200);
                CHECK(a.song() == 1 && std::fabs(a.src.onAir().elapsed - 200 / 48000.0) < 1e-9);
                a.src.skip();
                CHECK(a.song() == 1 && a.next() == 2 && std::fabs(a.src.onAir().nextIn - ((double)a.heard.size() - 200) / 48000) < 1e-9);
                const size_t at = a.heard.size();
                a.run(2500);
                bool whole = a.heard[at - 1] == 1 && a.heard[at + 1000] == 3;
                for (size_t i = at; i < at + 1000; i++) whole = whole && a.heard[i] == 2;
                CHECK(whole && a.wrong == 0);
            }
            {   // three quick clicks: three songs on; one back: two
                Air a(sc);
                a.run(200);
                for (int want : {2, 3, 4}) { a.src.skip(); CHECK(a.next() == want && a.song() == 1); }
                const size_t at = a.heard.size();
                a.run(600);
                CHECK(a.heard[at - 1] == 1 && a.heard[at] == 4 && a.song() == 4 && a.next() == 5 && a.wrong == 0);
                for (int want : {3, 2, 1, 6}) { a.src.previous(); CHECK(a.next() == want); }
                a.src.skip(); a.src.skip();
                CHECK(a.next() == 2);
                a.run(750);
                CHECK(a.song() == 2 && a.wrong == 0);
                a.src.skip(); a.src.previous();   // there and back: it plays on
                a.run(300);
                CHECK(a.song() == 2 && a.wrong == 0);
            }
            {   // the next song is already waiting to be sent, the old one is still heard: a click means that next song, and it is not skipped
                Air a(sc);
                a.run(700);
                CHECK(a.heard.back() == 2 && a.song() == 1 && a.next() == 2);
                a.src.skip();
                CHECK(a.next() == 2);
                a.run(1000);
                bool whole = true;
                for (size_t i = 1000; i < 2000; i++) whole = whole && a.heard[i] == 2;
                CHECK(whole && a.song() == 2 && a.heard[2000] == 3 && a.wrong == 0);
                a.src.skip(); a.src.skip();
                CHECK(a.next() == 4);
                a.run(600);
                CHECK(a.song() == 4);
            }
            {   // songs moved, added and removed around a click
                Air a(sc);
                a.run(200);
                SlotConfig e = sc;
                std::swap(e.tracks[1], e.tracks[4]);   // song 5 is moved up to be the next one, and clicked before the next block
                a.src.update(e);
                a.src.skip();
                CHECK(a.src.onAir().next.path == t[4]);
                e.tracks.insert(e.tracks.begin(), t[5]);   // a song added in front: the choice stays
                a.src.update(e);
                CHECK(a.src.onAir().next.path == t[4] && a.src.onAir().cur.path == t[0] && a.src.onAir().cur.index == 1);
                e.tracks.erase(std::find(e.tracks.begin(), e.tracks.end(), t[4]));   // the chosen song removed: the one in its place
                a.src.update(e);
                CHECK(a.src.onAir().next.path == t[2]);
                a.run(600);
                CHECK(a.src.onAir().cur.path == t[2] && a.heard[(size_t)a.sent] == 3);
                e.tracks.erase(std::find(e.tracks.begin(), e.tracks.end(), t[2]));   // the song on the air removed: the one in its place is next, also for a click
                a.src.update(e);
                CHECK(a.src.onAir().cur.path == t[2] && a.src.onAir().next.path == t[3]);
                a.src.skip();
                CHECK(a.src.onAir().next.path == t[3]);
                a.run(750);
                CHECK(a.src.onAir().cur.path == t[3]);
            }
            {   // Play once: a click on the last song ends the list, Previous brings it back
                SlotConfig one = sc;
                one.tracks = {t[0], t[1]};
                one.repeat = RepeatMode::Once;
                Air a(one);
                a.run(200);
                a.src.skip(); a.src.skip();
                CHECK(nextSongText(a.src.onAir()).find("Next: the end of the list, in ") == 0);
                a.run(600);
                CHECK(a.src.onAir().finished && a.heard.back() == 0);
                a.src.previous();
                CHECK(a.next() == 2);
                a.run(750);
                CHECK(a.song() == 2);
            }
            {   // Repeat one: a click leaves the song; Previous goes past a file that cannot be read
                SlotConfig one = sc;
                one.repeat = RepeatMode::One;
                Air a(one);
                a.run(700);
                CHECK(a.next() == 1);
                a.src.skip();
                CHECK(a.next() == 2);
                a.run(600);
                CHECK(a.song() == 2 && a.next() == 2);
                SlotConfig bad = sc;
                bad.tracks = {t[0], (dir / "junk.mp3").string(), t[2]};
                Air b(bad);
                b.run(200);
                b.src.previous(); b.run(600);
                CHECK(b.song() == 3);
                b.src.previous(); b.run(750);
                CHECK(b.song() == 1);
            }
            PlaylistStatus say;
            say.next.path = "/m/01.mp3"; say.next.title = "Midnight City"; say.next.artist = "M83"; say.nextIn = 11.4;
            CHECK(nextSongText(say) == "Next: M83 - Midnight City, in 12 s");
            say.nextIn = 125;
            CHECK(nextSongText(say) == "Next: M83 - Midnight City, in 2:05");
        }
        {   // resampling: a 24 kHz file plays twice as many frames at 48 kHz
            wav(c, 24000, 500, 3000);
            SlotConfig sc;
            sc.tracks = {c};
            sc.repeat = RepeatMode::Once;
            PlaylistSource src(sc);
            const auto v = drain(src, 1, 1200);
            int n = 0;
            for (int x : v) if (x == 3) n++;
            CHECK(n > 960 && n <= 1010);
            CHECK(readTitleTag(c).empty());
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (fails) { fprintf(stderr, "%d failures\n", fails); return 1; }
    printf("test_kaalapp_playlist: ok\n");
    return 0;
}
