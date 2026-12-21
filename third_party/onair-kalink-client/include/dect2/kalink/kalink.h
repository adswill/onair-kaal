// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KA Link client (docs/KA-LINK.md): external mode apps found by manifest, one TCP link each, their mode lists kept up to date.
// Nothing here blocks the caller: every Link has its own I/O thread, and the app reads snapshots.
// Job 2 (RX channels) hooks in through Link::setControlHandler / setBinaryHandler / sendControl / sendFrame; nothing channel-specific lives here.
#pragma once
#include "dect2/mcp/mcp.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dect2::kalink {

constexpr uint32_t kMaxFrameBytes = 16u * 1024u * 1024u;   // largest value of the length field (kind + channel + payload)
constexpr int kProtocolMajor = 1;
constexpr int kProtocolMinor = 0;
constexpr int kFallbackPort = 7373;

enum Kind : uint8_t { KindControl = 0, KindIq = 1, KindAudio = 2, KindVideo = 3, KindImage = 4, KindData = 5 };

struct Frame {
    uint8_t kind = KindControl;
    uint32_t channel = 0;
    std::vector<uint8_t> payload;
};

// u32 LE length of the rest, u8 kind, u32 LE channel, payload. Empty result when the frame would exceed 16 MiB.
std::vector<uint8_t> encodeFrame(uint8_t kind, uint32_t channel, const uint8_t* payload, size_t n);
std::vector<uint8_t> encodeControl(const mcp::Json& msg, uint32_t channel = 0);

// Incremental decoder for partial reads. A length above 16 MiB (or below the 5 header bytes) is a protocol error: failed() stays true.
class FrameParser {
public:
    void feed(const uint8_t* p, size_t n);
    bool next(Frame& out);              // false: need more bytes, or failed()
    bool failed() const { return failed_; }
private:
    std::vector<uint8_t> buf_;
    size_t pos_ = 0;
    bool failed_ = false;
};

// ---- discovery
struct Manifest {
    std::string appId;      // file name without .json
    std::string app, name, version, token;
    int protoMajor = 0, protoMinor = 0;
    int port = 0;
    long pid = 0;
    bool operator==(const Manifest& o) const { return appId == o.appId && port == o.port && token == o.token && pid == o.pid; }
};
std::string defaultManifestDir();                                                     // the per-OS folder of section 1
bool parseManifest(const std::string& text, Manifest& out, std::string& err);        // never throws
bool pidRunning(long pid);
std::vector<Manifest> scanManifests(const std::string& dir);                          // only files whose pid is running

// ---- what a mode app offers
struct ModeInfo {
    std::string id, name, family, group = "KA modes", help;
    bool rx = false, tx = false;
    double rate = 0, width = 0;
    std::vector<double> rates;
    std::vector<std::string> outputs, txInputs;
    std::vector<mcp::Json> settings;    // generic controls, kept as JSON (key, label, kind, value, choices)
};
std::vector<ModeInfo> parseModes(const mcp::Json& modesArray);

enum class LinkState { Connecting, Ready, Closed, Refused };   // Refused: token, protocol major, or a protocol error: do not retry the same manifest

struct AppSnapshot {
    std::string appId, app, name, version;
    LinkState state = LinkState::Connecting;
    std::string error;                  // plain words, when Closed/Refused
    std::vector<ModeInfo> modes;
    uint64_t modesGeneration = 0;       // bumps whenever the mode list is replaced
};

struct LinkOptions {
    std::string clientVersion = "5.4";
    int pingMs = 2000;                  // spec: every 2 s
    int silentMs = 10000;               // spec: 10 s without anything closes
    int connectMs = 3000;
    int helloMs = 5000;                 // welcome must arrive within this
    size_t maxQueueBytes = 32u << 20;   // outbound queue bound; sends beyond it return false
};

class Link {
public:
    using ControlHandler = std::function<void(const mcp::Json& msg, uint32_t channel)>;   // control messages other than hello/welcome/modes/ping/pong; I/O thread
    using BinaryHandler = std::function<void(const Frame&)>;                              // IQ/audio/video/image/data frames; I/O thread, must not block

    // port == 0 is invalid; token empty = no token (fallback port).
    Link(Manifest m, LinkOptions o = LinkOptions());
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    void start();
    void close();                                   // idempotent; joins the thread
    bool finished() const { return finished_.load(); }
    AppSnapshot snapshot() const;
    const Manifest& manifest() const { return man_; }

    // Never block: they queue (false when the link is not Ready or the queue is full).
    bool sendControl(const mcp::Json& msg, uint32_t channel = 0);
    bool sendFrame(uint8_t kind, uint32_t channel, const uint8_t* payload, size_t n);
    bool set(uint32_t channel, const std::string& key, const mcp::Json& value);   // {"type":"set",...}
    bool show(const std::string& modeId);                                         // {"type":"show",...}

    // Set before start(). Job 2 hooks: opened/credit/dropped/error arrive as control messages with their channel; results as binary frames.
    void setControlHandler(ControlHandler h) { ctl_ = std::move(h); }
    void setBinaryHandler(BinaryHandler h) { bin_ = std::move(h); }

private:
    void run();
    void finish(LinkState st, const std::string& why);
    bool enqueue(std::vector<uint8_t>&& bytes);
    void handleControl(const Frame& f, bool& gotWelcome);

    Manifest man_;
    LinkOptions opt_;
    ControlHandler ctl_;
    BinaryHandler bin_;
    std::thread th_;
    std::atomic<bool> stop_{false}, finished_{false}, ready_{false};
    mutable std::mutex mu_;                          // snap_ and out_
    AppSnapshot snap_;
    std::vector<std::vector<uint8_t>> out_;
    size_t outBytes_ = 0;
    int sock_ = -1;
};

struct HubOptions {
    std::string dir;                    // empty: defaultManifestDir()
    int rescanMs = 3000;
    bool fallback = false;              // also try 127.0.0.1:7373 with no token when nothing else is found (off by default)
    LinkOptions link;
};

class Hub {
public:
    explicit Hub(HubOptions o = HubOptions());
    ~Hub();
    void start();
    void stop();
    void rescanNow();                               // blocking: one scan on the caller's thread (tests, "refresh" button)
    std::vector<AppSnapshot> apps() const;          // Ready links only
    std::shared_ptr<Link> link(const std::string& appId) const;
    // Called (hub thread) after a link is created, before start(): wire job 2's handlers here.
    void setLinkCreatedHandler(std::function<void(Link&)> h) { created_ = std::move(h); }

private:
    struct Entry { Manifest man; std::shared_ptr<Link> link; };
    void loop();
    void scan();

    HubOptions opt_;
    std::function<void(Link&)> created_;
    mutable std::mutex mu_;
    std::map<std::string, Entry> entries_;
    std::mutex scanMu_;
    std::thread th_;
    std::atomic<bool> stop_{false};
    std::mutex cvMu_;
    std::condition_variable cv_;
};

}  // namespace dect2::kalink
