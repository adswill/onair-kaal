// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA Link client against the CC0 reference server (tests/kalink/ref, in-process): discovery by manifest, Ready with the mode list,
// a mode added later, ping both ways, a channel-0 error that must NOT close the link, a wrong token (Refused) and a clean close.
// Channels and IQ are job 2b.
#include "dect2/kalink/kalink.h"
#include "kalink/kalink.h"
#include "../../tests/common/test_util.h"   // KAAL copy: path changed for the vendored folder
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
static long myPid() { return long(GetCurrentProcessId()); }
#else
#include <unistd.h>
static long myPid() { return long(getpid()); }
#endif

namespace dk = dect2::kalink;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using dect2::mcp::Json;

static bool waitFor(const std::function<bool()>& f, int ms) {
    auto t0 = Clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count() < ms) {
        if (f()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return f();
}

static kalink::Json modeDesc(const std::string& id, const std::string& name) {
    kalink::Json j;
    std::string text = "{\"id\":\"" + id + "\",\"name\":\"" + name + "\",\"family\":\"KAAN\",\"rx\":true,\"tx\":false,\"rate\":768000,\"width\":470000,\"outputs\":[\"audio\"]}";
    kalink::Json::parse(text, j);
    return j;
}

static kalink::ServerConfig serverCfg(const std::string& dir, const std::string& id, int pingMs, int idleMs) {
    kalink::ServerConfig c;
    c.app_id = id;
    c.name = "Interop app";
    c.version = "1.0";
    c.manifest_dir = dir;
    c.ping_interval_ms = pingMs;
    c.idle_timeout_ms = idleMs;
    return c;
}

static dk::AppSnapshot snapOf(const std::shared_ptr<dk::Link>& l) { return l ? l->snapshot() : dk::AppSnapshot(); }

int main() {
    fs::path root = fs::temp_directory_path() / ("onair_kalink_interop_" + std::to_string(myPid()));
    fs::remove_all(root);
    std::string dir = (root / "main").string();
    std::string err;

    // ---- discovery, Ready, modes, modes update, channel-0 error, clean close
    {
        kalink::Server srv(serverCfg(dir, "refapp", 200, 5000));
        srv.add_mode(modeDesc("kaantv", "KAAN-TV"), kalink::ModeHandler());
        CHECK(srv.start(&err), "reference server start: %s", err.c_str());

        dk::HubOptions ho;
        ho.dir = dir;
        ho.link.pingMs = 200;
        ho.link.silentMs = 5000;
        std::mutex mu;
        std::vector<Json> controls;
        dk::Hub hub(ho);
        hub.setLinkCreatedHandler([&](dk::Link& l) {
            l.setControlHandler([&](const Json& m, uint32_t) { std::lock_guard<std::mutex> lk(mu); controls.push_back(m); });
        });
        hub.rescanNow();
        CHECK(waitFor([&] { return hub.apps().size() == 1; }, 5000), "the hub finds the reference server and the link reaches Ready");
        auto link = hub.link("refapp");
        CHECK(link != nullptr, "hub.link(refapp)");
        auto s = snapOf(link);
        CHECK(s.state == dk::LinkState::Ready, "state Ready (%d)", int(s.state));
        CHECK(s.name == "Interop app" && s.version == "1.0", "welcome name/version: %s %s", s.name.c_str(), s.version.c_str());
        CHECK(s.modes.size() == 1 && s.modes[0].id == "kaantv" && s.modes[0].rx && s.modes[0].rate == 768000, "welcome modes: %zu", s.modes.size());
        CHECK(waitFor([&] { return srv.clients() == 1; }, 2000), "server sees one client");

        // a mode added while running arrives as a modes message
        uint64_t gen = s.modesGeneration;
        srv.add_mode(modeDesc("second", "Second"), kalink::ModeHandler());
        CHECK(waitFor([&] { return snapOf(link).modes.size() == 2 && snapOf(link).modesGeneration > gen; }, 3000), "modes message replaces the list");

        // channel 0 in an open is a `channel` error on channel 0: the link must stay up and the error reaches the handler
        Json open = Json::object();
        open.setStr("type", "open").setNum("channel", 0).setStr("mode", "kaantv").setStr("dir", "rx");
        CHECK(link->sendControl(open), "open queued");
        CHECK(waitFor([&] {
            std::lock_guard<std::mutex> lk(mu);
            for (auto& m : controls) if (m.strOr("type") == "error" && m.strOr("code") == "channel") return true;
            return false;
        }, 3000), "the channel error is handed to the control handler");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(snapOf(link).state == dk::LinkState::Ready && !link->finished(), "a channel error on channel 0 does not close the link");
        { Json p = Json::object(); p.setStr("type", "show").setStr("mode", "kaantv"); CHECK(link->sendControl(p), "still able to send"); }

        // both sides ping every 200 ms here; the next two blocks pin each direction on its own
        std::this_thread::sleep_for(std::chrono::seconds(1));
        CHECK(snapOf(link).state == dk::LinkState::Ready, "alive after a second of pings");

        // clean close
        link->close();
        CHECK(link->finished() && snapOf(link).state == dk::LinkState::Closed, "close() ends Closed");
        CHECK(waitFor([&] { return srv.clients() == 0; }, 3000), "server sees the client leave");
        hub.stop();
        srv.stop();
    }

    // ---- the client answers the server's ping: the client never pings, the server idle timeout is 1 s
    {
        std::string d = (root / "answer").string();
        kalink::Server srv(serverCfg(d, "answerapp", 200, 1000));
        srv.add_mode(modeDesc("m", "M"), kalink::ModeHandler());
        CHECK(srv.start(&err), "server start: %s", err.c_str());
        auto man = dk::scanManifests(d);
        CHECK(man.size() == 1, "manifest found");
        if (man.size() == 1) {
            dk::LinkOptions lo;
            lo.pingMs = 600000;
            lo.silentMs = 600000;
            dk::Link link(man[0], lo);
            link.start();
            CHECK(waitFor([&] { return link.snapshot().state == dk::LinkState::Ready; }, 5000), "Ready");
            std::this_thread::sleep_for(std::chrono::milliseconds(2500));
            CHECK(link.snapshot().state == dk::LinkState::Ready && !link.finished(), "pong keeps a silent client alive for 2.5 s");
            link.close();
        }
        srv.stop();
    }

    // ---- the server answers the client's ping: the server never pings, the client silence timeout is 1 s
    {
        std::string d = (root / "pong").string();
        kalink::Server srv(serverCfg(d, "pongapp", 600000, 600000));
        srv.add_mode(modeDesc("m", "M"), kalink::ModeHandler());
        CHECK(srv.start(&err), "server start: %s", err.c_str());
        auto man = dk::scanManifests(d);
        CHECK(man.size() == 1, "manifest found");
        if (man.size() == 1) {
            dk::LinkOptions lo;
            lo.pingMs = 200;
            lo.silentMs = 1000;
            dk::Link link(man[0], lo);
            link.start();
            CHECK(waitFor([&] { return link.snapshot().state == dk::LinkState::Ready; }, 5000), "Ready");
            std::this_thread::sleep_for(std::chrono::milliseconds(2500));
            CHECK(link.snapshot().state == dk::LinkState::Ready && !link.finished(), "the server's pong keeps the client alive past its silence timeout");
            link.close();
        }
        srv.stop();
    }

    // ---- wrong token: Refused
    {
        std::string d = (root / "token").string();
        kalink::Server srv(serverCfg(d, "tokenapp", 2000, 10000));
        srv.add_mode(modeDesc("m", "M"), kalink::ModeHandler());
        CHECK(srv.start(&err), "server start: %s", err.c_str());
        auto man = dk::scanManifests(d);
        CHECK(man.size() == 1, "manifest found");
        if (man.size() == 1) {
            dk::Manifest bad = man[0];
            bad.token = "not-the-token";
            dk::Link link(bad);
            link.start();
            CHECK(waitFor([&] { return link.finished(); }, 5000), "the link ends");
            CHECK(link.snapshot().state == dk::LinkState::Refused, "wrong token gives Refused (%d)", int(link.snapshot().state));
            link.close();
        }
        srv.stop();
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    return testSummary("kalink_interop");
}
