// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal remote control over a real local connection: the page, the password, the state and the commands.
#include "remote.h"
#include "api_song.h"
#include "net/tcp_client.h"
#include <cstdio>
#include <filesystem>
#include <string>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static std::string ask(int port, const std::string& request) {
    std::string err, out;
    const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", port, 2000, err);
    if (c == dect2::kBadSock) return out;
    dect2::sockSend(c, request.data(), request.size());
    char b[4096];
    while (dect2::sockWait(c, false, 3000) > 0) {
        const long long k = dect2::sockRecv(c, b, sizeof b);
        if (k <= 0) break;
        out.append(b, (size_t)k);
    }
    dect2::sockClose(c);
    return out;
}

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
    one.name = "A \"quoted\" name"; one.songs = {"one", "two"}; one.playing = 1;
    st.stations.push_back(one);
    srv.publish(st);
    const int p = srv.port();
    CHECK(ask(p, "GET / HTTP/1.1\r\nHost: x\r\n\r\n").find("OnAir KAAL remote") != std::string::npos);
    CHECK(ask(p, "GET /api/state HTTP/1.1\r\nHost: x\r\n\r\n").find("401") != std::string::npos);
    CHECK(ask(p, "GET /api/state HTTP/1.1\r\nx-key: wrong\r\n\r\n").find("401") != std::string::npos);
    const std::string s = ask(p, "GET /api/state HTTP/1.1\r\nx-key: " + pw + "\r\n\r\n");
    CHECK(s.find("200 OK") != std::string::npos && s.find("A \\\"quoted\\\" name") != std::string::npos && s.find("\"songs\":[\"one\",\"two\"]") != std::string::npos);
    const std::string body = "action=remove&station=0&song=1";
    const std::string post = "POST /api/do HTTP/1.1\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
    CHECK(ask(p, post + "\r\n" + body).find("401") != std::string::npos && srv.takeCommands().empty());   // no password, nothing happens
    CHECK(ask(p, post + "X-Key: " + pw + "\r\n\r\n" + body).find("200 OK") != std::string::npos);
    const auto got = srv.takeCommands();
    CHECK(got.size() == 1 && got[0].action == "remove" && got[0].song == 1);
    CHECK(ask(p, "GET /etc/passwd HTTP/1.1\r\n\r\n").find("404") != std::string::npos);
    CHECK(safeUploadName("../../etc/x.mp3") == "x.mp3" && safeUploadName("C:\\a\\.b.png") == "b.png" && safeUploadName("run.sh").empty() && safeUploadName(".mp3").empty());
    const auto dir = std::filesystem::temp_directory_path() / ("kaal_remote_" + pw);
    std::filesystem::create_directories(dir);
    const std::string data(100000, 'x');
    const std::string up = "POST /api/upload?name=..%2Fsong.mp3 HTTP/1.1\r\nContent-Length: " + std::to_string(data.size()) + "\r\n";
    CHECK(ask(p, up + "X-Key: " + pw + "\r\n\r\n" + data).find("409") != std::string::npos);   // no folder chosen yet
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
