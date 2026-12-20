// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "rig_control.h"
#include "net/tcp_client.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace kaalapp {

int rigDefaultPort(RigKind k) { return k == RigKind::Flrig ? 12345 : 4532; }

namespace {

using dect2::sock_t;
using dect2::kBadSock;

// One line (up to the newline, which is dropped) within the socket's receive timeout.
bool readLine(sock_t s, std::string& out) {
    out.clear();
    char c;
    for (int i = 0; i < 512; i++) {
        if (dect2::sockRecv(s, &c, 1) <= 0) return false;
        if (c == '\n') return true;
        if (c != '\r') out += c;
    }
    return false;
}

// ---- rigctld (Hamlib's network daemon): one text line per command, answers are value lines or "RPRT n" ----
class RigctldBackend : public RigBackend {
public:
    explicit RigctldBackend(const RigConfig& c) : c_(c) {}
    ~RigctldBackend() override { disconnect(); }
    bool connect(std::string& err) override {
        disconnect();
        std::string why;
        s_ = dect2::tcpConnect(c_.host, c_.port, c_.timeoutMs, why);
        if (s_ == kBadSock) { err = "rigctld is not running at " + c_.host + ":" + std::to_string(c_.port); return false; }
        dect2::sockRecvTimeout(s_, c_.timeoutMs);
        return true;
    }
    void disconnect() override { if (s_ != kBadSock) { dect2::sockClose(s_); s_ = kBadSock; } }
    bool canTune() const override { return true; }
    bool getFreq(double& hz, std::string& err) override { std::string v; if (!ask("f", 1, v, err)) return false; hz = atof(v.c_str()); return true; }
    bool setFreq(double hz, std::string& err) override { char b[48]; snprintf(b, sizeof b, "F %.0f", hz); std::string v; return ask(b, 0, v, err); }
    bool getMode(std::string& m, std::string& err) override { std::string v; if (!ask("m", 2, v, err)) return false; m = v.substr(0, v.find('\n')); return true; }
    bool setMode(const std::string& m, std::string& err) override { std::string v; return ask("M " + m + " 0", 0, v, err); }
    bool setPtt(bool on, std::string& err) override { std::string v; return ask(on ? "T 1" : "T 0", 0, v, err); }
    bool getSwr(double& v) override { return level("SWR", v); }
    bool getPower(double& v) override { return level("RFPOWER", v); }
    bool setPower(double f, std::string& err) override { char b[48]; snprintf(b, sizeof b, "L RFPOWER %.3f", f); std::string v; return ask(b, 0, v, err); }
    bool getSMeter(double& v) override { return level("STRENGTH", v); }
private:
    bool level(const char* name, double& v) { std::string r, e; if (!ask(std::string("l ") + name, 1, r, e)) return false; v = atof(r.c_str()); return true; }
    // lines: how many value lines to read; 0: the answer is "RPRT 0"
    bool ask(const std::string& cmd, int lines, std::string& out, std::string& err) {
        out.clear();
        if (s_ == kBadSock) { err = "not connected"; return false; }
        const std::string line = cmd + "\n";
        if (!dect2::sockSendAll(s_, line.data(), line.size())) { err = "the connection to rigctld was lost"; disconnect(); return false; }
        std::string l;
        for (int i = 0; i < std::max(1, lines); i++) {
            if (!readLine(s_, l)) { err = "rigctld did not answer"; disconnect(); return false; }
            if (l.rfind("RPRT", 0) == 0) {
                if (atoi(l.c_str() + 4) != 0) { err = "the radio refused: " + cmd; return false; }
                return true;
            }
            out += (i ? "\n" : "") + l;
        }
        return true;
    }
    RigConfig c_;
    sock_t s_ = kBadSock;
};

// ---- flrig: XML-RPC over HTTP on port 12345, one connection per call ----
class FlrigBackend : public RigBackend {
public:
    explicit FlrigBackend(const RigConfig& c) : c_(c) {}
    bool connect(std::string& err) override { std::string v; return call("rig.get_vfo", "", v, err); }
    void disconnect() override {}
    bool canTune() const override { return true; }
    bool getFreq(double& hz, std::string& err) override { std::string v; if (!call("rig.get_vfo", "", v, err)) return false; hz = atof(v.c_str()); return true; }
    bool setFreq(double hz, std::string& err) override { char b[96]; snprintf(b, sizeof b, "<param><value><double>%.1f</double></value></param>", hz); std::string v; return call("rig.set_vfo", b, v, err); }
    bool getMode(std::string& m, std::string& err) override { return call("rig.get_mode", "", m, err); }
    bool setMode(const std::string& m, std::string& err) override { std::string v; return call("rig.set_mode", "<param><value><string>" + m + "</string></value></param>", v, err); }
    bool setPtt(bool on, std::string& err) override { std::string v; return call("rig.set_ptt", on ? "<param><value><i4>1</i4></value></param>" : "<param><value><i4>0</i4></value></param>", v, err); }
    bool getSwr(double& v) override { return num("rig.get_swrmeter", v); }
    bool getPower(double& v) override { if (!num("rig.get_pwrmeter", v)) return false; v /= 100.0; return true; }
    bool setPower(double f, std::string& err) override { char b[96]; snprintf(b, sizeof b, "<param><value><i4>%d</i4></value></param>", (int)(f * 100 + 0.5)); std::string v; return call("rig.set_power", b, v, err); }
    bool getSMeter(double& v) override { return num("rig.get_smeter", v); }
private:
    bool num(const char* m, double& v) { std::string r, e; if (!call(m, "", r, e) || r.empty()) return false; v = atof(r.c_str()); return true; }
    bool call(const std::string& method, const std::string& params, std::string& out, std::string& err) {
        out.clear();
        std::string why;
        sock_t s = dect2::tcpConnect(c_.host, c_.port, c_.timeoutMs, why);
        if (s == kBadSock) { err = "flrig is not running at " + c_.host + ":" + std::to_string(c_.port); return false; }
        dect2::sockRecvTimeout(s, c_.timeoutMs);
        const std::string body = "<?xml version=\"1.0\"?><methodCall><methodName>" + method + "</methodName><params>" + params + "</params></methodCall>";
        const std::string req = "POST /RPC2 HTTP/1.1\r\nHost: " + c_.host + "\r\nContent-Type: text/xml\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
        std::string resp;
        bool ok = dect2::sockSendAll(s, req.data(), req.size());
        char buf[2048];
        while (ok) {
            const long long k = dect2::sockRecv(s, buf, sizeof buf);
            if (k <= 0) break;
            resp.append(buf, (size_t)k);
            if (resp.find("</methodResponse>") != std::string::npos) break;
        }
        dect2::sockClose(s);
        if (resp.find("<methodResponse>") == std::string::npos) { err = "flrig did not answer"; return false; }
        if (resp.find("<fault>") != std::string::npos) { err = "flrig refused: " + method; return false; }
        const size_t v = resp.find("<value>");   // the first value: its text without the type tag
        if (v != std::string::npos) {
            size_t a = v + 7, e = resp.find("</value>", a);
            std::string t = resp.substr(a, e == std::string::npos ? std::string::npos : e - a);
            while (!t.empty() && t[0] == '<') { const size_t g = t.find('>'); if (g == std::string::npos) break; t.erase(0, g + 1); }
            const size_t lt = t.find('<');
            out = t.substr(0, lt);
        }
        return true;
    }
    RigConfig c_;
};

// ---- a serial port's RTS or DTR line as PTT (no CAT) ----
class SerialPttBackend : public RigBackend {
public:
    SerialPttBackend(const RigConfig& c, bool rts) : c_(c), rts_(rts) {}
    ~SerialPttBackend() override { disconnect(); }
    bool connect(std::string& err) override {
        disconnect();
#ifdef _WIN32
        h_ = CreateFileA(("\\\\.\\" + c_.serialPort).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) { err = "the serial port " + c_.serialPort + " cannot be opened"; return false; }
#else
        fd_ = ::open(c_.serialPort.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
        if (fd_ < 0) { err = "the serial port " + c_.serialPort + " cannot be opened"; return false; }
#endif
        return line(false, err);   // the line starts low
    }
    void disconnect() override {
#ifdef _WIN32
        if (h_ != INVALID_HANDLE_VALUE) { EscapeCommFunction(h_, rts_ ? CLRRTS : CLRDTR); CloseHandle(h_); h_ = INVALID_HANDLE_VALUE; }
#else
        if (fd_ >= 0) { std::string e; line(false, e); ::close(fd_); fd_ = -1; }
#endif
    }
    bool setPtt(bool on, std::string& err) override { return line(on, err); }
private:
    bool line(bool on, std::string& err) {
#ifdef _WIN32
        if (h_ == INVALID_HANDLE_VALUE) { err = "the serial port is not open"; return false; }
        if (!EscapeCommFunction(h_, rts_ ? (on ? SETRTS : CLRRTS) : (on ? SETDTR : CLRDTR))) { err = "the serial port refused PTT"; return false; }
#else
        if (fd_ < 0) { err = "the serial port is not open"; return false; }
        int bit = rts_ ? TIOCM_RTS : TIOCM_DTR;
        if (ioctl(fd_, on ? TIOCMBIS : TIOCMBIC, &bit) != 0) { err = "the serial port refused PTT"; return false; }
#endif
        return true;
    }
    RigConfig c_;
    bool rts_;
#ifdef _WIN32
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

// ---- VOX: the radio keys itself from the audio; nothing to control ----
class VoxBackend : public RigBackend {
public:
    bool connect(std::string&) override { return true; }
    void disconnect() override {}
    bool setPtt(bool, std::string&) override { return true; }
};

}  // namespace

std::unique_ptr<RigBackend> makeRigBackend(const RigConfig& c) {
    switch (c.kind) {
        case RigKind::Rigctld: return std::make_unique<RigctldBackend>(c);
        case RigKind::Flrig: return std::make_unique<FlrigBackend>(c);
        case RigKind::SerialRts: return std::make_unique<SerialPttBackend>(c, true);
        case RigKind::SerialDtr: return std::make_unique<SerialPttBackend>(c, false);
        default: return std::make_unique<VoxBackend>();
    }
}

// ---- the service ----

void RigService::start(const RigConfig& c) {
    stop();
    cfg_ = c;
    quit_ = false;
    { std::lock_guard<std::mutex> l(sm_); status_ = RigStatus(); todo_.clear(); }
    { std::lock_guard<std::mutex> l(bm_); be_ = makeRigBackend(c); up_ = false; }
    th_ = std::thread([this] { run(); });
}

void RigService::startIfChanged(const RigConfig& c) {
    if (th_.joinable() && !quit_ && c.kind == cfg_.kind && c.host == cfg_.host && c.port == cfg_.port && c.serialPort == cfg_.serialPort) return;
    start(c);
}

void RigService::stop() {
    quit_ = true;
    cv_.notify_all();
    if (th_.joinable()) th_.join();
    std::lock_guard<std::mutex> l(bm_);
    if (be_) {
        if (ptt_.exchange(false) && up_) { std::string e; be_->setPtt(false, e); }   // never leave the radio keyed
        be_->disconnect();
        be_.reset();
    }
    up_ = false;
}

RigStatus RigService::status() const { std::lock_guard<std::mutex> l(sm_); return status_; }

void RigService::setFreqAsync(double hz) { std::lock_guard<std::mutex> l(sm_); todo_.push_back([hz](RigBackend& b) { std::string e; b.setFreq(hz, e); }); cv_.notify_all(); }
void RigService::setModeAsync(const std::string& m) { std::lock_guard<std::mutex> l(sm_); todo_.push_back([m](RigBackend& b) { std::string e; b.setMode(m, e); }); cv_.notify_all(); }
void RigService::setPowerAsync(double f) { std::lock_guard<std::mutex> l(sm_); todo_.push_back([f](RigBackend& b) { std::string e; b.setPower(f, e); }); cv_.notify_all(); }

bool RigService::ensure(std::string& err) {
    if (!be_) { err = "no rig control"; return false; }
    if (up_) return true;
    if (!be_->connect(err)) return false;
    up_ = true;
    return true;
}

bool RigService::setPtt(bool on, std::string& err) {
    std::lock_guard<std::mutex> l(bm_);
    if (!ensure(err)) return false;
    if (!be_->setPtt(on, err)) {
        if (on) return false;
        // a release that failed is tried again once on a fresh connection: a keyed radio is the worst outcome
        be_->disconnect(); up_ = false;
        std::string e2;
        if (!ensure(e2) || !be_->setPtt(false, e2)) return false;
    }
    ptt_ = on;
    std::lock_guard<std::mutex> s(sm_);
    status_.ptt = on;
    return true;
}

void RigService::run() {
    while (!quit_) {
        std::vector<std::function<void(RigBackend&)>> work;
        { std::lock_guard<std::mutex> l(sm_); work.swap(todo_); }
        RigStatus st;
        {
            std::lock_guard<std::mutex> l(bm_);
            std::string err;
            if (!ensure(err)) {
                st.error = err;
                st.connected = false;
            } else {
                st.connected = true;
                st.canTune = be_->canTune();
                for (auto& w : work) w(*be_);
                if (st.canTune) {
                    std::string e;
                    if (!be_->getFreq(st.freqHz, e) || !be_->getMode(st.mode, e)) { st.connected = false; st.error = e; be_->disconnect(); up_ = false; }
                    else {
                        st.haveSwr = ptt_ && be_->getSwr(st.swr);
                        st.havePower = be_->getPower(st.power);
                        st.haveSMeter = !ptt_ && be_->getSMeter(st.sMeterDb);
                    }
                }
            }
        }
        {
            std::lock_guard<std::mutex> l(sm_);
            st.ptt = ptt_;
            if (!st.connected && !status_.error.empty() && st.error.empty()) st.error = status_.error;
            status_ = st;
        }
        std::unique_lock<std::mutex> l(sm_);
        cv_.wait_for(l, std::chrono::milliseconds(st.connected ? cfg_.pollMs : 1000), [&] { return quit_.load() || !todo_.empty(); });
    }
}

}  // namespace kaalapp
