// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KA Link in the real program: a hidden app (settings: "Let OnAir use this app's modes" on) writes its manifest, the reference client lists the modes,
// and the manifest is gone when the app has closed. With the setting off, no manifest is written.
#include "kalink/kalink.h"
#include "net/tcp_client.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <complex>
#include <vector>
#ifndef KAAL_APP_BIN
#error KAAL_APP_BIN
#endif
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)

static void setEnv(const char* k, const std::string& v) {
#ifdef _WIN32
    _putenv_s(k, v.c_str());
#else
    setenv(k, v.c_str(), 1);
#endif
}

// the app's own output, shown when a check fails (it explains a slow or failed start on a CI machine)
// std::system goes through cmd.exe on Windows, which drops the outer quotes of a line that starts with one: the whole line is quoted once more
static int runApp(const std::string& cmd) {
#ifdef _WIN32
    return std::system(("\"" + cmd + "\"").c_str());
#else
    return std::system(cmd.c_str());
#endif
}

static void showLog(const std::string& cfg) {
    std::ifstream f(std::filesystem::path(cfg) / "app.log");
    std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (all.size() > 4000) all = all.substr(all.size() - 4000);
    std::printf("--- app output ---\n%s\n--- end ---\n", all.c_str());
}

// The app closes when asked over its own API (app/quit: the same close as the window's), not when a timer runs out: the test goes on the moment its checks are done.
// --quit-after stays as the limit if the API does not answer.
static void quitApp(int port, const std::string& key) {
    std::string err;
    const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", port, 2000, err);
    if (c == dect2::kBadSock) return;
    const std::string req = "GET /api/app/quit?key=" + key + " HTTP/1.0\r\n\r\n";
    dect2::sockSend(c, req.data(), req.size());
    char b[512];
    if (dect2::sockWait(c, false, 3000) > 0) dect2::sockRecv(c, b, sizeof b);
    dect2::sockClose(c);
}

