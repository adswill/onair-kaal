// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// One KA Link connection (docs/KA-LINK.md sections 2, 3, 6, 7): its own I/O thread, non-blocking socket, bounded outbound queue.
#include "dect2/kalink/kalink.h"
#include "../../../../core/src/net/netcompat.h"   // KAAL copy: the vendored tree is not under core/src
#include <chrono>
#include <cstring>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static const sock_t kBad = INVALID_SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
static int pollSock(pollfd* p, int n, int ms) { return WSAPoll(p, ULONG(n), ms); }
static void setNonBlocking(sock_t s) { u_long on = 1; ioctlsocket(s, FIONBIO, &on); }
static bool wouldBlock() { int e = WSAGetLastError(); return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS; }
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static const sock_t kBad = -1;
static void closeSock(sock_t s) { ::close(s); }
static int pollSock(pollfd* p, int n, int ms) { return ::poll(p, nfds_t(n), ms); }
static void setNonBlocking(sock_t s) { fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK); }
static bool wouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR; }
#endif

namespace dect2::kalink {
using Clock = std::chrono::steady_clock;
static int msSince(Clock::time_point t) { return int(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count()); }

Link::Link(Manifest m, LinkOptions o) : man_(std::move(m)), opt_(std::move(o)) {
    snap_.appId = man_.appId;
    snap_.app = man_.app;
    snap_.name = man_.name;
    snap_.version = man_.version;
}

Link::~Link() { close(); }

void Link::start() { th_ = std::thread([this] { run(); }); }

void Link::close() {
    stop_ = true;
    if (th_.joinable()) th_.join();
}

AppSnapshot Link::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return snap_;
}

void Link::finish(LinkState st, const std::string& why) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap_.state = st;
        snap_.error = why;
        out_.clear();
        outBytes_ = 0;
    }
    ready_ = false;
    finished_ = true;
}

bool Link::enqueue(std::vector<uint8_t>&& bytes) {
    if (bytes.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    if (finished_ || outBytes_ + bytes.size() > opt_.maxQueueBytes) return false;
    outBytes_ += bytes.size();
    out_.push_back(std::move(bytes));
    return true;
}

bool Link::sendControl(const mcp::Json& msg, uint32_t channel) { return ready_ && enqueue(encodeControl(msg, channel)); }
bool Link::sendFrame(uint8_t kind, uint32_t channel, const uint8_t* p, size_t n) { return ready_ && enqueue(encodeFrame(kind, channel, p, n)); }

bool Link::set(uint32_t channel, const std::string& key, const mcp::Json& value) {
    mcp::Json m = mcp::Json::object();
    m.setStr("type", "set").setNum("channel", channel).setStr("key", key).set("value", value);
    return sendControl(m);
}

bool Link::show(const std::string& modeId) {
    mcp::Json m = mcp::Json::object();
    m.setStr("type", "show").setStr("mode", modeId);
    return sendControl(m);
}

static mcp::Json helloMsg(const Manifest& man, const std::string& clientVersion) {
    mcp::Json h = mcp::Json::object();
    h.setStr("type", "hello");
    mcp::Json pr = mcp::Json::array();
    pr.push(mcp::Json::number(kProtocolMajor)).push(mcp::Json::number(kProtocolMinor));
    h.set("protocol", pr).setStr("client", "OnAir").setStr("version", clientVersion);
    if (!man.token.empty()) h.setStr("token", man.token);   // fallback port: no token field at all (spec section 9)
    mcp::Json caps = mcp::Json::array();
    for (const char* c : {"rx", "tx", "audio", "video", "video_av1", "image", "data", "map", "table", "status", "log", "signal", "station", "settings", "audio_live", "video_live"})
        caps.push(mcp::Json::string(c));
    h.set("caps", caps);
    return h;
}

void Link::handleControl(const Frame& f, bool& gotWelcome) {
    mcp::Json m;
    std::string err;
    if (!mcp::parseJson(std::string(f.payload.begin(), f.payload.end()), m, err) || !m.isObj()) return;   // unknown or broken control text is ignored
    std::string type = m.strOr("type");
    if (type == "error" && f.channel == 0 && m.numOr("channel", 0) == 0) {
        std::string code = m.strOr("code"), text = m.strOr("text");
        // only token/protocol/hello end the link; every other code (channel, open, ...) is about one open and goes to the handler
        if (code == "token" || code == "protocol" || code == "hello") {
            finish(LinkState::Refused, text.empty() ? "the app refused the link: " + code : text);
            stop_ = true;
            return;
        }
    }
    if (type == "welcome") {
        const mcp::Json* pr = m.get("protocol");
        int major = (pr && pr->isArr() && !pr->arr.empty()) ? int(pr->arr[0].num) : 0;
        if (major != kProtocolMajor) { finish(LinkState::Refused, "the app speaks KA Link protocol " + std::to_string(major) + ", OnAir speaks 1"); stop_ = true; return; }
        std::lock_guard<std::mutex> lk(mu_);
        snap_.app = m.strOr("app", snap_.app);
        snap_.name = m.strOr("name", snap_.name);
        snap_.version = m.strOr("version", snap_.version);
        if (const mcp::Json* md = m.get("modes")) { snap_.modes = parseModes(*md); snap_.modesGeneration++; }
        snap_.state = LinkState::Ready;
        gotWelcome = true;
        ready_ = true;
        return;
    }
    if (!gotWelcome) return;
    if (type == "modes") {
        const mcp::Json* md = m.get("modes");
        if (!md) return;
        std::lock_guard<std::mutex> lk(mu_);
        snap_.modes = parseModes(*md);
        snap_.modesGeneration++;
    } else if (type == "ping") {
        mcp::Json p = mcp::Json::object();
        p.setStr("type", "pong").setNum("t", m.numOr("t", 0));
        enqueue(encodeControl(p));
    } else if (type == "pong") {
        // any frame already counted as sign of life
    } else if (ctl_) {
        ctl_(m, f.channel ? f.channel : uint32_t(m.numOr("channel", 0)));
    }
}

void Link::run() {
#ifdef _WIN32
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    auto done = [&](LinkState st, const std::string& why) {
        if (s != kBad) closeSock(s);
#ifdef _WIN32
        WSACleanup();
#endif
        if (!finished_) finish(st, why);
    };
    if (s == kBad) return done(LinkState::Closed, "no socket");
    setNonBlocking(s);
#ifdef SO_NOSIGPIPE
    { int on = 1; setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&on), sizeof on); }
