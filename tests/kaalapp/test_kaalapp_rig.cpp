// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// The rig control against a fake rigctld and a fake flrig, and the transmit around PTT (lead, tail, release on stop / error / watchdog), and the tune tone.
#include "rig_tx.h"
#include "settings.h"
#include "kaalm_tx_settings.h"
#include "net/tcp_client.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <sstream>
#include <thread>
using namespace kaalapp;
using Clock = std::chrono::steady_clock;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static std::mutex gm;
static std::vector<std::string> gEvents;   // PTT commands and sound events in order
static void ev(const std::string& s) { std::lock_guard<std::mutex> l(gm); gEvents.push_back(s); }
static std::vector<std::string> events() { std::lock_guard<std::mutex> l(gm); return gEvents; }
static size_t count(const std::string& s) { size_t n = 0; for (auto& e : events()) n += e == s; return n; }
static size_t indexOf(const std::string& s, size_t from = 0) { auto e = events(); for (size_t i = from; i < e.size(); i++) if (e[i] == s) return i; return (size_t)-1; }

// A listening socket on a free port; serve() runs per connection.
struct FakeServer {
    dect2::sock_t ls = dect2::kBadSock;
    int port = 0;
    std::atomic<bool> quit{false};
    std::thread th;
    std::vector<std::thread> conns;   // joined in stop(): the clients are gone by then
    std::atomic<double> freq{7074000};
    std::string mode = "USB";
    std::atomic<bool> refusePtt{false};
    std::atomic<int> pttOffDelayMs{0};   // a slow radio: PTT off takes this long to answer
    bool flrig = false;
    void start(bool fl) {
        flrig = fl;
        dect2::netInit();   // Windows: sockets need WSAStartup first
        ls = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = 0;
        ::bind(ls, (sockaddr*)&a, sizeof a); ::listen(ls, 8);
        socklen_t l = sizeof a; ::getsockname(ls, (sockaddr*)&a, &l); port = ntohs(a.sin_port);
        th = std::thread([this] { loop(); });
    }
    void stop() { quit = true; if (ls != dect2::kBadSock) { dect2::sockClose(ls); ls = dect2::kBadSock; } if (th.joinable()) th.join(); for (auto& t : conns) if (t.joinable()) t.join(); conns.clear(); }
    ~FakeServer() { stop(); }
    void loop() {
        while (!quit) {
            fd_set f; FD_ZERO(&f); FD_SET(ls, &f); timeval tv{0, 50000};
            if (select(ls + 1, &f, nullptr, nullptr, &tv) <= 0) continue;
            dect2::sock_t c = ::accept(ls, nullptr, nullptr);
            if (c == dect2::kBadSock) continue;
            if (flrig) { rpc(c); dect2::sockClose(c); }
            else conns.emplace_back([this, c] { ctl(c); });
        }
    }
    static bool line(dect2::sock_t c, std::string& o) { o.clear(); char ch; while (dect2::sockRecv(c, &ch, 1) > 0) { if (ch == '\n') return true; o += ch; } return false; }
    void send(dect2::sock_t c, const std::string& s) { dect2::sockSendAll(c, s.data(), s.size()); }
    void ctl(dect2::sock_t c) {   // rigctld
        std::string l;
        while (!quit && line(c, l)) {
            if (l == "f") send(c, std::to_string((long)freq.load()) + "\n");
            else if (l == "m") send(c, mode + "\n2400\n");
            else if (l.rfind("F ", 0) == 0) { freq = atof(l.c_str() + 2); ev("F " + l.substr(2)); send(c, "RPRT 0\n"); }
            else if (l.rfind("M ", 0) == 0) { mode = l.substr(2, l.find(' ', 2) - 2); ev(l); send(c, "RPRT 0\n"); }
            else if (l.rfind("T ", 0) == 0) { if (l == "T 0" && pttOffDelayMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(pttOffDelayMs.load())); ev("ptt" + l.substr(2)); send(c, refusePtt && l == "T 1" ? "RPRT -1\n" : "RPRT 0\n"); }
            else if (l == "l SWR") send(c, "1.8\n");
            else send(c, "RPRT -11\n");
        }
        dect2::sockClose(c);
    }
    void rpc(dect2::sock_t c) {   // flrig: one POST per connection
        std::string req; char b[1024];
        dect2::sockRecvTimeout(c, 500);
        while (req.find("</methodCall>") == std::string::npos) { long long k = dect2::sockRecv(c, b, sizeof b); if (k <= 0) return; req.append(b, (size_t)k); }
        const size_t a = req.find("<methodName>") + 12, e = req.find("</methodName>");
        const std::string m = req.substr(a, e - a);
        auto par = [&] { size_t p = req.find("<value>"); size_t q = req.find("</value>"); std::string t = req.substr(p + 7, q - p - 7); return t.substr(t.find('>') + 1, t.rfind('<') - t.find('>') - 1); };
        std::string v;
        if (m == "rig.get_vfo") v = "<string>" + std::to_string((long)freq.load()) + "</string>";
        else if (m == "rig.get_mode") v = "<string>" + mode + "</string>";
        else if (m == "rig.set_vfo") { freq = atof(par().c_str()); ev("F " + std::to_string((long)freq.load())); v = "<i4>0</i4>"; }
        else if (m == "rig.set_mode") { mode = par(); ev("M " + mode); v = "<i4>0</i4>"; }
        else if (m == "rig.set_ptt") { ev("ptt" + par()); v = "<i4>0</i4>"; }
        else v = "<string>0</string>";
        const std::string body = "<?xml version=\"1.0\"?><methodResponse><params><param><value>" + v + "</value></param></params></methodResponse>";
        send(c, "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
    }
};

// A sound card stand-in: records what it is given and when.
struct Rec {
    std::mutex m;
    std::vector<float> re;
    size_t zerosFirst = 0, writes = 0;
    bool failNext = false;
    double paceMs = 0;
};
class RecSink : public dect2::TxSink {
public:
    explicit RecSink(std::shared_ptr<Rec> r) : r_(std::move(r)) {}
    bool open(const dect2::TxTune&, std::string&) override { ev("open"); return true; }
    bool write(const dect2::cf32* x, size_t n, std::string& err) override {
        if (r_->failNext) { err = "the sound card stopped playing"; return false; }
        std::lock_guard<std::mutex> l(r_->m);
        bool allZero = true;
        for (size_t i = 0; i < n; i++) { r_->re.push_back(x[i].real()); allZero = allZero && x[i].real() == 0; }
        ev(allZero ? "zeros" : "sound");
        r_->writes++;
        if (r_->paceMs > 0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(r_->paceMs));
        return true;
    }
    void close() override { ev("close"); }
    double sampleRate() const override { return 48000; }
private:
    std::shared_ptr<Rec> r_;
};

static std::shared_ptr<RigService> rigFor(FakeServer& s, RigKind k) {
    RigConfig c; c.kind = k; c.port = s.port; c.timeoutMs = 400; c.pollMs = 20;
    auto r = std::make_shared<RigService>();
    r->start(c);
    for (int i = 0; i < 200 && !r->status().connected; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return r;
}
static std::vector<dect2::cf32> tone(size_t n, float a = 0.5f) { std::vector<dect2::cf32> v(n); for (size_t i = 0; i < n; i++) v[i] = dect2::cf32(a * (float)std::cos(0.2 * (double)i), 0); return v; }
static void clearEvents() { std::lock_guard<std::mutex> l(gm); gEvents.clear(); }

static void freqAndMode(RigKind k) {
    clearEvents();
    FakeServer s; s.start(k == RigKind::Flrig);
    auto r = rigFor(s, k);
    RigStatus st = r->status();
    CHECK(st.connected); CHECK(st.canTune);
    CHECK(std::fabs(st.freqHz - 7074000) < 1); CHECK(st.mode == "USB");
    r->setFreqAsync(14074000); r->setModeAsync("LSB");
    for (int i = 0; i < 100 && (r->status().freqHz != 14074000 || r->status().mode != "LSB"); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(r->status().freqHz == 14074000); CHECK(r->status().mode == "LSB");
    CHECK(s.freq.load() == 14074000);
    std::string err;
    CHECK(r->setPtt(true, err)); CHECK(r->status().ptt);
    CHECK(r->setPtt(false, err)); CHECK(!r->status().ptt);
    CHECK(count("ptt1") == 1 && count("ptt0") == 1 && indexOf("ptt1") < indexOf("ptt0"));
    r->start(RigConfig());   // a restart leaves nothing keyed
}

static void sendSequence() {
    clearEvents();
    FakeServer s; s.start(false);
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    RigTxConfig c; c.leadSec = 0.05; c.tailSec = 0.05; c.watchdogSec = 0;
    auto sink = std::make_unique<RigTxSink>(r, std::make_unique<RecSink>(rec), c);
    std::string err; dect2::TxTune t; t.sampleRate = 48000;
    CHECK(sink->open(t, err));
    CHECK(count("ptt1") == 0);                       // not keyed before there is sound
    auto x = tone(2400);
    CHECK(sink->write(x.data(), x.size(), err));
    CHECK(sink->peak() > 0.4f);
    sink->close();
    auto e = events();
    const size_t p1 = indexOf("ptt1"), snd = indexOf("sound"), p0 = indexOf("ptt0"), cl = indexOf("close");
    CHECK(p1 != (size_t)-1 && snd != (size_t)-1 && p0 != (size_t)-1);
    CHECK(p1 < snd);                                  // keyed first
    CHECK(p0 > snd && p0 < cl);                       // released after the last sound, before the card closes
    CHECK(rec->re.size() == 2400 + 2 * 2400);         // 50 ms lead + sound + 50 ms tail
    bool lead0 = true, tail0 = true;
    for (size_t i = 0; i < 2400; i++) lead0 = lead0 && rec->re[i] == 0;
    for (size_t i = 4800; i < 7200; i++) tail0 = tail0 && rec->re[i] == 0;
    CHECK(lead0 && tail0);
    CHECK(count("ptt0") == 1);
}

static void releaseOnError() {
    clearEvents();
    FakeServer s; s.start(false);
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    RigTxConfig c; c.leadSec = 0; c.tailSec = 0; c.watchdogSec = 0;
    auto sink = std::make_unique<RigTxSink>(r, std::make_unique<RecSink>(rec), c);
    std::string err; dect2::TxTune t;
    sink->open(t, err);
    auto x = tone(480);
    CHECK(sink->write(x.data(), x.size(), err));
    CHECK(count("ptt1") == 1 && count("ptt0") == 0);
    rec->failNext = true;
    CHECK(!sink->write(x.data(), x.size(), err));
    CHECK(count("ptt0") == 1);                        // released at the error, not at close
    CHECK(!r->ptt());
}

static void releaseOnDestroy() {
    clearEvents();
    FakeServer s; s.start(false);
    auto r = rigFor(s, RigKind::Rigctld);
    {
        auto rec = std::make_shared<Rec>();
        RigTxConfig c; c.leadSec = 0; c.tailSec = 0; c.watchdogSec = 0;
        RigTxSink sink(r, std::make_unique<RecSink>(rec), c);
        std::string err; dect2::TxTune t; sink.open(t, err);
        auto x = tone(480); sink.write(x.data(), x.size(), err);
        CHECK(r->ptt());
    }   // dropped without close()
    CHECK(count("ptt0") == 1);
    // the service itself releases on stop (the app closing)
    std::string err;
    CHECK(r->setPtt(true, err));
    r->stop();
    CHECK(count("ptt0") == 2);
}

static void watchdog() {
    clearEvents();
    FakeServer s; s.start(false); s.pttOffDelayMs = 60;   // the write loop runs while the watchdog is still releasing
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    rec->paceMs = 5;
    RigTxConfig c; c.leadSec = 0; c.tailSec = 0; c.watchdogSec = 0.1;
    RigTxSink sink(r, std::make_unique<RecSink>(rec), c);
    std::string err; dect2::TxTune t; sink.open(t, err);
    auto x = tone(240);
    bool failed = false;
    const auto t0 = Clock::now();
    while (Clock::now() - t0 < std::chrono::seconds(1) && !failed) failed = !sink.write(x.data(), x.size(), err);
    CHECK(failed); CHECK(sink.tripped());
    CHECK(count("ptt0") == 1); CHECK(!r->ptt());
    CHECK(std::chrono::duration<double>(Clock::now() - t0).count() < 0.6);
}

static void refusedPtt() {
    clearEvents();
    FakeServer s; s.start(false); s.refusePtt = true;
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    RigTxConfig c; c.leadSec = 0.05; c.watchdogSec = 0;
    RigTxSink sink(r, std::make_unique<RecSink>(rec), c);
    std::string err; dect2::TxTune t; sink.open(t, err);
    auto x = tone(480);
    CHECK(!sink.write(x.data(), x.size(), err));
    CHECK(err.find("could not key") != std::string::npos);
    CHECK(rec->re.empty());                           // nothing went out unkeyed
}

static void tuneTone() {
    clearEvents();
    FakeServer s; s.start(false);
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    RigTxConfig c; c.leadSec = 0.02; c.tailSec = 0.02; c.watchdogSec = 0;
    TuneRunner tr; std::string err;
    CHECK(tr.start(r, [rec] { return std::make_unique<RecSink>(rec); }, c, 1500, 0.25f, 0.5, err));
    tr.join();
    CHECK(tr.result() == "done");
    const size_t lead = 960, body = 24000;
    CHECK(rec->re.size() == lead + body + 960);
    // the tone: zero crossings give the frequency, the peak gives the level
    int cross = 0; float pk = 0;
    for (size_t i = lead + 1; i < lead + body; i++) { cross += (rec->re[i - 1] < 0) != (rec->re[i] < 0); pk = std::max(pk, std::fabs(rec->re[i])); }
    const double hz = cross / 2.0 / 0.5;
    CHECK(std::fabs(hz - 1500) < 10);
    CHECK(std::fabs(pk - 0.25f) < 0.01f);
    CHECK(count("ptt1") == 1 && count("ptt0") == 1);
    // stop ends it early and releases
    clearEvents(); rec->re.clear(); rec->paceMs = 2;
    CHECK(tr.start(r, [rec] { return std::make_unique<RecSink>(rec); }, c, 1000, 0.25f, 30, err));
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    tr.stop(); tr.join();
    CHECK(tr.result() == "stopped"); CHECK(count("ptt0") == 1); CHECK(rec->re.size() < 48000 * 30);
}

static void vox() {
    RigConfig c; c.kind = RigKind::Vox;
    auto r = std::make_shared<RigService>(); r->start(c);
    for (int i = 0; i < 100 && !r->status().connected; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(r->status().connected); CHECK(!r->status().canTune);
    std::string err; CHECK(r->setPtt(true, err)); CHECK(r->setPtt(false, err));
}

static void settingsRoundTrip() {
    Settings s;
    s.rig.kind = 1; s.rig.host = "radio.local"; s.rig.port = 4540; s.rig.leadSec = 0.3; s.rig.tailSec = 0.2; s.rig.watchdogSec = 120; s.rig.level = 0.4f;
    s.rig.tuneHz = 1200; s.rig.tuneLevel = 0.3f; s.rig.tuneSeconds = 5; s.rig.audioDevice = "USB Audio";
    s.rig.presets = {{"40 m", 7.1e6}, {"FT8", 7.074e6}};
    const Settings b = Settings::parse(s.text());
    CHECK(b.rig.kind == 1 && b.rig.host == "radio.local" && b.rig.port == 4540);
    CHECK(b.rig.leadSec == 0.3 && b.rig.tailSec == 0.2 && b.rig.watchdogSec == 120 && b.rig.audioDevice == "USB Audio");
    CHECK(std::fabs(b.rig.level - 0.4f) < 1e-6 && b.rig.tuneHz == 1200 && std::fabs(b.rig.tuneLevel - 0.3f) < 1e-6 && b.rig.tuneSeconds == 5);
    CHECK(b.rig.presets.size() == 2 && b.rig.presets[1].name == "FT8" && b.rig.presets[1].hz == 7.074e6);
    CHECK(b.rig.config().port == 4540 && b.rig.config().kind == RigKind::Rigctld);
    CHECK(Settings().rig.config().port == rigDefaultPort(RigKind::Vox) && !Settings().rig.presets.empty());   // defaults when absent
    Settings bad = Settings::parse("rigkind=99\nriglevel=7\nriglead=-3\nrigtonehz=nan\nrigwatchdog=1e9\n");
    CHECK(bad.rig.kind == 4 && bad.rig.level == 1.f && bad.rig.leadSec == 0 && bad.rig.watchdogSec == 7200 && bad.rig.tuneHz == 1500);
    KaalmTxSettings k; k.toRig = true;
    CHECK(KaalmTxSettings::parse(k.text()).toRig);
    CHECK(!KaalmTxSettings::parse(KaalmTxSettings().text()).toRig);
    CHECK(rigWidthMessage(2700).empty() && !rigWidthMessage(3400).empty());   // a warning, never a refusal
}

static size_t crossings(const std::vector<float>& v, size_t from) { size_t c = 0; for (size_t i = from + 1; i < v.size(); i++) c += (v[i - 1] < 0) != (v[i] < 0); return c; }

// A signal centred on 0 Hz (KAAL-M): its lower half would fold onto the upper half in the real part. Moved up first, a tone at -3000 Hz comes out at +2000 Hz.
static void shiftIntoAudio() {
    clearEvents();
    FakeServer s; s.start(false);
    auto r = rigFor(s, RigKind::Rigctld);
    auto rec = std::make_shared<Rec>();
    RigTxConfig c; c.leadSec = 0; c.tailSec = 0; c.watchdogSec = 0; c.shiftHz = 5000;
    auto sink = std::make_unique<RigTxSink>(r, std::make_unique<RecSink>(rec), c);
    std::string err; dect2::TxTune t; t.sampleRate = 48000;
    CHECK(sink->open(t, err));
    std::vector<dect2::cf32> x(48000);
    for (size_t i = 0; i < x.size(); i++) { const double p = -2 * M_PI * 3000.0 * (double)i / 48000.0; x[i] = dect2::cf32((float)std::cos(p), (float)std::sin(p)); }
    for (size_t o = 0; o < x.size(); o += 4800) CHECK(sink->write(x.data() + o, 4800, err));   // blocks: the phase carries on
    sink->close();
    CHECK(rec->re.size() == 48000);
    const size_t cr = crossings(rec->re, 0);
    CHECK(cr > 3900 && cr < 4100);   // 2000 Hz: 4000 crossings a second (folded, it would be 6000 or a constant)
    const RigSendPlan a = rigSendPlan(true, 2400), b = rigSendPlan(false, 10000), w = rigSendPlan(false, 40000);
    CHECK(a.shiftHz == 0 && a.rateHz == 48000);
    CHECK(b.shiftHz > 5000 && b.shiftHz < 5500 && b.rateHz == 48000);
    CHECK(w.shiftHz > 20000 && w.rateHz == 96000);
}

int main() {
    auto run = [](const char* n, auto f) { if (getenv("RIG_TEST_VERBOSE")) fprintf(stderr, "%s\n", n); f(); };
    run("freq rigctld", [] { freqAndMode(RigKind::Rigctld); });
    run("freq flrig", [] { freqAndMode(RigKind::Flrig); });
    run("send", sendSequence);
    run("error", releaseOnError);
    run("destroy", releaseOnDestroy);
    run("watchdog", watchdog);
    run("refused", refusedPtt);
    run("tune", tuneTone);
    run("vox", vox);
    run("settings", settingsRoundTrip);
    run("shift", shiftIntoAudio);
    printf(fails ? "FAILED (%d)\n" : "ok\n", fails);
    return fails ? 1 : 0;
}
