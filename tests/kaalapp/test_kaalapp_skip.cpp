// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal early copy: a second source plays the same list ahead of the main one, so that a listener can skip. Here: the play order, the lead,
// the song numbers and the place of the songs in the packets. Then the whole way: the real sender's signal, the receiver and Skip. Generated tones,
// no sound device, no network. With a KAVA library without the new sound only the play order and the refusals are checked.
#include "cover_art.h"
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "picture_prep.h"
#include "playlist_source.h"
#include "settings.h"
#include "sound_reserve.h"
#include "dect2/audio/audioout.h"
#include "dect2/kaalm/music4.h"
#include "dect2/kaalm/receiver.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <unistd.h>

static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

namespace fs = std::filesystem;
using namespace kaalapp;

constexpr int kRate = 8000, kPacket = 10880, kBlock = 12 * 2 * kPacket;   // 1.36 s a packet; a block is a segment of 12 superframes

static void tone(const std::string& path, double hz, int frames) {
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto w16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    const uint32_t bytes = (uint32_t)frames * 4;
    f.write("RIFF", 4); w32(36 + bytes); f.write("WAVEfmt ", 8); w32(16); w16(1); w16(2); w32(kRate); w32(kRate * 4); w16(4); w16(16);
    f.write("data", 4); w32(bytes);
    for (int i = 0; i < frames; i++) { const uint16_t v = (uint16_t)(int16_t)std::lround(8000 * std::cos(2 * M_PI * hz * i / kRate)); w16(v); w16(v); }
}

struct Pair {
    PlaylistSource main, early;
    std::vector<float> m, e;   // everything pulled
    explicit Pair(const SlotConfig& c) : main(c, kRate), early(c, kRate) { early.runAheadOf(&main); main.alignTo(&early, kPacket); }
    void blocks(int n) {
        for (; n > 0; n--) {
            for (auto [src, out] : {std::pair{&main, &m}, std::pair{&early, &e}}) {
                out->resize(out->size() + 2 * kBlock);
                src->pull(out->data() + out->size() - 2 * kBlock, kBlock);
            }
        }
    }
    std::map<int64_t, double> leads() const {   // seconds, of every song both have played under one number
        std::map<int64_t, double> l;
        for (const auto& a : main.starts()) for (const auto& b : early.starts()) if (a.number == b.number && a.path == b.path) l[a.number] = (a.frame - b.frame) / kRate;
        return l;
    }
    bool samePcm(int64_t number, double seconds) const {   // the song sounds the same in both, from its first frame
        for (const auto& a : main.starts()) for (const auto& b : early.starts()) {
            if (a.number != number || b.number != number) continue;
            const size_t n = (size_t)(seconds * kRate) * 2, x = (size_t)a.frame * 2, y = (size_t)b.frame * 2;
            return x + n <= m.size() && y + n <= e.size() && std::equal(m.begin() + (long)x, m.begin() + (long)(x + n), e.begin() + (long)y);
        }
        return false;
    }
};

// ---- the whole way ------------------------------------------------------------------------------------------------------------------
namespace km = dect2::kaalm;
constexpr int kFs = 48000;
constexpr double kMark = 1.0, kHole = 0.5;   // every song: a second of its tone, half a second of silence, the tone
double toneOf(int song) { return 300 + 130.0 * song; }   // song 1 ..

static void song(const std::string& path, int n, double seconds) {
    std::ofstream f(path, std::ios::binary);
    auto w32 = [&](uint32_t v) { f.write((const char*)&v, 4); };
    auto w16 = [&](uint16_t v) { f.write((const char*)&v, 2); };
    const int frames = (int)std::lround(seconds * kFs);
    f.write("RIFF", 4); w32(36 + (uint32_t)frames * 4); f.write("WAVEfmt ", 8); w32(16); w16(1); w16(2); w32(kFs); w32(kFs * 4); w16(4); w16(16);
    f.write("data", 4); w32((uint32_t)frames * 4);
    std::vector<int16_t> b((size_t)frames * 2);
    for (int i = 0; i < frames; i++) {
        const double t = (double)i / kFs;
        b[(size_t)i * 2] = b[(size_t)i * 2 + 1] = t >= kMark && t < kMark + kHole ? (int16_t)0 : (int16_t)std::lround(9000 * std::sin(2 * M_PI * toneOf(n) * t));
    }
    f.write((const char*)b.data(), (std::streamsize)(b.size() * 2));
}

using Iq = std::vector<dect2::cf32>;
class KeepSink : public dect2::TxSink {   // keeps the signal, as fast as it is made
public:
    explicit KeepSink(Iq* to) : to_(to) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override { to_->insert(to_->end(), x, x + n); return true; }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
private:
    double rate_ = 0;
    Iq* to_;
};