static void run(const std::string& cfg, const std::string& links, bool on, size_t expectModes, int port) {
    namespace fs = std::filesystem;
    fs::remove_all(cfg); fs::remove_all(links);
    fs::create_directories(cfg); fs::create_directories(links);
    std::ofstream(fs::path(cfg) / "settings.txt") << "updates=0\nkalink=" << (on ? 1 : 0) << "\nremote=1\nremoteport=" << port << "\nremotekey=linkapp\n";
    setEnv("ONAIR_KAAL_CONFIG_DIR", cfg);
    setEnv("ONAIR_KAAL_LINK_DIR", links);
    const std::string cmd6 = "\"" KAAL_APP_BIN "\" --hidden --mute --quit-after 6 > \"" + (std::filesystem::path(cfg) / "app.log").string() + "\" 2>&1";
    std::thread app([cmd6] { runApp(cmd6); });
    size_t found = 0;
    std::vector<kalink::AppManifest> apps;
    for (int i = 0; i < 100; i++) {   // up to 5 s
        apps = kalink::Client::discover(links);
        if (!apps.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (!on && i >= 10) {   // off: no manifest will come; the app is up when its API answers, and the link setting is read before that
            std::string e;
            const dect2::sock_t c = dect2::tcpConnect("127.0.0.1", port, 200, e);
            if (c != dect2::kBadSock) { dect2::sockClose(c); std::this_thread::sleep_for(std::chrono::milliseconds(500)); apps = kalink::Client::discover(links); break; }
        }
    }
    found = apps.size();
    CHECK(found == (on ? 1u : 0u), "%s: %zu manifests", on ? "on" : "off", found);
    if (found != (on ? 1u : 0u)) showLog(cfg);
    if (on && found == 1) {
        kalink::Client cl;
        std::string err;
        CHECK(cl.connect(apps[0], &err), "connect: %s", err.c_str());
        CHECK(cl.welcome()["modes"].size() == expectModes, "modes: %zu", (size_t)cl.welcome()["modes"].size());
        cl.disconnect();
    }
    quitApp(port, "linkapp");
    app.join();
    int left = 0;
    for (auto& e : fs::directory_iterator(links)) { (void)e; left++; }
    CHECK(left == 0, "%d files left after the app closed", left);
    std::error_code ec;
    fs::remove_all(cfg, ec); fs::remove_all(links, ec);
}

// The real app sends: a hidden app with a live-input service (silent under --mute), the reference client opens a transmit channel, IQ arrives, the app's own receiver (a second channel,
// fed with that IQ) finds the station and plays its sound, and closing the channel stops the IQ.
static void transmit(const std::string& cfg, const std::string& links, int port) {
    namespace fs = std::filesystem;
    fs::remove_all(cfg); fs::remove_all(links);
    fs::create_directories(cfg); fs::create_directories(links);
    std::ofstream(fs::path(cfg) / "settings.txt") << "updates=0\nkalink=1\nkaalma.name=LINKTEST\nremote=1\nremoteport=" << port << "\nremotekey=linkapp\n";
    std::ofstream(fs::path(cfg) / "kaalm_tx.txt") << "liveInput1=1\n";
    setEnv("ONAIR_KAAL_CONFIG_DIR", cfg);
    setEnv("ONAIR_KAAL_LINK_DIR", links);
    const std::string cmd40 = "\"" KAAL_APP_BIN "\" --hidden --mute --quit-after 40 > \"" + (std::filesystem::path(cfg) / "app.log").string() + "\" 2>&1";
    std::thread app([cmd40] { runApp(cmd40); });
    std::vector<kalink::AppManifest> apps;
    for (int i = 0; i < 100 && apps.empty(); i++) { apps = kalink::Client::discover(links); std::this_thread::sleep_for(std::chrono::milliseconds(50)); }
    CHECK(apps.size() == 1, "tx: %zu manifests", apps.size());
    if (apps.size() != 1) showLog(cfg);
    kalink::Client cl;
    std::string err;
    if (apps.size() == 1 && cl.connect(apps[0], &err)) {
        const uint32_t rate = 192000;
        std::vector<kalink::cf> iq;
        const int tch = cl.open("kaalm", "tx", rate, kalink::Format::cf32, 100e6, &err);
        CHECK(tch > 0, "open tx: %s", err.c_str());
        if (tch > 0) {
            cl.start(tch);
            std::vector<kalink::cf> blk(9600);
            for (int i = 0; i < 400 && iq.size() < (size_t)rate * 12; i++) {   // 12 s of the real signal
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                const size_t n = cl.read_tx(tch, blk.data(), blk.size());
                iq.insert(iq.end(), blk.begin(), blk.begin() + n);
            }
            CHECK(iq.size() >= (size_t)rate * 12, "tx: only %zu samples from the app", iq.size());
            cl.close_channel(tch);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const uint64_t after = cl.tx_received(tch);
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            CHECK(cl.tx_received(tch) == after, "tx: IQ still arrives after the channel was closed");
            const int rch = cl.open("kaalm", "rx", rate, kalink::Format::cf32, 100e6, &err);
            CHECK(rch > 0, "open rx: %s", err.c_str());
            for (size_t sent = 0; rch > 0 && sent < iq.size(); ) {
                const size_t n = std::min<size_t>({4800, iq.size() - sent, (size_t)cl.rx_credit(rch)});
                if (n == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }
                cl.send_iq(rch, iq.data() + sent, n);
                sent += n;
                std::this_thread::sleep_for(std::chrono::microseconds((long)(n * 1e6 / rate / 3)));   // three times real time (faster, the receiver drops samples)
            }
            kalink::Json st;
            CHECK(cl.wait_json("station", st, 8000, rch), "tx: the app's receiver found no station in the app's own signal");
            CHECK(st["name"].as_str() == "LINKTEST", "tx: station name '%s'", st["name"].as_str().c_str());
            for (int i = 0; i < 100 && cl.frames_received(kalink::KindAudio) == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            CHECK(cl.frames_received(kalink::KindAudio) > 0, "tx: no sound decoded");
            cl.close_channel(rch);
        }
        cl.disconnect();
    }
    quitApp(port, "linkapp");
    app.join();
    std::error_code ec;
    fs::remove_all(cfg, ec); fs::remove_all(links, ec);
}

// Three parts, as three tests that run side by side (each with its own folders and API port): on, off, tx.
int main(int argc, char** argv) {
    const std::string part = argc > 1 ? argv[1] : "all";
    const int port = 20000 + (int)(std::chrono::steady_clock::now().time_since_epoch().count() % 20000);
    const std::string base = (std::filesystem::temp_directory_path() / ("kalink_app_" + std::to_string((long)std::chrono::steady_clock::now().time_since_epoch().count()))).string();
    if (part == "on" || part == "all") run(base + "_cfg_on", base + "_links_on", true, 11, port);
    if (part == "off" || part == "all") run(base + "_cfg_off", base + "_links_off", false, 0, port + 1);
    if (part == "tx" || part == "all") transmit(base + "_cfg_tx", base + "_links_tx", port + 2);
    if (fails) return 1;
    std::printf("ok\n");
    return 0;
}
