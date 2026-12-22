// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the API against the program's own window side (api_run.cpp, rx_panel.cpp), over real connections, without a picture: the main thread does what
// a minimised window does. Every setting the program saves can be set over the API, every setting reads back as it was set, and an answer says what became
// of the command: on air means that the signal arrives at (a stand-in for) SimTX.
#include "api_settings.h"
#include "app_state.h"
#include "imgui.h"
#include "kaalm_tx_panel.h"
#include "kaalm_tx_settings.h"
#include "live_audio_source.h"
#include "loopback_simtx.h"
#include "remote_ui.h"
#include "ui.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace kaalapp;
static std::atomic<int> fails{0};
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s  ", __LINE__, #c); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static int gPort = 0;
static std::string gKey = "testtest01";

static std::string ask(const std::string& path, const std::string& body = "", const char* type = "application/x-www-form-urlencoded") {
    std::string err, out;
    const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", gPort, 2000, err);
    if (c == dect2::kBadSock) return "no connection: " + err;
    const std::string r = (body.empty() ? "GET " : "POST ") + path + " HTTP/1.1\r\nX-Key: " + gKey + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
    dect2::sockSend(c, r.data(), r.size());
    char b[8192];
    while (dect2::sockWait(c, false, 40000) > 0) {
        const long long k = dect2::sockRecv(c, b, sizeof b);
        if (k <= 0) break;
        out.append(b, (size_t)k);
    }
    dect2::sockClose(c);
    return out.size() > 9 ? out.substr(9) : out;   // from the status number on
}
static bool has(const std::string& r, const std::string& w) { return r.find(w) != std::string::npos; }
static bool is(const std::string& r, int status) { return r.rfind(std::to_string(status) + " ", 0) == 0; }

static std::string encode(const std::string& s) {
    std::string o;
    char b[4];
    for (unsigned char c : s) { snprintf(b, sizeof b, "%%%02X", c); o += b; }
    return o;
}

static void writeWav(const std::string& path, double hz, int sec) {
    std::vector<int16_t> x((size_t)sec * 48000 * 2);
    for (size_t i = 0; i < x.size(); i++) x[i] = (int16_t)(8000 * std::sin(2 * 3.14159265 * hz * (double)(i / 2) / 48000));
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto u16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    const uint32_t n = (uint32_t)(x.size() * 2);
    f << "RIFF"; u32(36 + n); f << "WAVEfmt "; u32(16); u16(1); u16(2); u32(48000); u32(192000); u16(4); u16(16); f << "data"; u32(n);
    f.write((const char*)x.data(), n);
}

// Every key of the files the settings are saved in belongs to a setting of the API, or is named here with the reason why not.
static void everythingIsCovered() {
    const std::set<std::string> notByApi = {
        "tx:file_a", "tx:file_b", "tx:name_a", "tx:name_b", "tx:call_a", "tx:call_b", "tx:slotB",   // the two services of the first version; /api/service now
        "tx:spotifyToken",                                                                          // a secret: /api/spotify makes and deletes it
        "app:remote", "app:remotefolder",   // whether there is an API, and which folder it sees, is decided at the computer only
        // the voice transmitter of before KAAL-M, which the window no longer has
        "app:callsign", "app:grid", "app:text", "app:lat", "app:lon", "app:power", "app:beacon", "app:frame", "app:bitrate", "app:v4profile", "app:v4voice", "app:v4robust", "app:sweepmode", "app:audiosrc",
        "app:audiodevice", "app:audiofile", "app:tone", "app:micgain", "app:level",
        "service:seed", "service:count", "service:t",   // the shuffle's starting number; the songs: /api/add, /api/remove, /api/move
    };
    std::set<std::string> known = notByApi;
    for (const ApiSetting& s : apiSettings()) {
        std::istringstream in(s.stored);
        for (std::string k; in >> k;) known.insert(k);
    }
    KaalmTxSettings tx;
    for (int i = 0; i < 8; i++) { tx.serviceBio[i] = "x"; tx.serviceTheme[i] = 1; tx.liveInput[i] = true; tx.npText(i) = "x"; tx.npFile(i) = "x"; }
    Settings app;
    for (auto& s : app.kaalmSlots) s.tracks = {"/a.mp3", "/b.mp3"};
    const std::pair<const char*, std::string> files[] = {{"tx:", tx.text()}, {"app:", app.text()}, {"live:", LiveSettings().text()}};
    int keys = 0;
    for (const auto& [scope, text] : files) {
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);) {
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq);
            if (const size_t dot = k.find('.'); std::string(scope) == "app:" && dot != std::string::npos) {   // kaalma.name, slota.name
                if (k.rfind("slot", 0) == 0) continue;   // the first version's two lists
                k = "service:" + k.substr(dot + 1);
            } else k = scope + k;
            while (!k.empty() && std::isdigit((unsigned char)k.back())) k.pop_back();   // serviceBio3, t0
            keys++;
            CHECK(known.count(k), "'%s' is saved by the program but the API has no setting for it: add it to api_settings.cpp and api_run.cpp", k.c_str());
        }
    }
    CHECK(keys > 60, "%d keys", keys);
}