#endif
    { int on = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on); }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(man_.port));
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);   // only localhost is ever used
    int rc = dect2::netgate::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
    if (rc != 0 && !wouldBlock()) return done(LinkState::Closed, "could not connect to the app");
    if (rc != 0) {
        auto t0 = Clock::now();
        for (;;) {
            if (stop_) return done(LinkState::Closed, "closed");
            pollfd p{s, POLLOUT, 0};
            if (pollSock(&p, 1, 50) > 0) break;
            if (msSince(t0) > opt_.connectMs) return done(LinkState::Closed, "the app did not answer");
        }
        int soerr = 0;
        socklen_t sl = sizeof soerr;
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soerr), &sl);
        if (soerr) return done(LinkState::Closed, "could not connect to the app");
    }

    enqueue(encodeControl(helloMsg(man_, opt_.clientVersion)));
    FrameParser parser;
    std::vector<uint8_t> pend;
    size_t pendOff = 0;
    bool gotWelcome = false;
    auto tStart = Clock::now(), tLastRx = tStart, tLastPing = tStart;
    uint8_t buf[65536];
    while (!stop_ && !finished_) {
        if (pendOff >= pend.size()) {
            pend.clear();
            pendOff = 0;
            std::lock_guard<std::mutex> lk(mu_);
            if (!out_.empty()) { pend = std::move(out_.front()); out_.erase(out_.begin()); outBytes_ -= pend.size(); }
        }
        pollfd p{s, short(POLLIN | (pendOff < pend.size() ? POLLOUT : 0)), 0};
        int pr = pollSock(&p, 1, 20);
        if (pr < 0 && !wouldBlock()) return done(LinkState::Closed, "the connection broke");
        if (pr > 0 && (p.revents & POLLOUT) && pendOff < pend.size()) {
#ifdef MSG_NOSIGNAL
            int fl = MSG_NOSIGNAL;
#else
            int fl = 0;
#endif
            auto n = send(s, reinterpret_cast<const char*>(pend.data() + pendOff), int(pend.size() - pendOff), fl);
            if (n > 0) pendOff += size_t(n);
            else if (n < 0 && !wouldBlock()) return done(LinkState::Closed, "the app closed the connection");
        }
        if (pr > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR))) {
            auto n = recv(s, reinterpret_cast<char*>(buf), int(sizeof buf), 0);
            if (n > 0) {
                tLastRx = Clock::now();
                parser.feed(buf, size_t(n));
                Frame f;
                while (!stop_ && parser.next(f)) {
                    if (f.kind == KindControl) handleControl(f, gotWelcome);
                    else if (gotWelcome && bin_) bin_(f);
                }
                if (parser.failed()) return done(LinkState::Refused, "the app sent a bad or oversized frame (protocol error)");
            } else if (n == 0 || !wouldBlock()) {
                return done(LinkState::Closed, "the app closed the connection");
            }
        }
        if (finished_) break;   // an error message from the app already settled the state
        if (!gotWelcome && msSince(tStart) > opt_.helloMs) return done(LinkState::Closed, "the app did not answer the hello");
        if (gotWelcome && msSince(tLastPing) >= opt_.pingMs) {
            tLastPing = Clock::now();
            mcp::Json pg = mcp::Json::object();
            pg.setStr("type", "ping").setNum("t", double(std::chrono::duration_cast<std::chrono::milliseconds>(tLastPing.time_since_epoch()).count() & 0x7fffffff));
            enqueue(encodeControl(pg));
        }
        if (msSince(tLastRx) > opt_.silentMs) return done(LinkState::Closed, "the app went silent");
    }
    // flush nothing: a closing link just goes away
    done(LinkState::Closed, "closed");
}

}  // namespace dect2::kalink
