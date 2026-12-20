// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal remote control over a real local connection: the page, the password, the state and the commands.
#include "remote.h"
#include "api_song.h"
#include "kaalm_tx_settings.h"
#include "api_song.h"
#include "net/tcp_client.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static std::string ask(int port, const std::string& request, int patienceMs = 3000) {
    std::string err, out;
    const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", port, 2000, err);
    if (c == dect2::kBadSock) return out;
    dect2::sockSend(c, request.data(), request.size());
    char b[4096];
    while (dect2::sockWait(c, false, patienceMs) > 0) {
        const long long k = dect2::sockRecv(c, b, sizeof b);
        if (k <= 0) break;
        out.append(b, (size_t)k);
    }
    dect2::sockClose(c);
    return out;
}

// The window's side: takes every request at once, keeps its commands and says yes
struct Window {
    kaalapp::RemoteServer& srv;
    std::mutex mu;
    std::vector<kaalapp::RemoteCommand> got;
    std::atomic<bool> quit{false}, away{false};
    std::thread th;
    explicit Window(kaalapp::RemoteServer& s) : srv(s), th([this] {
        while (!quit) {
            if (!away) for (const auto& q : srv.takeRequests()) {
                { std::lock_guard<std::mutex> l(mu); got.insert(got.end(), q.commands.begin(), q.commands.end()); }
                srv.answer(q.id, kaalapp::RemoteAnswer());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }) {}
    ~Window() { quit = true; th.join(); }
    std::vector<kaalapp::RemoteCommand> take() { std::lock_guard<std::mutex> l(mu); std::vector<kaalapp::RemoteCommand> o; o.swap(got); return o; }
};

int main() {
    {   // the now-playing API: title, times and upcoming songs from a script
        kaalapp::RemoteCommand c;
        CHECK(kaalapp::parseRemoteCommand("action=nowplaying&station=1&title=Blue+Monday&duration=449&elapsed=12&next=One&next=Two+Words", c));
        CHECK(c.station == 1 && c.value == "Blue Monday" && c.duration == 449 && c.elapsed == 12 && c.next.size() == 2 && c.next[1] == "Two Words");
        kaalapp::ApiSong a;
        CHECK(!a.active() && a.schedule().tracks.empty());
        a.set(c.value, c.duration, c.elapsed, c.next);
        const auto g = a.schedule();
        CHECK(a.active() && a.title() == "Blue Monday" && g.tracks.size() == 3 && g.tracks[0].durationSec == 449 && g.tracks[0].startSec <= -12 && g.tracks[0].startSec > -14);
        CHECK(g.tracks[1].counter == g.tracks[0].counter + 1 && g.tracks[1].startSec > 400);
        a.set("", 0, 0, {});
        CHECK(!a.active());
    }
    using namespace kaalapp;
    RemoteCommand cmd;
    CHECK(parseRemoteCommand("action=name&station=2&value=My+r%C3%A1dio+%26+more&song=-1", cmd) && cmd.station == 2 && cmd.value == "My r\xC3\xA1" "dio & more");
    CHECK(!parseRemoteCommand("action=format_disk", cmd) && !parseRemoteCommand("", cmd));
    const std::string pw = newRemotePassword();
    CHECK(pw.size() == 10 && pw != newRemotePassword());

    RemoteServer srv;
    std::string err;
    CHECK(srv.start(0, pw, err));
    RemoteState st;
    st.onAir = true;
    RemoteStation one;
    one.name = "A \"quoted\" name"; one.songs = {"one", "two"}; one.playing = 1; one.next = "Next: two, in 12 s";
    st.stations.push_back(one);
    srv.publish(st);
    const int p = srv.port();
    Window window(srv);
    CHECK(ask(p, "GET / HTTP/1.1\r\nHost: x\r\n\r\n").find("OnAir KAAL remote") != std::string::npos);
    CHECK(ask(p, "GET /api/state HTTP/1.1\r\nHost: x\r\n\r\n").find("401") != std::string::npos);
    CHECK(ask(p, "GET /api/state HTTP/1.1\r\nx-key: wrong\r\n\r\n").find("401") != std::string::npos);
    const std::string s = ask(p, "GET /api/state HTTP/1.1\r\nx-key: " + pw + "\r\n\r\n");
    CHECK(s.find("\"playing\":1,\"next\":\"Next: two, in 12 s\"") != std::string::npos);
    CHECK(s.find("200 OK") != std::string::npos && s.find("A \\\"quoted\\\" name") != std::string::npos && s.find("\"songs\":[\"one\",\"two\"]") != std::string::npos);
    const std::string body = "action=remove&station=0&song=1";
    const std::string post = "POST /api/do HTTP/1.1\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    CHECK(ask(p, post + "\r\n" + body).find("401") != std::string::npos && window.take().empty());   // no password, nothing happens
    CHECK(ask(p, post + "X-Key: " + pw + "\r\n\r\n" + body).find("200 OK") != std::string::npos);
    const auto got = window.take();
    CHECK(got.size() == 1 && got[0].action == "remove" && got[0].song == 1);
    CHECK(ask(p, "GET /etc/passwd HTTP/1.1\r\n\r\n").find("404") != std::string::npos);
    {   // the simple form of the API
        auto get = [&](const std::string& t) { return ask(p, "GET " + t + " HTTP/1.1\r\nX-Key: " + pw + "\r\n\r\n"); };
        auto has = [](const std::string& r, const char* w) { return r.find(w) != std::string::npos; };
        CHECK(has(ask(p, "GET /api/help HTTP/1.1\r\n\r\n"), "/api/web?service=1"));
        CHECK(has(ask(p, "GET /api/stop HTTP/1.1\r\n\r\n"), "401") && window.take().empty());
        CHECK(has(ask(p, "GET /api/stop?key=wrong HTTP/1.1\r\n\r\n"), "401") && window.take().empty());
        CHECK(has(ask(p, "GET /api/stop?key=" + pw + " HTTP/1.1\r\n\r\n"), "{\"ok\":true}"));
        auto c = window.take();
        CHECK(c.size() == 1 && c[0].action == "stop");
        CHECK(has(get("/api/state"), "\"source\":\"songs\""));
        CHECK(has(get("/api/set?weather=Sunny+day&stationname=R%26B&guide=off"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 3 && c[0].key == "weather" && c[0].value == "Sunny day" && c[1].value == "R&B" && c[2].value == "0");
        // now-playing text per service: service= picks it, service 1 when absent; old settings files keep working
        CHECK(has(get("/api/set?service=2&nowplaying=Two+Now&nowplayingfile=np.txt"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 2 && c[0].key == "nowplaying" && c[0].station == 1 && c[0].value == "Two Now" && c[1].key == "nowplayingfile" && c[1].station == 1);
        CHECK(has(get("/api/set?nowplaying=One+Now"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 1 && c[0].station == 0);
        {
            KaalmTxSettings k;
            k.npText(c[0].station) = c[0].value;
            k.npText(1) = "Two Now"; k.npText(7) = "Eight";
            k.npFile(1) = "/m/np2.txt";
            CHECK(k.nowPlaying == "One Now" && k.npText(1) == "Two Now" && k.npText(2).empty());
            const KaalmTxSettings back = KaalmTxSettings::parse(k.text());
            CHECK(back.nowPlaying == "One Now" && back.npText(1) == "Two Now" && back.npText(7) == "Eight" && back.npFile(1) == "/m/np2.txt" && back.npText(3).empty());
            const KaalmTxSettings old = KaalmTxSettings::parse("nowPlaying=Old Text\nnowPlayingFile=/x/a.txt\n");   // a file from before: service 1 unchanged
            CHECK(old.nowPlaying == "Old Text" && old.nowPlayingFile == "/x/a.txt" && old.npText(1).empty());
            TypedNow live;   // what service 2's metadata asks each segment: a later change is seen without a restart
            live.set(k.npText(1), k.npFile(1));
            CHECK(live.text() == "Two Now");
            k.npText(1) = "Changed";
            live.set(k.npText(1), k.npFile(1));
            CHECK(live.text() == "Changed");
        }
        // service bio: servicebio + service=N; bio stays the station's
        CHECK(has(get("/api/set?service=2&servicebio=Two+bio&bio=Station+bio"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 2 && c[0].key == "servicebio" && c[0].station == 1 && c[0].value == "Two bio" && c[1].key == "bio" && c[1].value == "Station bio");
        {
            KaalmTxSettings k;
            k.bio = "Station bio"; k.serviceBio[1] = "Two bio"; k.serviceBio[2] = std::string(300, 'x');
            const KaalmTxSettings back = KaalmTxSettings::parse(k.text());
            CHECK(back.bio == "Station bio" && back.serviceBio[1] == "Two bio" && back.serviceBio[0].empty() && back.serviceBioSent(2).size() == 300);
            CHECK(KaalmTxSettings::parse("bio=Old\n").serviceBio[1].empty());
            k.serviceTheme[0] = 1; k.serviceTheme[7] = 1; k.serviceTheme[3] = 9;   // each service's theme; a number this version does not know is none
            const KaalmTxSettings th = KaalmTxSettings::parse(k.text());
            CHECK(th.serviceTheme[0] == 1 && th.serviceTheme[7] == 1 && th.serviceTheme[1] == 0 && th.serviceTheme[3] == 0);
            CHECK(KaalmTxSettings::parse("bio=Old\n").serviceTheme[0] == 0);
        }
        CHECK(has(get("/api/service?service=2&name=Rock&mono=yes&repeat=once"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 3 && c[0].station == 1 && c[0].action == "service" && c[0].key == "name" && c[1].value == "1" && c[2].value == "once");
        CHECK(has(get("/api/service?service=2&repeat=2"), "repeat must be list, one or once") && window.take().empty());
        CHECK(has(get("/api/data?service=3&port=6000"), "200 OK"));
        c = window.take();
        CHECK(c.size() == 2 && c[0].action == "dataport" && c[1].action == "datamode" && c[1].value == "1" && c[1].station == 2);
        CHECK(has(get("/api/remove?song=1"), "200 OK") && window.take()[0].song == 0);
        // mistakes are explained and do nothing
        {   // the protection level, by name or number, next to the older keys
            CHECK(has(get("/api/set?bitrate=16&strong=off&profile=17&protection=Extra+weak&oldsignal=on"), "200 OK"));
            const auto c = window.take();
            CHECK(c.size() == 5 && c[1].key == "strong" && c[1].value == "0" && c[2].value == "17" && c[3].key == "protection" && c[3].value == "5" && c[4].key == "oldsignal" && c[4].value == "1");
            CHECK(has(get("/api/set?protection=medium"), "200 OK") && window.take()[0].value == "3");
            CHECK(has(get("/api/set?protection=2"), "200 OK") && window.take()[0].value == "2");
            CHECK(has(get("/api/set?protection=6"), "protection must be") && has(get("/api/set?protection=loud"), "protection must be") && window.take().empty());
            RemoteState r;
            r.protections = {{3, "Medium: 7.1 kHz"}};
            CHECK(has(remoteStateJson(r), "\"protections\":[[3,\"Medium: 7.1 kHz\"]]"));
        }
        CHECK(has(get("/api/set?wether=x"), "unknown setting 'wether'"));
        CHECK(has(get("/api/set?weather=ok&port=banana"), "400") && has(get("/api/next?service=0"), "from 1 to 8"));
        CHECK(has(get("/api/dance"), "there is no command") && has(get("/api/stop?now=1"), "does not take"));
        CHECK(window.take().empty());
        const std::string text = "text=from+a+post";
        CHECK(has(ask(p, "POST /api/send?service=2 HTTP/1.1\r\nX-Key: " + pw + "\r\nContent-Length: " + std::to_string(text.size()) + "\r\n\r\n" + text), "200 OK"));
        c = window.take();
        CHECK(c.size() == 1 && c[0].action == "senddata" && c[0].value == "from a post" && c[0].station == 1);
    }
    {   // JSON as the body, bad text, big bodies, callers that come together
        auto post = [&](const std::string& t, const std::string& type, const std::string& b) {
            return ask(p, "POST " + t + " HTTP/1.1\r\nX-Key: " + pw + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(b.size()) + "\r\n\r\n" + b);
        };
        CHECK(post("/api/service", "application/json", "{\"service\":3,\"name\":\"R & B\",\"mono\":true,\"bitrate\":16}").find("200 OK") != std::string::npos);
        auto c = window.take();
        CHECK(c.size() == 3 && c[0].station == 2);
        for (const auto& x : c) CHECK((x.key == "name" && x.value == "R & B") || (x.key == "mono" && x.value == "1") || (x.key == "bitrate" && x.value == "16"));
        CHECK(post("/api/set", "application/json", "{oops").find("\"code\":\"bad_request\"") != std::string::npos && window.take().empty());
        CHECK(post("/api/set", "application/x-www-form-urlencoded", std::string(70000, 'x')).find("413") != std::string::npos);
        CHECK(jsonQuote("a\xFF\"\n") == "\"a\xEF\xBF\xBD\\\"\\n\"");
        std::vector<std::thread> many;
        std::atomic<int> fine{0};
        for (int i = 0; i < 12; i++) many.emplace_back([&] { if (ask(p, "GET /api/next?key=" + pw + " HTTP/1.1\r\n\r\n").find("{\"ok\":true}") != std::string::npos) fine++; });
        for (auto& t : many) t.join();
        CHECK(fine == 12 && window.take().size() == 12);
        // a window that does not react (a file window is open): nothing is done, and the caller hears that
        srv.setPickUpSeconds(1);   // the check is that the caller hears 504, not that it waits the full ten seconds
        window.away = true;
        std::string refused;
        std::thread slow([&] { refused = ask(p, "GET /api/stop?key=" + pw + " HTTP/1.1\r\n\r\n", 60000); });
        CHECK(ask(p, "GET /api/state?key=" + pw + " HTTP/1.1\r\n\r\n").find("200 OK") != std::string::npos);   // the state does not need the window
        slow.join();
        CHECK(refused.find("504") != std::string::npos && refused.find("\"code\":\"no_answer\"") != std::string::npos);
        window.away = false;
        srv.setPickUpSeconds(10);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(window.take().empty());
    }
    CHECK(safeUploadName("../../etc/x.mp3") == "x.mp3" && safeUploadName("C:\\a\\.b.png") == "b.png" && safeUploadName("run.sh").empty() && safeUploadName(".mp3").empty());
    const auto dir = std::filesystem::temp_directory_path() / ("kaal_remote_" + pw);
    std::filesystem::create_directories(dir);
    const std::string data(100000, 'x');
    const std::string up = "POST /api/upload?name=..%2Fsong.mp3 HTTP/1.1\r\nContent-Length: " + std::to_string(data.size()) + "\r\n";
    {   // no folder chosen yet: the caller hears that even while a large file is still on its way (closed with it unread, Windows reset the connection)
        const std::string big(4u << 20, 'x');
        CHECK(ask(p, "POST /api/upload?name=big.mp3 HTTP/1.1\r\nContent-Length: " + std::to_string(big.size()) + "\r\nX-Key: " + pw + "\r\n\r\n" + big).find("409") != std::string::npos);
    }
    CHECK(ask(p, up + "X-Key: " + pw + "\r\n\r\n" + data).find("409") != std::string::npos);
    srv.setFolder(dir.string());
    CHECK(ask(p, up + "X-Key: " + pw + "\r\n\r\n" + data).find("200 OK") != std::string::npos);
    CHECK(std::filesystem::file_size(dir / "song.mp3") == data.size());
    CHECK(ask(p, up + "X-Key: " + pw + "\r\n\r\n" + data).find("200 OK") != std::string::npos && std::filesystem::exists(dir / "song (2).mp3"));
    std::filesystem::remove_all(dir);
    srv.stop();
    CHECK(!srv.running());
    if (fails) return 1;
    printf("test_kaalapp_remote: ok\n");
    return 0;
}