struct Broadcast { Iq iq; km::ProfileId id{}; int rate = 0; double sf = 0; std::shared_ptr<PlaylistSource> main; };
// Service A: the songs, at `kbps`; its early copy at `early`.
static Broadcast send(const SlotConfig& s, int kbps, int early, double seconds) {
    Broadcast b;
    KaalmTxConfig c;
    for (km::ProfileId id : km::profileList(1)) if (km::profileById(id).netKbps == kbps && km::profileById(id).variant == km::SignalVariant::Strong) c.profile = id;
    c.oldSignal = false;
    c.protection = 2;
    b.main = std::make_shared<PlaylistSource>(s);
    b.main->pull(nullptr, 0);   // as the page does
    const auto pl = b.main;
    c.slot[0].source = pl;
    c.slot[0].name = "Tones";
    c.slot[0].earlyKbps = early;
    c.slot[0].guideFn = [pl] { return pl->guideSchedule(8); };
    c.slot[0].nowPlayingFn = [pl] { return nowPlayingFor(pl->status().cur.path, pl->status().cur.title, pl->status().cur.artist); };
    KaalmTxConfig placed = c;
    int of[8];
    std::string err;
    CHECK(kaalmPlaceEarlyCopies(placed, of, err) && err.empty());
    CHECK(early ? of[1] == 0 && of[0] == -1 : of[1] == -1);
    b.main = std::make_shared<PlaylistSource>(s);   // the one above already has an early copy
    b.main->pull(nullptr, 0);
    const auto pm = b.main;
    c.slot[0].source = pm;
    c.slot[0].guideFn = [pm] { return pm->guideSchedule(8); };
    c.slot[0].nowPlayingFn = [pm] { return nowPlayingFor(pm->status().cur.path, pm->status().cur.title, pm->status().cur.artist); };
    c.slot[0].songFn = [pm] { return pm->status().cur.path; };
    c.slot[0].songNumberFn = [pm] { return (int)pm->songNumber(); };
    const km::BroadcastProfile& p = kaalmSignal(placed.profile, false, 2);
    b.id = placed.profile;
    b.rate = p.sampleRate;
    b.sf = p.superframeSeconds();
    c.seconds = seconds;
    c.sampleRateHz = b.rate;
    c.segmentSuperframes = std::max(1, (int)std::lround(kKaalmLiveSegmentSeconds / b.sf));
    c.sinkFactory = [&b] { return std::make_unique<KeepSink>(&b.iq); };
    KaalmTxController ctl;
    if (!ctl.start(c, err)) { fprintf(stderr, "start: %s\n", err.c_str()); fails++; return b; }
    for (int i = 0; i < 60000 && ctl.running(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(!ctl.running() && ctl.lastError().empty());
    ctl.stop();
    return b;
}

static SlotConfig listOf(const std::vector<std::string>& songs) { SlotConfig s; s.tracks = songs; return s; }

// Which song a piece of sound is: the strongest of the tones; 0: quiet
static int songIn(const std::vector<float>& a, size_t from, size_t frames, int songs = 8) {
    if ((from + frames) * 2 > a.size()) return -1;
    double e = 0, best = 0;
    int n = 0;
    for (size_t i = from; i < from + frames; i++) e += a[2 * i] * a[2 * i];
    if (e / (double)frames < 1e-4) return 0;
    for (int s = 1; s <= songs; s++) {
        double c = 0, q = 0;
        for (size_t i = from; i < from + frames; i++) { const double w = 2 * M_PI * toneOf(s) * (double)i / kFs; c += a[2 * i] * std::cos(w); q += a[2 * i] * std::sin(w); }
        if (c * c + q * q > best) { best = c * c + q * q; n = s; }
    }
    return n;
}
// Seconds from frame `from` to the silence after the first second of a song, -1 none within 2.5 s
static double holeAt(const std::vector<float>& a, size_t from) {
    constexpr size_t w = 240;
    for (size_t i = from + 4 * w; (i + 40 * w) * 2 <= a.size() && i < from + (size_t)(2.5 * kFs); i += w / 4) {
        double m = 0;
        for (size_t k = i; k < i + 40 * w; k++) m = std::max(m, (double)std::fabs(a[2 * k]));   // 0.2 s of quiet
        if (m < 0.03) return (double)(i - from) / kFs;
    }
    return -1;
}

// The core receiver, fed a superframe at a time
struct Listener {
    const Broadcast& b;
    km::KaalmReceiver rx;
    size_t at = 0;
    std::vector<float> heard;
    explicit Listener(const Broadcast& x) : b(x), rx(x.id) {}
    size_t frames() const { return heard.size() / 2; }
    void take() { const auto a = rx.takeAudio(); heard.insert(heard.end(), a.begin(), a.end()); }
    void hear(double seconds, bool signal = true) {
        const size_t end = std::min(b.iq.size(), at + (size_t)(seconds * b.rate));
        const Iq noise(4800, dect2::cf32(0, 0));
        while (at < end) {
            const size_t n = std::min<size_t>(4800, end - at);
            rx.feedBaseband(signal ? b.iq.data() + at : noise.data(), n);
            at += n;
            take();
        }
    }
};

static std::string titleOf(int n) { return "song" + std::to_string(n); }

static void skipping(const Broadcast& b, const char* what) {
    printf("%s\n", what);
    Listener l(b);
    l.hear(3.6);
    CHECK(l.rx.skipState().offered && !l.rx.skipState().ahead && !l.rx.backToLive());
    CHECK(!l.rx.skipState().possible && !l.rx.skip());   // less than 3 s of song 2 have come: refused, nothing changes
    CHECK(l.rx.status().slots.size() == 2 && l.rx.status().slots[0].earlyOf == -1 && l.rx.status().slots[1].earlyOf == 0);
    l.hear(12);
    CHECK(l.rx.skipState().possible && l.rx.skipState().title == titleOf(2) && l.rx.skipState().number == 1);
    CHECK(l.rx.metadata().nowPlaying == titleOf(1));
    CHECK(songIn(l.heard, l.frames() - 9600, 9600) == 1);
    {   // the sound that is on its way is replaced, as much of it as there was, with the old one under the first 40 ms
        constexpr size_t wait = 100000;
        std::vector<float> un(l.heard.end() - 2 * (long)wait, l.heard.end()), old = un;
        CHECK(l.rx.skip(&un) && un.size() == 2 * wait);
        const km::GuideView now = l.rx.guide();   // the next songs are known at once
        CHECK(now.valid && now.counter == 2 && !now.upcoming.empty() && now.upcoming[0].counter == 3 && now.upcoming[0].title == titleOf(3));
        CHECK(std::fabs(un[0] - old[0]) < 0.01f && std::fabs(un[200] - old[200]) < 0.08f);
        l.heard.resize(l.heard.size() - 2 * wait);
        const size_t from = l.frames();
        l.heard.insert(l.heard.end(), un.begin(), un.end());
        l.hear(3);
        const double h = holeAt(l.heard, from);
        printf("  skip: the mark of song 2 after %.3f s (1 s wanted)\n", h);
        CHECK(std::fabs(h - kMark) <= 0.041);
        CHECK(songIn(l.heard, from + 4800, 24000) == 2 && songIn(l.heard, l.frames() - 9600, 9600) == 2);
        CHECK(l.rx.skipState().ahead && l.rx.skipState().number == 2 && l.rx.metadata().nowPlaying == titleOf(2));
        const km::GuideView g = l.rx.guide();
        const double in = (double)(l.frames() - from) / kFs;
        printf("  guide: song %d, %.1f s (%.1f s wanted), %zu to come\n", g.counter, g.elapsedSec, in, g.upcoming.size());
        CHECK(g.valid && g.counter == 2 && std::fabs(g.elapsedSec - in) <= b.sf + 0.05 && g.durationSec == 20);
    }
    CHECK(!l.rx.skip());   // song 3 has not been sent yet
    {   // as early as it can be, just tuned in
        Listener f(b);
        while (f.at < b.iq.size() && !f.rx.skipState().possible) f.hear(0.2);
        CHECK(f.rx.skip());
        const km::GuideView now = f.rx.guide();
        printf("  skip %.1f s after tuning in: %zu to come\n", (double)f.at / b.rate, now.upcoming.size());
        CHECK(now.counter == 2 && !now.upcoming.empty() && now.upcoming[0].counter == 3 && now.upcoming[0].title == titleOf(3));
    }
    const size_t before = l.frames(), fed = l.at;
    while (l.at < b.iq.size() && !l.rx.skipState().possible) l.hear(b.sf);
    CHECK(l.rx.skipState().title == titleOf(3) && l.rx.skipState().number == 2);
    CHECK(std::fabs((double)(l.frames() - before) / kFs - (double)(l.at - fed) / b.rate) <= b.sf + 0.01);   // in real time
    {   // again, with nothing on its way
        const size_t from = l.frames();
        CHECK(l.rx.skip());
        l.hear(4);
        const double h = holeAt(l.heard, from);
        printf("  skip again: the mark of song 3 after %.3f s\n", h);
        CHECK(std::fabs(h - kMark) <= 0.041 && l.rx.skipState().number == 3 && l.rx.metadata().nowPlaying == titleOf(3));
    }
    {   // a song that ends while ahead is followed by the next one, and the title with it
        while (l.at < b.iq.size() && l.rx.skipState().number == 3) l.hear(b.sf);
        l.hear(2 * b.sf);
        const km::GuideView g = l.rx.guide();
        CHECK(g.counter == 4 && !g.upcoming.empty() && g.upcoming[0].counter == 5);
        CHECK(l.rx.skipState().number == 4 && l.rx.metadata().nowPlaying == titleOf(4) && songIn(l.heard, l.frames() - 9600, 9600) == 4);
    }
    {   // back to live, at once and without a hole
        std::vector<float> un(l.heard.end() - 2 * 60000, l.heard.end());
        CHECK(l.rx.backToLive(&un) && un.size() == 2 * 60000 && !l.rx.skipState().ahead && !l.rx.backToLive());
        CHECK(songIn(un, 4800, 48000) == 1);
        const size_t from = l.frames();
        l.hear(4);
        CHECK(l.frames() > from + 2 * kFs);
        for (size_t i = from; i + 4800 < l.frames(); i += 4800) CHECK(songIn(l.heard, i, 4800) == 1);
        CHECK(l.rx.metadata().nowPlaying == titleOf(1) && l.rx.skipState().number == 1 && l.rx.guide().counter == 1);
    }
}

static void trouble(const Broadcast& b) {   // while ahead
    {   // superframes lost here and there: the sound goes on
        Listener l(b);
        l.hear(16);
        CHECK(l.rx.skip());
        const size_t from = l.frames();
        Broadcast bad = b;
        for (size_t i = l.at; i < bad.iq.size(); i += (size_t)(7.3 * b.rate)) std::fill(bad.iq.begin() + (long)i, bad.iq.begin() + (long)std::min(bad.iq.size(), i + (size_t)(0.5 * b.rate)), dect2::cf32(0, 0));
        Listener m(bad);
        m.hear(16);
        CHECK(m.rx.skip());
        m.hear(24);
        size_t quiet = 0, longest = 0;
        for (size_t i = from; i + 4800 < m.frames(); i += 4800) { quiet = songIn(m.heard, i, 4800) == 0 ? quiet + 1 : 0; longest = std::max(longest, quiet); }
        printf("  losses: %.1f s heard of 24, longest silence %.1f s\n", (double)(m.frames() - from) / kFs, 0.1 * (double)longest);
        CHECK(m.rx.skipState().ahead && (double)(m.frames() - from) / kFs > 18 && longest < 30);
        // the signal is gone for long: live again, and Skip comes back later
        m.hear(12 * b.sf + 3, false);
        CHECK(!m.rx.skipState().ahead && !m.rx.skipState().offered && !m.rx.skip());
    }
    {   // another station: nothing of the old one is left
        Listener l(b);
        l.hear(16);
        CHECK(l.rx.skip());
        l.hear(2 * b.sf);
        l.rx.retuned(200000);
        CHECK(!l.rx.skipState().offered && !l.rx.skip() && l.rx.takeAudio().empty());
        l.at = 0;   // the sender began anew
        const size_t from = l.frames();
        l.hear(16);
        CHECK(!l.rx.skipState().ahead && l.rx.skipState().possible && l.frames() > from + 5 * kFs && songIn(l.heard, l.frames() - 9600, 9600) == 1);
        CHECK(l.rx.skip());
        l.rx.selectSlot(1);
        CHECK(!l.rx.skipState().ahead && !l.rx.skipState().offered);
        l.rx.selectSlot(0);
        l.hear(6);
        CHECK(!l.rx.skipState().ahead && songIn(l.heard, l.frames() - 9600, 9600) == 1);
    }
    {   // the early copy alone goes missing: live again after a while
        Listener l(b);
        l.hear(16);
        CHECK(l.rx.skip());
        l.at = 0;   // a sender that starts over without telling
        l.hear(16);
        CHECK(!l.rx.skipState().ahead && songIn(l.heard, l.frames() - 9600, 9600) == 1);
    }
}

static void appReceiver(const Broadcast& b) {
    KaalmRx rx(b.id);
    std::vector<int16_t> tap;
    rx.setSilent(true);
    rx.setAudioTap([&](const int16_t* x, size_t n) { tap.insert(tap.end(), x, x + n); });
    rx.configure(b.rate);
    size_t at = 0;
    const auto feed = [&](double seconds) { for (const size_t end = std::min(b.iq.size(), at + (size_t)(seconds * b.rate)); at < end;) { const size_t n = std::min<size_t>(4800, end - at); rx.feed(b.iq.data() + at, n); at += n; } };
    feed(3.6);
    CHECK(!rx.skip() && !rx.backToLive());
    rx.setPlaySlot(1);   // the early copy is not a station: its station plays
    feed(12.4);
    KaalmRxView v = rx.view();
    CHECK(v.slots == 1 && v.slotInfo.size() == 1 && rx.slotCount() == 1 && rx.slots().size() == 1 && v.selected == 0 && v.slotInfo[0].name == "Tones");
    CHECK(v.skip.offered && v.skip.possible && !v.skip.ahead && v.skip.title == titleOf(2) && v.nowPlaying == titleOf(1));
    const size_t from = tap.size();
    CHECK(rx.skip());
    feed(4);
    v = rx.view();
    CHECK(v.skip.ahead && v.nowPlaying == titleOf(2) && v.guide.counter == 2 && tap.size() > from + kFs);
    std::vector<float> a;
    for (size_t i = from; i < tap.size(); i++) { a.push_back(tap[i] / 32768.f); a.push_back(a.back()); }
    CHECK(songIn(a, 4800, 24000) == 2 && std::fabs(holeAt(a, 0) - kMark) <= 0.041);
    CHECK(rx.backToLive());
    feed(4);
    v = rx.view();
    CHECK(!v.skip.ahead && v.nowPlaying == titleOf(1) && v.guide.counter == 1);
}

// Play once: the early copy's list ends long before the list itself. A listener who is ahead is live again there.
static void playOnce(const Broadcast& b) {   // song 1 of 245 s, song 2 of 20 s
    Listener l(b);
    while (l.at < b.iq.size() && !l.rx.skipState().possible) l.hear(0.2);
    CHECK(l.rx.skip() && l.rx.guide().upcoming.empty());
    const size_t from = l.frames();
    while (l.at < b.iq.size() && l.rx.skipState().ahead) l.hear(0.2);
    CHECK(!l.rx.skipState().ahead && l.rx.skipState().offered);
    CHECK(l.rx.skipState().number == 1 && l.rx.metadata().nowPlaying == titleOf(1) && l.rx.guide().counter == 1);
    l.hear(6);
    size_t two = 0, quiet = 0, one = 0;   // tenths of a second
    bool order = true;
    for (size_t i = from; i + 4800 <= l.frames(); i += 4800) {
        const int s = songIn(l.heard, i, 4800);
        if (s == 2) { two++; order = order && !one; }
        else if (s == 1) one++;
        else quiet++;
    }
    printf("Play once: %.1f s of song 2, then %.1f s live, %.1f s quiet\n", 0.1 * (double)two, 0.1 * (double)one, 0.1 * (double)quiet);
    CHECK(order && two >= 193 && two <= 197 && quiet >= 4 && quiet <= 7 && one > 40);   // quiet: the hole in song 2
    CHECK(l.rx.skipState().possible && l.rx.skipState().title == titleOf(2));   // song 2 can be heard again
}

// The order and the lead through the sender: 6 shuffled songs of 62 s.
static void shuffled(const Broadcast& b) {
    Listener l(b);
    std::map<int, std::string> early, live;   // the titles by song number
    std::map<int, double> earlyAt, liveAt;    // seconds
    const double groups = km::profileById(b.id).groupsPerSuperframe();
    const auto mark = [&] {
        km::ControlBlock cb;
        if (!l.rx.lastControl(cb, 1) || !(cb.audioChannels & km::kEarlyCopyFlag)) return;
        earlyAt[cb.early.number] = (cb.early.startSf + cb.early.startGroup / groups) * b.sf;
        liveAt[cb.early.liveNumber] = (cb.early.liveStartSf + cb.early.liveStartGroup / groups) * b.sf;
    };
    while (l.at < b.iq.size()) {
        l.hear(b.sf);
        mark();
        const km::SkipState s = l.rx.skipState();
        if (s.possible && !s.title.empty()) early[s.number + 1] = s.title;
        const km::GuideView g = l.rx.guide();
        if (g.valid && s.number == g.counter) live[g.counter] = l.rx.metadata().nowPlaying;
        if (g.valid) for (const auto& e : g.upcoming) early.try_emplace(e.counter, e.title);
    }
    CHECK(earlyAt.begin()->first == 5 && liveAt.rbegin()->first == 5);   // four songs ahead
    const double lead = liveAt[5] - earlyAt[5];
    bool inOrder = true;
    for (int n = 1; n <= 5; n++) inOrder = inOrder && live[n] == titleOf(n);
    printf("shuffled: song 5 is sent %.2f s early; live %s %s %s %s %s\n", lead, live[1].c_str(), live[2].c_str(), live[3].c_str(), live[4].c_str(), live[5].c_str());
    CHECK(lead >= PlaylistSource::kEarlyLeadSec && lead < PlaylistSource::kEarlyLeadSec + 62);
    CHECK(!inOrder);
    CHECK(live.size() >= 5 && early[5] == live[5] && !early[5].empty());
    CHECK(songIn(l.heard, l.frames() - 9600, 9600) == std::atoi(live[5].c_str() + 4));
}

// What a person at the speaker hears, with the output's own queue, and what is recorded.
static void speaker(const Broadcast& b, const fs::path& dir) {
    const auto out = std::make_shared<dect2::AudioOut>();
    out->setStartThreshold(4800);   // as the app does
    std::vector<float> heard;   // without the silence before it starts
    std::string wavPath;
    size_t press[2] = {}, frames = 0;
    {
        KaalmRx rx(b.id);
        rx.setSpeaker(out);
        rx.setRecordDir(dir.string());
        rx.setRecording(true);
        rx.configure(b.rate);
        size_t at = 0;
        const size_t step = (size_t)(b.rate / 10);
        const auto run = [&](double seconds) {
            for (const size_t end = std::min(b.iq.size(), at + (size_t)(seconds * b.rate)); at + step <= end; at += step) {
                rx.feed(b.iq.data() + at, step);
                std::vector<float> x(2 * 4800);
                const int n = out->playInto(x.data(), 4800);
                heard.insert(heard.end(), x.begin(), x.begin() + 2 * n);
            }
        };
        run(18);
        for (int i = 0; i < 30 && out->bufferedFrames() <= 48000; i++) run(0.1);
        CHECK(out->bufferedFrames() > 48000);   // more than a second is waiting
        press[0] = heard.size() / 2;
        CHECK(rx.skip());
        run(7);
        CHECK(rx.view().skip.ahead);
        press[1] = heard.size() / 2;
        CHECK(rx.backToLive());
        run(7);
        CHECK(!rx.view().skip.ahead && out->underruns() == 0);
        wavPath = rx.view().recordPath;
        frames = heard.size() / 2;
    }
    // within a third of a second the other song is there, and no second of it is missing
    const double h = holeAt(heard, press[0] + 12000);
    printf("speaker: the mark of song 2 is heard %.3f s after the click\n", h + 0.25);
    CHECK(std::fabs(h - kMark) <= 0.041);
    CHECK(songIn(heard, press[0] + 2400, 4800) == 1 && songIn(heard, press[0] + 16800, 9600) == 2);
    CHECK(songIn(heard, press[1] + 2400, 4800) == 2 && songIn(heard, press[1] + 16800, 9600) == 1);
    std::ifstream f(wavPath, std::ios::binary);
    f.seekg(0, std::ios::end);
    const size_t bytes = (size_t)f.tellg();
    f.seekg(40);
    uint32_t data = 0;
    f.read((char*)&data, 4);
    std::vector<int16_t> rec(data / 2);
    f.read((char*)rec.data(), (std::streamsize)data);
    CHECK(f && bytes == 44 + (size_t)data && rec.size() >= heard.size() && rec.size() <= heard.size() + 2 * 48000 * 5);   // the rest is still waiting
    // In front of the sound there is the silence that makes the reserve (sound_reserve.h). It is not recorded.
    rec.insert(rec.begin(), 2 * (size_t)(std::lround(SoundReserve::kFirst * kFs) + 33), 0);
    // The output sets the loudness (volume, leveler, boost); the recording has the sound before that. The recording through such an output, in the same steps:
    dect2::AudioOut again;
    again.setStartThreshold(1);
    again.setVolume(0.8f);   // what KaalmRx starts with
    std::vector<float> want(heard.size()), x(2 * 4800);
    for (size_t i = 0; i + x.size() <= std::min(rec.size(), want.size()); i += x.size()) {
        for (size_t k = 0; k < x.size(); k++) x[k] = rec[i + k] / 32767.f;
        CHECK(again.write(x.data(), 4800) == 4800 && again.playInto(want.data() + i, 4800) == 4800);
    }
    CHECK(heard.size() % x.size() == 0);
    size_t other = 0;
    for (size_t i = 0; i < heard.size(); i++) other += std::fabs(want[i] - heard[i]) > 0.001f;
    for (size_t i = 0; other && i < heard.size(); i++) if (std::fabs(want[i] - heard[i]) > 0.001f) { printf("first difference at %.4f s, clicks at %.4f and %.4f s\n", (double)(i / 2) / kFs, (double)press[0] / kFs, (double)press[1] / kFs); break; }
    printf("recording: %zu of %zu values differ from what was heard\n", other, 2 * frames);
    CHECK(frames > 25 * kFs && other == 0);
}

// Covers and words: each song has its own colour and its own line.
static void coverFile(const std::string& song, int n) {
    Bitmap b;
    b.w = b.h = 96;
    b.px.resize((size_t)b.w * b.h * 4);
    for (size_t i = 0; i < b.px.size(); i += 4) { b.px[i] = n == 1 ? 200 : 20; b.px[i + 1] = n == 2 ? 200 : 20; b.px[i + 2] = n == 3 ? 200 : 20; b.px[i + 3] = 255; }
    const auto jpeg = preparePicture(b, FitMode::Letterbox, 4000).jpeg;
    const std::string base = song.substr(0, song.size() - 4);
    std::ofstream(base + ".jpg", std::ios::binary).write((const char*)jpeg.data(), (std::streamsize)jpeg.size());
    std::ofstream(base + ".lrc") << "[00:01.00]words of " << titleOf(n) << "\n";
}
static int coverOf(const KaalmRxView& v) {   // the song whose cover is shown, 0 none, -1 more than one
    int n = 0;
    for (const KaalmPicture& p : v.pictures) {
        if ((p.id & kLyricsIdBits) != kCoverIdBit || p.owner != 1) continue;
        Bitmap b;
        std::string err;
        if (n || !decodeImage(p.jpeg.data(), p.jpeg.size(), b, err)) return -1;
        const uint8_t* c = &b.px[((size_t)(b.h / 2) * (size_t)b.w + (size_t)(b.w / 2)) * 4];
        n = c[0] > 120 ? 1 : c[1] > 120 ? 2 : c[2] > 120 ? 3 : -1;
    }
    return n;
}
static void covers(const Broadcast& b) {
    KaalmRx rx(b.id);
    rx.setSilent(true);
    rx.configure(b.rate);
    size_t at = 0;
    const auto feed = [&](double seconds) { for (const size_t end = std::min(b.iq.size(), at + (size_t)(seconds * b.rate)); at < end;) { const size_t n = std::min<size_t>(4800, end - at); rx.feed(b.iq.data() + at, n); at += n; } };
    const auto shows = [&](int n) {
        const KaalmRxView v = rx.view();
        const bool words = v.lyrics[0].song == n && v.lyrics[0].lines.size() == 1 && v.lyrics[0].lines[0].text == "words of " + titleOf(n);
        if (coverOf(v) != n || !words || v.nowPlaying != titleOf(n)) fprintf(stderr, "at %.1f s: song %d wanted, cover %d, words of %d, title %s\n", (double)at / b.rate, n, coverOf(v), v.lyrics[0].song, v.nowPlaying.c_str());
        return coverOf(v) == n && words && v.nowPlaying == titleOf(n);
    };
    feed(35);
    CHECK(shows(1));
    CHECK(rx.skip());
    feed(0.2);
    CHECK(shows(2));
    feed(6);
    CHECK(shows(2));   // what comes for the live song changes nothing
    CHECK(rx.backToLive());
    feed(0.2);
    CHECK(shows(1));
    CHECK(rx.skip());
    while (at < b.iq.size() && rx.view().skip.number != 3) feed(0.5);   // song 3 follows by itself
    feed(6);
    CHECK(rx.view().skip.ahead && shows(3));
    CHECK(rx.backToLive());
    feed(6);
    CHECK(shows(1));
}

// The option off: the signal of a sender that does not know it, value for value.
static void sameWhenOff(const std::vector<std::string>& songs) {
    const auto broadcast = [&](KaalmTxController& ctl, Iq& iq, bool named) {
        KaalmTxConfig c;
        for (km::ProfileId id : km::profileList(2)) if (km::profileById(id).netKbps == 8 && km::profileById(id).variant == km::SignalVariant::Strong) c.profile = id;
        c.oldSignal = false;
        c.protection = 2;
        c.slotB = true;
        for (int i = 0; i < 2; i++) {
            const auto pl = std::make_shared<PlaylistSource>(listOf(songs));
            pl->pull(nullptr, 0);
            c.slot[i].source = pl;
            c.slot[i].name = i ? "Two" : "One";
            c.slot[i].guideFn = [pl] { return pl->guideSchedule(0); };   // without what the reader thread finds at its own time
            if (named) c.slot[i].earlyKbps = 0;
        }
        c.seconds = 8;
        c.sampleRateHz = kaalmSignal(c.profile, false, 2).sampleRate;
        c.segmentSuperframes = 1;
        c.sinkFactory = [&iq] { return std::make_unique<KeepSink>(&iq); };
        std::string err;
        return ctl.start(c, err) && err.empty();
    };
    bool same = false;
    for (int tries = 0; tries < 5 && !same; tries++) {   // the signal says the time: both must begin in the same second
        while (std::chrono::system_clock::now().time_since_epoch() % std::chrono::seconds(1) > std::chrono::milliseconds(50)) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        Iq absent, off;
        KaalmTxController a, o;
        CHECK(broadcast(a, absent, false) && broadcast(o, off, true));
        for (int i = 0; i < 12000 && (a.running() || o.running()); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!absent.empty() && absent.size() == off.size());
        same = !absent.empty() && absent == off;
    }
    printf("off: %s\n", same ? "the same signal" : "ANOTHER SIGNAL");
    CHECK(same);
}

static void refusals(const std::vector<std::string>& songs) {
    SlotConfig s;
    s.tracks = songs;
    KaalmTxConfig ok;
    for (km::ProfileId id : km::profileList(1)) if (km::profileById(id).netKbps == 16 && km::profileById(id).variant == km::SignalVariant::Strong) ok.profile = id;
    ok.oldSignal = false;
    ok.protection = 2;
    ok.slot[0].source = std::make_shared<PlaylistSource>(s);
    ok.slot[0].earlyKbps = 8;
    const auto why = [](KaalmTxConfig c) { KaalmTxController ctl; std::string e; const bool on = ctl.start(c, e); ctl.stop(); CHECK(!on); return e; };
    const auto has = [](const std::string& t, const char* w) { if (t.find(w) == std::string::npos) fprintf(stderr, "reason: %s\n", t.c_str()); return t.find(w) != std::string::npos; };
    KaalmTxConfig c = ok;
    if (!km::kHasMusic4) { CHECK(has(why(c), "no new KAVA sound")); return; }
    CHECK(kaalmEarlyCopyRefusal(ok, 0).empty());
    c.slot[0].mono = true; CHECK(has(why(c), "mono"));
    c = ok; c.slot[0].earlyKbps = 24; CHECK(has(why(c), "not 24"));
    c = ok; c.slot[0].earlyKbps = 32; CHECK(has(why(c), "does not fit"));
    c = ok; c.mic = ok.slot[0].source; CHECK(has(why(c), "microphone"));
    c = ok; c.oldSignal = true; CHECK(has(why(c), "new signal"));
    struct Live : IAudioSource { size_t read(float*, size_t n) override { return n; } int sampleRate() const override { return kFs; } int channels() const override { return 2; } bool isLive() const override { return true; } };
    c = ok; c.slot[0].source = std::make_shared<Live>(); CHECK(has(why(c), "live input"));
    Settings set;
    set.kaalmSlots[1].earlyKbps = 8;
    set.kaalmSlots[2].earlyKbps = 9;
    const Settings back = Settings::parse(set.text());
    CHECK(back.kaalmSlots[0].earlyKbps == 0 && back.kaalmSlots[1].earlyKbps == 8 && back.kaalmSlots[2].earlyKbps == 0);
}

// "Let listeners skip songs" of the Transmit page: which early copies fit, and what is sent
static void fits() {
    const auto profile = [](int stations, int kbps) {
        for (km::ProfileId id : km::profileList(stations)) if (km::profileById(id).netKbps == kbps && km::profileById(id).variant == km::SignalVariant::Strong) return id;
        CHECK(!"no such signal");
        return km::ProfileId::Layered2x24;
    };
    const auto config = [&](int stations, int kbps) {
        KaalmTxConfig c;
        c.profile = profile(stations, kbps);
        c.oldSignal = false;
        c.protection = 2;
        c.slotB = stations > 1;
        for (int i = 0; i < stations; i++) c.slot[i].source = std::make_shared<PlaylistSource>(SlotConfig());
        return c;
    };
    const auto width = [](km::ProfileId id) { return kaalmSignal(id, false, 2).widthHz(); };
    const auto has = [](const std::string& t, const char* w) { if (t.find(w) == std::string::npos) fprintf(stderr, "reason: %s\n", t.c_str()); return t.find(w) != std::string::npos; };
    const auto rowText = [](const KaalmTxConfig* early) { std::string t; for (const KaalmRow& r : kaalmRowsFor(1, false, 2, 48000, false, early)) t += r.text + r.linkReason + "\n"; for (const KaalmLevelChoice& l : kaalmLevelChoices(km::profileList(1)[0], false, false, early)) t += l.text + "\n"; return t; };
    {   // off: the config and the signal stay as they are, and so do the lists of the page
        for (int n : {1, 2, 8}) {
            KaalmTxConfig c = config(n, 16);
            c.slot[0].kbps = n == 2 ? 8 : 0;
            const KaalmTxConfig was = c;
            const KaalmEarlyFit f = kaalmFitEarlyCopies(c);
            CHECK(f.profile == was.profile && c.profile == was.profile && c.slotB == was.slotB && (int)f.all.size() == n);
            for (int i = 0; i < 8; i++) CHECK(!f.station[i].sent && !c.slot[i].earlyKbps && c.slot[i].kbps == was.slot[i].kbps && c.slot[i].mono == was.slot[i].mono && c.slot[i].source == was.slot[i].source);
        }
        const KaalmTxConfig c = config(1, 16);
        CHECK(rowText(&c) == rowText(nullptr));
    }
    Settings set;
    set.kaalmSlots[0].earlyKbps = kEarlySameKbps;
    set.kaalmSlots[1].earlyKbps = 16;
    const Settings back = Settings::parse(set.text());
    CHECK(back.kaalmSlots[0].earlyKbps == kEarlySameKbps && back.kaalmSlots[1].earlyKbps == 16 && back.kaalmSlots[2].earlyKbps == 0);
    if (!km::kHasMusic4) return;
    {   // the same quality, and the lower rates
        KaalmTxConfig c = config(1, 16);
        c.slot[0].earlyKbps = kEarlySameKbps;
        CHECK(rowText(&c) != rowText(nullptr));
        KaalmEarlyFit f = kaalmFitEarlyCopies(c);
        CHECK(f.station[0].own == 16 && f.station[0].sent == 16 && c.slot[0].earlyKbps == 16 && f.station[0].refusal.empty());
        CHECK((f.station[0].rates == std::vector<int>{16, 8, 4}) && (f.all == std::vector<int>{16, 16}));
        CHECK(kaalmSignal(f.profile, false, 2).slots == 2 && width(f.profile) > width(c.profile));
        {   // the backup sound is for a signal of one service: with an early copy it stays out
            KaalmTxConfig k = config(1, 16);
            k.backupSound = true;
            const double alone = kaalmSignal(k).widthHz();
            k.slot[0].earlyKbps = kEarlySameKbps;
            kaalmFitEarlyCopies(k);
            int at[8];
            std::string why;
            CHECK(kaalmPlaceEarlyCopies(k, at, why) && kaalmSignal(k).slots == 2 && km::backupLevels(k.profile).empty());
            CHECK(kaalmSignal(k).widthHz() == kaalmSignal(f.profile, false, 2).widthHz() && (!kaalmBackupOffered(config(1, 16).profile, false, 2) || alone > width(config(1, 16).profile)));
        }
        int of[8];
        std::string err;
        KaalmTxConfig sent = c;
        CHECK(kaalmPlaceEarlyCopies(sent, of, err) && sent.profile == f.profile);   // what Start makes of it
        c.slot[0].earlyKbps = 8;
        f = kaalmFitEarlyCopies(c);
        CHECK(f.station[0].sent == 8 && c.slot[0].earlyKbps == 8 && (f.all == std::vector<int>{16, 8}));
    }
    {   // the same does not fit beside the others: the next lower one that does
        KaalmTxConfig c = config(2, 24);
        c.slot[0].kbps = 32; c.slot[1].kbps = 16;
        c.slot[0].earlyKbps = kEarlySameKbps;
        const KaalmEarlyFit f = kaalmFitEarlyCopies(c);
        CHECK(f.station[0].own == 32 && f.station[0].sent == 16 && c.slot[0].earlyKbps == 16 && (f.all == std::vector<int>{32, 16, 16}));
    }
    const auto refused = [&](KaalmTxConfig c, const char* why) {   // left out, and the rest goes out as without it
        c.slot[0].earlyKbps = kEarlySameKbps;
        const km::ProfileId was = c.profile;
        const KaalmEarlyFit f = kaalmFitEarlyCopies(c);
        CHECK(has(f.station[0].refusal, why) && f.station[0].rates.empty() && !f.station[0].sent && !c.slot[0].earlyKbps && f.profile == was);
    };
    {   // 72 and 128 kbit/s: the same, and every lower rate; beside a second service too
        KaalmTxConfig c = config(1, 128);
        c.slot[0].earlyKbps = kEarlySameKbps;
        KaalmEarlyFit f = kaalmFitEarlyCopies(c);
        CHECK(f.station[0].sent == 128 && (f.station[0].rates == std::vector<int>{128, 72, 32, 16, 8, 4}) && (f.all == std::vector<int>{128, 128}));
        c = config(2, 72);
        c.slot[1].kbps = 16;
        c.slot[0].earlyKbps = 32;
        f = kaalmFitEarlyCopies(c);
        CHECK(f.station[0].sent == 32 && (f.station[0].rates == std::vector<int>{72, 32, 16, 8, 4}) && (f.all == std::vector<int>{72, 16, 32}) && kaalmSignal(f.profile, false, 2).slots == 3);
        Settings s;
        s.kaalmSlots[0].earlyKbps = 72;
        CHECK(Settings::parse(s.text()).kaalmSlots[0].earlyKbps == 72);
    }
    refused(config(8, 16), "a signal has 8 services at most");
    refused(config(5, 72), "a signal at 72 kbit/s has 5 services at most");   // a lower rate for the early copy would not help
    refused(config(1, 192), "not 192");
    KaalmTxConfig c = config(1, 16);
    struct Live : IAudioSource { size_t read(float*, size_t n) override { return n; } int sampleRate() const override { return kFs; } int channels() const override { return 2; } bool isLive() const override { return true; } };
    c.slot[0].source = std::make_shared<Live>(); refused(c, "live input");
    c = config(1, 16); c.slot[0].mono = true; refused(c, "mono");
    c = config(1, 16); c.oldSignal = true; refused(c, "new signal");
    c = config(1, 16); c.mic = c.slot[0].source; refused(c, "microphone");
}

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";   // one part by its name; nothing: all
    if (only.empty() || only == "fits") fits();
    if (only == "fits") { if (!fails) printf("kaalapp_skip fits: ok\n"); return fails ? 1 : 0; }
    const fs::path dir = fs::temp_directory_path() / ("kaalapp_skip_test_" + std::to_string((long)getpid()));
    fs::create_directories(dir);
    SlotConfig c;
    const int lengths[] = {1003001, 1500007, 1234567, 1100003, 1700001, 1307777};   // 125 to 213 s, no whole packets
    for (int i = 0; i < 6; i++) {
        c.tracks.push_back((dir / ("song" + std::to_string(i) + ".wav")).string());
        tone(c.tracks.back(), 200 + 100 * i, lengths[i]);
    }
    for (bool shuffle : {false, true}) {   // the lead stays the same over the songs, the order is the same
        c.shuffle = shuffle;
        c.seed = 5;
        Pair p(c);
        p.blocks(45);   // 1469 s: more than one round
        const auto l = p.leads();
        CHECK(l.size() >= 5);
        const double lead = l.empty() ? 0 : l.begin()->second;
        CHECK(lead >= PlaylistSource::kEarlyLeadSec && lead < 480);
        for (const auto& [n, s] : l) CHECK(s == lead);
        CHECK(std::fmod(lead * kRate, kPacket) == 0);
        const auto a = p.main.starts(), b = p.early.starts();
        CHECK(b[0].number == 3);   // no song lasts 240 s: two songs ahead
        for (size_t i = 0; i < a.size(); i++) CHECK(a[i].number == (int64_t)i + 1);
        for (size_t i = 0; i < b.size(); i++) CHECK(b[i].number == b[0].number + (int64_t)i);
        for (const auto& [n, s] : l) if (n < 6) CHECK(p.samePcm(n, 120));
        // only one gap: before the first song that was already sent early
        for (size_t i = 1; i < a.size(); i++) {
            const double gap = a[i].frame - a[i - 1].frame - lengths[(size_t)std::stoi(fs::path(a[i - 1].path).stem().string().substr(4))];
            CHECK(a[i].number == b[0].number ? gap >= 0 && gap < kPacket : gap == 0);
        }
        CHECK(p.main.guideSchedule().tracks[0].counter == (uint16_t)a.back().number || p.main.guideSchedule().tracks.size() > 1);
    }
    c.shuffle = false;
    {   // the sender's Next button
        Pair p(c);
        p.blocks(9);   // song 3 (index 2) is early since 0; the main source is in song 2
        CHECK(p.main.songNumber() == 2);
        const size_t at = p.m.size() / 2;
        p.main.skip();
        p.blocks(1);
        CHECK(p.main.songNumber() == 3);   // at once, up to a packet of silence
        const auto s = p.main.starts().back();
        CHECK(s.frame >= (double)at && s.frame < (double)at + kPacket);
        p.blocks(4);
        CHECK(p.samePcm(3, 100));
        CHECK(std::fmod(p.leads()[3] * kRate, kPacket) == 0);
    }
    {   // Next soon after Next uses the lead up: the early source leaves one song out at its next song
        Pair p(c);
        p.blocks(9);
        for (int i = 0; i < 3; i++) { p.main.skip(); p.blocks(1); }
        CHECK(p.main.songNumber() == 5 && p.early.starts().back().number == 5);
        const double left = p.leads()[5];
        CHECK(left > 0 && left < PlaylistSource::kEarlyMinLeadSec);
        p.blocks(40);
        const auto b = p.early.starts();
        bool out = false;
        for (size_t i = 1; i < b.size(); i++) { CHECK(b[i].number - b[i - 1].number <= 2); out = out || b[i].number - b[i - 1].number == 2; }
        CHECK(out);
        const auto l = p.leads();
        CHECK(l.rbegin()->second >= PlaylistSource::kEarlyMinLeadSec && l.rbegin()->second > left);
        const auto a = p.main.starts();   // the main source plays every song
        for (size_t i = 1; i < a.size(); i++) CHECK(a[i].number == a[i - 1].number + 1);
    }
    {   // Previous counts back, and what was sent early stays good
        Pair p(c);
        p.blocks(9);
        const size_t n = p.early.starts().size();
        p.main.previous();
        p.blocks(1);
        CHECK(p.main.songNumber() == 1 && p.main.starts().back().path == c.tracks[0]);
        CHECK(p.early.starts().size() == n);
        p.blocks(11);
        CHECK(p.main.songNumber() == 3 && p.samePcm(3, 5));
    }
    {   // the list is edited: a song the main source will not play under that number is left at once
        Pair p(c);
        p.blocks(2);
        SlotConfig d = c;
        d.tracks.erase(d.tracks.begin() + 2);   // the one being sent early
        p.main.update(d);
        p.blocks(1);
        CHECK(p.early.starts().size() == 2 && p.early.starts().back().path == c.tracks[3] && p.early.starts().back().number == 3);
        d.tracks.push_back(c.tracks[0]);   // an edit further on changes nothing
        p.main.update(d);
        p.blocks(1);
        CHECK(p.early.starts().size() == 2);
    }
    {   // Play once: the early source ends first, quietly; one song over and over works too
        SlotConfig o = c;
        o.repeat = RepeatMode::Once;
        o.tracks.resize(3);
        Pair p(o);
        p.blocks(16);
        CHECK(p.early.starts().size() == 1 && p.main.starts().size() == 3 && p.samePcm(3, 100));
        CHECK(p.main.status().finished && p.early.status().finished);
        SlotConfig one = c;
        one.repeat = RepeatMode::One;
        Pair q(one);
        q.blocks(20);
        CHECK(q.leads().size() >= 2 && q.leads().begin()->second == q.leads().rbegin()->second);
    }
    {
        std::vector<std::string> songs;
        for (int n = 1; n <= 7; n++) {   // one long song: song 2 is sent early from the start, and the others soon after it
            songs.push_back((dir / (titleOf(n) + ".wav")).string());
            song(songs.back(), n, n == 1 ? 245 : 20);
        }
        refusals(songs);
        const auto part = [&](const char* name) { return km::kHasMusic4 && (only.empty() || only == name); };
        if (part("skip")) {
            const Broadcast mixed = send(listOf(songs), 16, 8, 80);
            skipping(mixed, "16 kbit/s, early copy at 8");
            trouble(mixed);
            appReceiver(mixed);
            skipping(send(listOf(songs), 8, 8, 80), "8 kbit/s, early copy at 8");
            skipping(send(listOf(songs), 72, 72, 80), "72 kbit/s, early copy at 72");
            const Broadcast off = send(listOf(songs), 8, 0, 12);   // not asked for: one service, no Skip
            Listener l(off);
            l.hear(12);
            CHECK(l.rx.status().slots.size() == 1 && !l.rx.skipState().offered && !l.rx.skip() && songIn(l.heard, l.frames() - 9600, 9600) == 1);
        }
        if (part("off")) sameWhenOff(songs);
        if (part("once")) {
            SlotConfig s = listOf({songs[0], songs[1]});
            s.repeat = RepeatMode::Once;
            playOnce(send(s, 8, 8, 45));
        }
        if (part("heard")) {
            fs::create_directories(dir / "covers");
            std::vector<std::string> own;
            for (int n = 1; n <= 3; n++) {
                own.push_back((dir / "covers" / (titleOf(n) + ".wav")).string());
                song(own.back(), n, n == 1 ? 245 : 40);
                coverFile(own.back(), n);
            }
            const Broadcast b = send(listOf(own), 16, 8, 100);
            covers(b);   // until 94 s: song 2 is started again at 41 s and lasts 40 s
            speaker(b, dir);
        }
        if (part("shuffle")) {
            fs::create_directories(dir / "long");
            SlotConfig s;
            for (int n = 1; n <= 6; n++) { s.tracks.push_back((dir / "long" / (titleOf(n) + ".wav")).string()); song(s.tracks.back(), n, 62); }
            s.shuffle = true;
            s.seed = 5;
            shuffled(send(s, 8, 8, 300));   // song 5 is live from 249 to 311 s; the guide says so up to half a minute late
        }
    }
    fs::remove_all(dir);
    if (!fails) printf("ok\n");
    return fails ? 1 : 0;
}