static std::string contents(const std::string& path) { std::ifstream f(path); std::ostringstream b; b << f.rdbuf(); return b.str(); }
static void writeBmp(const std::string& path) {   // 8 x 8, 24 bit
    std::ofstream f(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    f << "BM"; u32(54 + 192); u32(0); u32(54); u32(40); u32(8); u32(8); u32(1 | 24u << 16); u32(0); u32(192); u32(0); u32(0); u32(0); u32(0);
    for (int i = 0; i < 192; i++) f.put((char)i);
}
// The pictures and "Live input" are there again after the program was closed: main() wrote the files of the run before.
static void keptFromLastTime(const std::string& dir, const std::string& music) {
    const std::string s = ask("/api/state");
    CHECK(has(s, "\"pictures\":[\"one.bmp\"]") && has(s, "\"for\":2"), "%s", s.c_str());
    std::string two = ask("/api/settings?service=2");
    CHECK(has(two, "\"value\":\"live\""), "service 2 forgot its live input: %s", two.c_str());
    CHECK(contents(dir + "/pictures.txt").find("gone.bmp") != std::string::npos, "a picture whose disk is away was struck from the file");
    CHECK(is(ask("/api/picture?add=two.bmp"), 200) && has(contents(dir + "/pictures.txt"), "pic=" + music + "/two.bmp"), "a new picture is not kept");
    CHECK(is(ask("/api/service?service=3&source=live"), 200) && has(contents(dir + "/kaalm_tx.txt"), "liveInput3=1"), "the live input is not kept");
    CHECK(is(ask("/api/service?service=3&source=songs"), 200) && is(ask("/api/service?service=2&source=songs"), 200) && !has(contents(dir + "/kaalm_tx.txt"), "liveInput"), "songs again");
    CHECK(is(ask("/api/set?picturesize=9&bitrate=999"), 409) || is(ask("/api/set?picturesize=9&bitrate=999"), 400), "no such bit rate");
    CHECK(has(contents(dir + "/pictures.txt"), "target=5000"), "one wrong value, but the picture size was changed");
    CHECK(is(ask("/api/picture?remove=1"), 200) && is(ask("/api/picture?remove=1"), 200) && !has(contents(dir + "/pictures.txt"), "two.bmp"), "a removed picture comes back");
}

// Sets every setting to several values and reads each back, from the answer and from /api/settings.
static void everySettingReadsBack() {
    const std::map<std::string, std::vector<std::string>> special = {
        {"position", {"25.2048, 55.2708", ""}}, {"schedule", {"07:00 Morning\n19:30 Evening"}}, {"sendfile", {"info.txt", ""}}, {"nowplayingfile", {"info.txt", ""}}, {"tvfile", {"info.txt", ""}}, {"kavlfile", {"info.txt", ""}}, {"kahyfile", {"info.txt", ""}}, {"bitrate", {"8", "32", "16"}},
        {"profile", {"19"}}, {"wavfile", {"out.wav"}}, {"skip", {"same", "off"}}, {"url", {"http://127.0.0.1:1/x", ""}}, {"source", {"data", "songs"}}, {"microphone", {"0"}}, {"device", {""}},
        {"songinfo", {"computer", "songs"}}, {"output", {"simtx"}}, {"dataport", {"6000"}}, {"myposition", {"1.5, 2.5", ""}}, {"stations", {"2", "1"}}, {"host", {"127.0.0.1"}}, {"protection", {"strong", "weak"}},
        {"backupsound", {"1", "0"}}, {"service", {"2", "1"}},
        {"righost", {"192.168.1.5", "localhost"}}, {"rigpresets", {"40 m,7100000", "20 m,14200000;80 m,3700000"}}};
    int n = 0;
    for (const ApiSetting& t : apiSettings()) {
        const std::string name = t.name;
        if (t.scope == ApiScope::App && (name == "apiport" || name == "password")) continue;   // below
        const char* route = t.scope == ApiScope::Station ? "/api/set" : t.scope == ApiScope::Service ? "/api/service" : t.scope == ApiScope::Live ? "/api/live" : t.scope == ApiScope::Listen ? "/api/listen/set" : "/api/app/set";
        std::vector<std::string> values;
        if (const auto it = special.find(name); it != special.end()) values = it->second;
        else if (t.type == ApiType::OnOff) values = {"1", "0"};
        else if (t.type == ApiType::Choice) for (const std::string& c : apiChoiceList(t.choices)) values.insert(values.begin(), c);
        else if (name == "level") values = {"0.05", "1", "0.8"};
        else if (t.type == ApiType::Text) values = {std::string("a \"b\" & c").substr(0, (size_t)t.hi), "", "Zz"};
        else values = {std::to_string((int)std::ceil(t.lo)), std::to_string((int)t.hi), std::to_string((int)std::ceil(t.lo + (t.hi - t.lo) / 2))};
        if (t.scope == ApiScope::Service && name == "bitrate") continue;   // in commands(): it needs two services
        for (const std::string& v : values) {
            const std::string r = ask(std::string(route) + "?" + name + "=" + encode(v));
#ifndef __APPLE__
            if (name == "kavlsource" && v == "camera") {   // the camera is sent on macOS only: elsewhere the choice is refused with the reason
                CHECK(is(r, 409), "kavlsource = camera off macOS: %s", r.c_str());
                continue;
            }
#endif
            std::string quoted = v;
            for (size_t at = 0; (at = quoted.find_first_of("\"\n", at)) != std::string::npos; at += 2) quoted.replace(at, 1, quoted[at] == '"' ? "\\\"" : "\\n");
            CHECK(is(r, 200) && has(r, "\"" + name + "\":\"" + quoted + "\""), "%s %s = '%s': %s", route, name.c_str(), v.c_str(), r.c_str());
            const std::string all = ask("/api/settings");
            CHECK(has(all.substr(std::min(all.size(), all.find(std::string("\"") + apiScopeName(t.scope) + "\":["))), "{\"name\":\"" + name + "\""), "%s is not in /api/settings", name.c_str());
            CHECK(has(all, ",\"value\":\"" + quoted + "\""), "%s = '%s' is not in /api/settings", name.c_str(), v.c_str());
            n++;
        }
        if (t.type == ApiType::Whole || t.type == ApiType::Number) CHECK(is(ask(std::string(route) + "?" + name + "=" + std::to_string((long long)t.hi + 1)), 400), "%s takes more than its limit", name.c_str());
        if (t.type == ApiType::OnOff || t.type == ApiType::Choice) CHECK(is(ask(std::string(route) + "?" + name + "=perhaps"), 400), "%s takes anything", name.c_str());
    }
    CHECK(n > 140, "%d values", n);
}

// The radio: its settings go through /api/rig/set, the answer tells the state, and a control that cannot tune says so.
static void radio() {
    std::string r = ask("/api/rig");
    CHECK(is(r, 200) && has(r, "\"connected\":") && has(r, "\"kind\":\"vox\"") && has(r, "\"tuning\":false"), "%s", r.c_str());
    r = ask("/api/rig/set?rigkind=rigctld&righost=127.0.0.1&rigport=1&rigcentre=on");
    CHECK(is(r, 200) && has(r, "\"rigkind\":\"rigctld\"") && has(r, "\"rigcentre\":\"1\""), "%s", r.c_str());
    CHECK(has(ask("/api/rig"), "\"kind\":\"rigctld\"") && has(ask("/api/rig"), "\"centre\":true"), "the rig state follows the settings");
    CHECK(is(ask("/api/rig/set?textsize=100"), 400), "only rig settings");
    CHECK(is(ask("/api/rig/set?frequency=abc"), 400) && is(ask("/api/rig/set?mode=U%20SB"), 400) && is(ask("/api/rig/set"), 400), "bad values");
    CHECK(is(ask("/api/rig/set?frequency=14.2&mode=USB"), 200), "a rigctld radio takes a frequency");
    CHECK(is(ask("/api/rig/set?rigkind=vox"), 200), "vox again");
    r = ask("/api/rig/set?frequency=14.2");
    CHECK(is(r, 409) && has(r, "cannot set the frequency"), "vox cannot tune: %s", r.c_str());
    CHECK(is(ask("/api/rig/tune?on=0"), 200) && is(ask("/api/rig/tune?on=maybe"), 400), "tuning off");
    CHECK(has(ask("/api/rig/set?rigcentre=off"), "\"rigcentre\":\"0\""), "centre off");
}

static void commands(kaaltest::LoopbackSimTx& sim, int simPort, const std::string& music) {
    radio();
    std::string r = ask("/api/start");
    CHECK(is(r, 409) && has(r, "Add some songs to service 1 first"), "%s", r.c_str());
    CHECK(is(ask("/api/next"), 409) && is(ask("/api/send?service=1&text=x"), 409) && is(ask("/api/talk?on=1"), 409) && is(ask("/api/listen/skip"), 409) && is(ask("/api/listen/picture?number=1"), 404), "nothing to do these with");
    // the song list
    r = ask("/api/add?all=1&service=1");
    CHECK(is(r, 200) && has(r, "\"songs\":3"), "%s", r.c_str());
    r = ask("/api/move?song=1&to=3");
    CHECK(is(r, 200) && has(r, "a is song 3"), "%s", r.c_str());
    CHECK(is(ask("/api/move?song=1&to=up"), 409) && is(ask("/api/remove?song=9"), 404) && is(ask("/api/add?file=none.wav"), 404), "impossible moves");
    r = ask("/api/songs");
    CHECK(has(r, "\"number\":1,\"title\":\"b\"") && has(r, "\"number\":3,\"title\":\"a\"") && has(r, "\"found\":true"), "%s", r.c_str());
    // all or nothing
    r = ask("/api/set?weather=Snow&bitrate=7");
    CHECK(is(r, 409) && has(r, "There is no 7 kbit/s") && !has(ask("/api/state"), "Snow"), "%s", r.c_str());
    // the sample rate SimTX needs, for every kind of signal: KAAN-TV 768 kS/s, whatever the link is set to
    CHECK(is(ask("/api/set?kind=kaantv&linkrate=48000&tvprofile=0"), 200), "kaantv");
    r = ask("/api/state");
    CHECK(has(r, "\"neededRateHz\":768000") && has(r, "\"linkRateHz\":48000"), "%s", r.c_str());
    CHECK(is(ask("/api/set?tvprofile=2"), 200), "kaantv profile 2");   // 117.5 kHz: the signal runs at 128 kS/s
    r = ask("/api/state");
    CHECK(has(r, "\"neededRateHz\":192000") && has(r, "\"tvprofile\":\"2\""), "%s", r.c_str());
    // KAAN-Voice (2.8): its kind, the microphone setting and Listen mode 16; the hidden place of a build without KAHY-TV never shows
    r = ask("/api/set?kind=kaanvoice&voicemic=on");
    CHECK(is(r, 200) && has(r, "\"kind\":\"kaanvoice\"") && has(r, "\"voicemic\":\"1\""), "%s", r.c_str());
    r = ask("/api/state");
    CHECK(has(r, "\"kind\":\"kaanvoice\"") && has(r, "\"voicemic\":\"1\""), "%s", r.c_str());
    CHECK(is(ask("/api/set?voicemic=off"), 200) && has(ask("/api/state"), "\"voicemic\":\"0\""), "voicemic off");
    r = ask("/api/listen/set?mode=kaanvoice");
    CHECK(is(r, 200) && has(r, "\"mode\":\"kaanvoice\""), "%s", r.c_str());
    CHECK(has(ask("/api/listen"), "\"mode\":\"kaanvoice\""), "listen mode kaanvoice");
    CHECK(is(ask("/api/listen/set?mode=kahy_not_built"), 400) && is(ask("/api/listen/set?mode=~kahy"), 400), "the hidden place takes no value");
    r = ask("/api/settings");
    CHECK(!has(r, "not_built") && !has(r, "~kahy") && has(r, "kaanvoice"), "the settings list shows a hidden place");
    // KAAN-AM stereo (2.8): its kind, Listen mode 17 and the width on each side
    r = ask("/api/set?kind=kaanam&kaanamwidth=16");
    CHECK(is(r, 200) && has(r, "\"kind\":\"kaanam\"") && has(r, "\"kaanamwidth\":\"16\""), "%s", r.c_str());
    CHECK(is(ask("/api/set?kaanamwidth=11"), 400), "a width that does not exist");
    r = ask("/api/listen/set?mode=kaanam&kaanamlisten=16");
    CHECK(is(r, 200) && has(r, "\"mode\":\"kaanam\"") && has(r, "\"kaanamlisten\":\"16\""), "%s", r.c_str());
    CHECK(is(ask("/api/listen/set?mode=auto"), 200), "listen mode auto again");
    CHECK(is(ask("/api/set?kind=kaalm&match=on"), 200), "back to KAAL-M");
    r = ask("/api/listen/set?frequency=99&myposition=nowhere");
    CHECK(is(r, 400) && !has(ask("/api/listen"), "\"frequency\":99"), "%s", r.c_str());
    r = ask("/api/set?country=LTU");
    CHECK(is(r, 200) && has(r, "\"country\":\"LT\"") && has(r, "country was too long"), "%s", r.c_str());
    r = ask("/api/web?service=1&url=" + encode("file:///etc/passwd"));
    CHECK(is(r, 400), "only web addresses: %s", r.c_str());
    // the state shows a change as soon as its answer is there
    for (int i = 0; i < 20; i++) {
        const std::string name = "Name " + std::to_string(i);
        CHECK(is(ask("/api/service?service=1&name=" + encode(name)), 200) && has(ask("/api/state"), "\"name\":\"" + name + "\""), "%s", name.c_str());
    }
    r = ask("/api/service", "{\"service\":1,\"name\":\"From JSON\",\"shuffle\":false}", "application/json");
    CHECK(is(r, 200) && has(r, "From JSON"), "%s", r.c_str());
    // no SimTX: the reason comes back
    CHECK(is(ask("/api/set?host=127.0.0.1&port=1&bitrate=16&stations=1&match=on"), 200), "a wrong port");
    r = ask("/api/service?service=1&bitrate=8");
    CHECK(is(r, 409) && has(r, "only one service"), "%s", r.c_str());
    r = ask("/api/service?service=2&bitrate=8&name=Two");
    CHECK(is(r, 409), "%s", r.c_str());
    CHECK(is(ask("/api/set?stations=2&bitrate=32"), 200), "two services");
    r = ask("/api/service?service=2&bitrate=8");
    CHECK(is(r, 200) && has(r, "\"bitrate\":\"8\""), "%s", r.c_str());
    CHECK(is(ask("/api/widen"), 200) && is(ask("/api/service?service=2&bitrate=0"), 200) && is(ask("/api/set?bitrate=16&stations=1"), 200), "one service again");
    r = ask("/api/testlink");
    CHECK(is(r, 409) && has(r, "not_reached"), "%s", r.c_str());
    r = ask("/api/start");
    CHECK(is(r, 409) && has(r, "start_failed") && has(r, "127.0.0.1"), "%s", r.c_str());
    CHECK(is(ask("/api/stop"), 200), "stop");
    // on air
    CHECK(is(ask("/api/set?port=" + std::to_string(simPort)), 200), "the right port");
    r = ask("/api/start?wait=30");
    CHECK(is(r, 200) && has(r, "\"state\":\"on\""), "%s", r.c_str());
    for (int i = 0; i < 100 && sim.result().samples == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(sim.result().samples > 0, "on air, but nothing arrived at SimTX");
    r = ask("/api/state");
    CHECK(has(r, "\"onAir\":true") && has(r, "\"broadcast\":{\"state\":\"on\"") && has(r, "\"now\":{\"title\":\"b\""), "%s", r.c_str());
    r = ask("/api/play?song=3");
    CHECK(is(r, 200) && has(r, "\"number\":3"), "%s", r.c_str());
    CHECK(has(ask("/api/songs"), "\"number\":3,\"title\":\"a\",\"file\":\"a.wav\",\"found\":true,\"next\":true"), "song 3 is next");
    r = ask("/api/next");
    CHECK(is(r, 200) && has(r, "\"number\":1"), "after the last song the first: %s", r.c_str());
    r = ask("/api/previous");
    CHECK(is(r, 200) && has(r, "\"number\":3"), "%s", r.c_str());
    CHECK(is(ask("/api/play?song=4"), 404) && is(ask("/api/next?service=2"), 409), "no such song, no such service");
    r = ask("/api/set?weather=Rain&stationname=R");
    CHECK(is(r, 200) && !has(r, "restart"), "texts change while on air: %s", r.c_str());
    r = ask("/api/talk?on=1&for=5");
    CHECK(is(r, 409) && has(r, "microphone"), "%s", r.c_str());
    r = ask("/api/stop");
    CHECK(is(r, 200) && has(r, "\"state\":\"off\""), "%s", r.c_str());
    // a WAV file
    r = ask("/api/set?output=wav&wavfile=sent.wav&wavseconds=2");
    CHECK(is(r, 200), "%s", r.c_str());
    r = ask("/api/start");
    CHECK(is(r, 200), "%s", r.c_str());
    for (int i = 0; i < 500 && has(ask("/api/state"), "\"onAir\":true"); i++) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(std::filesystem::exists(music + "/sent.wav"), "no WAV file");
    CHECK(is(ask("/api/set?wavfile=b.wav"), 409), "a song is not written over");
    // the receiver: nobody there
    r = ask("/api/listen/start?host=127.0.0.1&port=1&mute=on");
    CHECK(is(r, 409) && has(r, "not_reached"), "%s", r.c_str());
    r = ask("/api/listen/step?by=-2");
    CHECK(is(r, 200), "%s", r.c_str());
    CHECK(is(ask("/api/listen/stop"), 200) && has(ask("/api/listen"), "\"state\":\"off\""), "off");
    // the old form of the first page
    CHECK(is(ask("/api/do", "action=name&station=0&value=Old+Way"), 200) && has(ask("/api/state"), "Old Way"), "the old form");
    CHECK(is(ask("/api/do", "action=repeat&station=0&value=2"), 200) && has(ask("/api/state"), "\"repeat\":2"), "the old form, repeat");
    // the password and the port: the answer still comes, then only the new ones work
    r = ask("/api/app/set?password=other12345");
    CHECK(is(r, 200) && !has(r, "other12345"), "%s", r.c_str());
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK(is(ask("/api/state"), 401), "the old password still works");
    gKey = "other12345";
    CHECK(is(ask("/api/state"), 200), "the new password does not work");
    CHECK(is(ask("/api/app/set?apiport=" + std::to_string(simPort)), 409), "a port in use");
    CHECK(is(ask("/api/state"), 200), "the API went away");
    CHECK(is(ask("/api/app/update?do=install"), 409), "no update is there");
    r = ask("/api/app/quit");
    CHECK(is(r, 200), "%s", r.c_str());
}

int main() {
    everythingIsCovered();
    const std::filesystem::path base = std::filesystem::temp_directory_path() / ("kaalapp_api_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string music = (base / "music").string();
    std::filesystem::create_directories(music);
#ifdef _WIN32
    _putenv_s("ONAIR_KAAL_CONFIG_DIR", base.string().c_str());
#else
    setenv("ONAIR_KAAL_CONFIG_DIR", base.string().c_str(), 1);
#endif
    writeWav(music + "/a.wav", 300, 30);
    writeWav(music + "/b.wav", 400, 30);
    writeWav(music + "/c.wav", 500, 30);
    std::ofstream(music + "/info.txt") << "hello";
    writeBmp(music + "/one.bmp");
    writeBmp(music + "/two.bmp");
    std::ofstream(base / "pictures.txt") << "target=5000\nfit=crop\nlogo=0\npic=" << music << "/one.bmp\nfor=2\npic=" << music << "/gone.bmp\n";
    std::ofstream(base / "kaalm_tx.txt") << "liveInput2=1\n";
    {   // a port nobody uses
        kaaltest::LoopbackSimTx p;
        kaaltest::SimTxOptions o;
        gPort = p.start(o);
    }
    kaaltest::LoopbackSimTx sim;
    kaaltest::SimTxOptions o;
    o.paced = false;
    const int simPort = sim.start(o);
    ImGui::CreateContext();
    AppState app;
    app.settings.checkUpdates = false;
    app.settings.remoteOn = true;
    app.settings.remotePort = gPort;
    app.settings.remoteKey = gKey;
    app.settings.remoteFolder = music;
    std::atomic<bool> done{false};
    std::thread caller([&] {
        for (int i = 0; i < 3000 && !is(ask("/api/state"), 200); i++)   // the first frame builds the table of signals
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        keptFromLastTime(base.string(), music);
        everySettingReadsBack();
        CHECK(is(ask("/api/kams/send?text=hi"), 409), "KAMS send while off the air");
        CHECK(is(ask("/api/kams/send?text=hi&speed=slow"), 400), "bad speed");
        CHECK(is(ask("/api/kams/messages"), 409) || has(ask("/api/kams/messages"), "messages"), "messages");
        commands(sim, simPort, music);
        done = true;
    });
    while (!done) {
        remoteTick(app);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    caller.join();
    CHECK(app.quit, "quit did not reach the window");
    remoteShutdown();
    closeKaalmTx(app);
    sim.stop();
    ImGui::DestroyContext();
    std::error_code ec;
    std::filesystem::remove_all(base, ec);
    if (fails) return 1;
    printf("test_kaalapp_api: ok\n");
    return 0;
}
