// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the automatic receiver (AutoReceiver, what the Receive tab runs) on 16 kbit/s strong with the backup sound (KAAL-M2), 250 kHz of IQ from the app's sender.
//  G1 off centre by 37 Hz and by 2 kHz: found, the right name, full sound that stays; the time to the first sound beside that of the same signal without the backup
//  G2 beside a 16 kbit/s strong station, 1 kHz between their edges: each plays its own song when tuned to, and after a retune from one to the other
//  G3 12 dB C/N in its own width: the backup, "Backup sound"; below what the backup needs: what it needs
//  G4 the sender changes between the two signals on the same frequency: followed without help, both ways
// A gate's name as argument runs that one only.
#include "shard.h"
#include "auto_rx.h"
#include "dect2/kaalm/m2_kava.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace kaalapp;
using namespace dect2::kaalm;
using dect2::cf32;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

namespace {
constexpr double kRate = 250000;
constexpr size_t kChunk = 16384;
constexpr double kFrame = 1.36;
const ProfileId kId = widthProfileId(1, shareRateIndex(16), SignalVariant::Strong);
double widthOf(bool backup) { return kaalmSignal(kId, false, 2, backup).widthHz(); }

// Two songs: notes that change every 0.4 s, none of one song's in the other.
constexpr double kNotes[2][3] = {{440, 523, 622}, {784, 932, 1109}};
class Song : public IAudioSource {
public:
    explicit Song(int which) : which_(which) {}
    size_t read(float* o, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++) {
            const double t = (double)n_ / 48000, f = kNotes[which_][(int)(t / 0.4) % 3];
            o[2 * i] = (float)(0.3 * std::sin(2 * M_PI * f * t)); o[2 * i + 1] = 0.8f * o[2 * i];
        }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    int which_; uint64_t n_ = 0;
};
class Keep : public dect2::TxSink {   // takes the signal as fast as it is made
public:
    explicit Keep(std::vector<cf32>* o) : o_(o) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const cf32* x, size_t n, std::string&) override { o_->insert(o_->end(), x, x + n); return true; }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return false; }
private:
    std::vector<cf32>* o_; double rate_ = 0;
};
const char* nameOf(bool backup) { return backup ? "Backup FM" : "Plain FM"; }
// The station's signal, mean power 1, the first `skip` seconds cut off (tuned into while it is on air).
std::vector<cf32> station(bool backup, int song, double sec, double skip, ProfileId id = kId, int protection = 2) {
    std::vector<cf32> q;
    KaalmTxConfig c;
    c.profile = id; c.oldSignal = false; c.protection = protection; c.backupSound = backup;
    c.slot[0].source = std::make_shared<Song>(song); c.slot[0].name = nameOf(backup);
    c.seconds = sec + skip; c.segmentSuperframes = 4; c.sampleRateHz = kRate; c.level = 0.5f;
    c.sinkFactory = [&q] { return std::unique_ptr<dect2::TxSink>(new Keep(&q)); };
    KaalmTxController t;
    std::string err;
    CHECK(t.start(c, err), "%s", err.c_str());
    while (t.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    t.stop();
    const size_t from = (size_t)(skip * kRate), n = (size_t)(sec * kRate);
    CHECK(q.size() >= from + n, "only %zu samples", q.size());
    q.resize(from + n);
    q.erase(q.begin(), q.begin() + (long)from);
    double p = 0;
    for (const auto& x : q) p += std::norm(x);
    const float g = (float)(1 / std::sqrt(p / (double)q.size()));
    for (auto& x : q) x *= g;
    return q;
}
void add(std::vector<cf32>& to, const std::vector<cf32>& x, size_t at, double hz) {
    if (to.size() < at + x.size()) to.resize(at + x.size());
    for (size_t i = 0; i < x.size(); i++) { const double ph = 2 * M_PI * std::fmod(hz * (double)i / kRate, 1.0); to[at + i] += x[i] * cf32((float)std::cos(ph), (float)std::sin(ph)); }
}
// White noise for a station of power 1 at cnDb in widthHz.
void noise(std::vector<cf32>& q, double cnDb, double widthHz, unsigned seed = 7) {
    std::mt19937 r(seed);
    std::normal_distribution<float> g(0, (float)std::sqrt(kRate / widthHz / std::pow(10, cnDb / 10) / 2));
    for (auto& x : q) x += cf32(g(r), g(r));
}
double tone(const int16_t* x, size_t n, double hz) {
    double re = 0, im = 0;
    for (size_t i = 0; i < n; i++) { const double a = 2 * M_PI * hz * (double)i / 48000; re += x[i] * std::cos(a); im += x[i] * std::sin(a); }
    return re * re + im * im;
}
// What is played from `at` on (one second): 0 or 1 the song, -1 neither, or a gap of 50 ms in it.
int songAt(const std::vector<int16_t>& pcm, size_t at) {
    double e[2] = {0, 0};
    for (size_t o = at; o + 2400 <= at + 48000; o += 2400) {
        double p = 0;
        for (size_t i = o; i < o + 2400; i++) p += (double)pcm[i] * pcm[i];
        if (std::sqrt(p / 2400) < 300) return -1;
        for (int s = 0; s < 2; s++) for (double f : kNotes[s]) e[s] += tone(&pcm[o], 2400, f);
    }
    return e[0] > 10 * e[1] ? 0 : e[1] > 10 * e[0] ? 1 : -1;
}
struct Seen { double t; AutoView v; size_t pcm; };
struct Run {
    std::vector<Seen> seen;          // after every block
    std::vector<int16_t> pcm;
    double firstSound(double from) const {   // seconds after `from`, -1: none
        size_t had = 0;
        for (const Seen& s : seen) {
            if (s.t <= from) { had = s.pcm; continue; }
            for (size_t i = had; i < s.pcm; i++) if (std::abs(pcm[i]) > 650) return s.t - from;
            had = s.pcm;
        }
        return -1;
    }
    double firstQuality(double from, const char* q, double width) const {
        for (const Seen& s : seen) if (s.t > from && s.v.kind == AutoKind::Music && s.v.quality == q && std::fabs(s.v.bandwidthHz - width) < 50) return s.t - from;
        return -1;
    }
    // Seconds of [from, to) in which the song is not heard whole (the first second after a start is left out by the caller's `from`).
    int badSeconds(double from, double to, int song) const {
        size_t a = 0, b = 0;
        for (const Seen& s : seen) { if (s.t <= from) a = s.pcm; if (s.t <= to) b = s.pcm; }
        int bad = 0, n = 0;
        for (size_t at = a; at + 48000 <= b; at += 48000, n++) bad += songAt(pcm, at) != song;
        return n ? bad : -1;
    }
};
void feed(AutoReceiver& rx, Run& r, const std::vector<cf32>& q, double t0 = 0) {
    rx.setAudioTap([&r](const int16_t* x, size_t n) { r.pcm.insert(r.pcm.end(), x, x + n); });
    for (size_t o = 0; o < q.size(); o += kChunk) {
        const size_t n = std::min(kChunk, q.size() - o);
        rx.feed(&q[o], n);
        r.seen.push_back({t0 + (double)(o + n) / kRate, rx.view(), r.pcm.size()});
    }
}
Run receive(const std::vector<cf32>& q) {
    AutoReceiver rx;
    rx.setSilent(true); rx.configure(kRate);
    Run r;
    feed(rx, r, q);
    return r;
}
bool trace = false;
void show(const Run& r) {   // every change of what the window says
    if (!trace) return;
    std::string was;
    for (const Seen& s : r.seen) {
        char b[256];
        snprintf(b, sizeof b, "%s '%s' '%s' %s", s.v.kind == AutoKind::Music ? "music" : "-", s.v.stationName.c_str(), s.v.quality.substr(0, 14).c_str(), signalText(s.v).c_str());
        if (was != b) printf("    %6.2f s  %s  (%.1f dB, status '%s', sound %.2f s)\n", s.t, b, (double)s.v.snrDb, s.v.status.c_str(), (double)s.pcm / 48000);
        was = b;
    }
}
}  // namespace

int main(int argc, char** argv) {
    Shard shard(argc, argv);
    std::string only;
    for (int i = 1; i < argc; i++) { if (std::string(argv[i]) == "trace") trace = true; else only = argv[i]; }
    auto want = [&](const char* g) { return shard.mine() && (only.empty() || only == g); };
    if (!hasKavaBackup()) { puts("the KAVA library has no backup sound: nothing to check"); return 0; }
    const double pre = 1.0, full = 5 * kFrame;   // the full sound comes this much after the backup
    for (const double off : {37.0, 2000.0}) {
        if (!want("G1")) continue;
        double first[2];
        for (const bool backup : {false, true}) {
            const double sec = 24;
            std::vector<cf32> q;
            add(q, station(backup, 0, sec, 15.0), (size_t)(pre * kRate), off);
            noise(q, 25, widthOf(backup));
            const Run r = receive(q);
            show(r);
            const AutoView& v = r.seen.back().v;
            first[backup] = r.firstSound(pre);
            const double f = r.firstQuality(pre, "Full quality", widthOf(backup));
            const int bad = r.badSeconds(pre + first[backup] + 1.5, pre + sec, 0);
            int notFull = 0, needs = 0;
            for (const Seen& s : r.seen) needs += backup && s.v.quality.rfind("Needs about", 0) == 0;
            CHECK(needs == 0, "the window asks for more signal at 25 dB, %d times", needs);
            for (const Seen& s : r.seen) notFull += s.t > pre + f && (s.v.kind != AutoKind::Music || s.v.quality != "Full quality");
            printf("G1 %s, %.0f Hz off: first sound %.2f s, full from %.2f s, '%s', '%s', %s, seconds not whole %d\n", nameOf(backup), off, first[backup], f, v.stationName.c_str(), v.quality.c_str(),
                   signalText(v).c_str(), bad);
            CHECK(first[backup] >= 0 && f >= 0 && f < 5.5 + (backup ? full : 0), "first %.2f full %.2f", first[backup], f);
            CHECK(v.stationName == nameOf(backup) && std::fabs(v.bandwidthHz - widthOf(backup)) < 50, "'%s' %.0f Hz", v.stationName.c_str(), v.bandwidthHz);
            CHECK(bad == 0 && notFull == 0, "%d seconds not whole, %d times not full", bad, notFull);
        }
        // One frame later is allowed: a station 2 kHz off or more may be moved to the middle (auto-centre) just as it locks. At 2.2 kHz that costs both signals the frame.
        CHECK(first[1] < first[0] + kFrame + 0.1, "%.2f s against %.2f s", first[1], first[0]);
    }
    for (const bool mine : {true, false}) {
        if (!want("G2")) continue;
        const double sec = 24, gap = 0.5 * (widthOf(true) + widthOf(false)) + 1000;
        const std::vector<cf32> a = station(mine, 0, 2 * sec, 15.0), b = station(!mine, 1, 2 * sec, 15.3);   // not on the same frame timing
        std::vector<cf32> q, p;
        add(q, {a.begin(), a.begin() + (long)(sec * kRate)}, 0, 37); add(q, {b.begin(), b.begin() + (long)(sec * kRate)}, 0, 37 + gap);
        add(p, {a.begin() + (long)(sec * kRate), a.end()}, 0, 37 - gap); add(p, {b.begin() + (long)(sec * kRate), b.end()}, 0, 37);   // the radio tuned to the other one
        noise(q, 25, widthOf(true), 7); noise(p, 25, widthOf(true), 8);
        AutoReceiver rx;
        rx.setSilent(true); rx.configure(kRate);
        Run r;
        feed(rx, r, q);
        rx.retuned(gap);
        feed(rx, r, p, sec);
        show(r);
        for (int k = 0; k < 2; k++) {
            const bool backup = k ? !mine : mine;
            const double from = k * sec, f = r.firstQuality(from + 0.2, "Full quality", widthOf(backup)), s = r.firstSound(from);
            const AutoView& v = k ? r.seen.back().v : r.seen[r.seen.size() / 2 - 1].v;
            int other = 0;
            for (const Seen& e : r.seen) other += e.t > from + (k ? 3.2 : 0.2) &&   // the window keeps the last name for 3 s without a lock (kHoldLost)
                                                    e.t <= from + sec && e.v.stationName == nameOf(!backup);
            const int bad = r.badSeconds(from + s + 1.5, from + sec, k);
            printf("G2 %s, %s: first sound %.2f s, full from %.2f s, '%s', seconds not its own song %d\n", nameOf(backup), k ? "after the retune" : "tuned to first", s, f, v.stationName.c_str(), bad);
            CHECK(s >= 0 && s < 8 && f >= 0 && f < 8 + (backup ? full : 0), "first %.2f full %.2f", s, f);
            CHECK(v.stationName == nameOf(backup) && other == 0, "'%s', the other one shown %d times", v.stationName.c_str(), other);
            CHECK(bad == 0, "%d", bad);
        }
    }
    if (want("G3")) {
        const double sec = 24;
        std::vector<cf32> q, s = station(true, 0, sec + 12, 15.0);
        add(q, s, (size_t)(pre * kRate), 37);
        std::vector<cf32> good(q.begin(), q.begin() + (long)((pre + sec) * kRate)), weak(q.begin() + (long)((pre + sec) * kRate), q.end());
        noise(good, 12, widthOf(true)); noise(weak, 5, widthOf(true), 8);
        good.insert(good.end(), weak.begin(), weak.end());
        const Run r = receive(good);
        show(r);
        const double first = r.firstSound(pre), b = r.firstQuality(pre, "Backup sound", widthOf(true));
        AutoView v; std::string need;
        int others = 0;
        for (const Seen& e : r.seen) {
            if (e.t < pre + sec) { v = e.v; others += b >= 0 && e.t > pre + b && e.v.quality != "Backup sound"; }
            else if (e.v.quality.rfind("Needs about", 0) == 0) need = e.v.quality;
        }
        const int bad = r.badSeconds(pre + first + 1.5, pre + sec, 0);
        printf("G3 12 dB: first sound %.2f s, '%s' '%s', %s, %.1f dB, seconds not whole %d; at 5 dB '%s'\n", first, v.stationName.c_str(), v.quality.c_str(), signalText(v).c_str(), (double)v.snrDb, bad, need.c_str());
        CHECK(first >= 0 && first < 5.5 && others == 0 && v.quality == "Backup sound" && v.stationName == nameOf(true), "first %.2f, %d times something else", first, others);
        CHECK(bad == 0, "%d", bad);
        CHECK(signalText(v) == "Strong with backup: 5.9 kHz, 16 dB SNR", "'%s'", signalText(v).c_str());
        int needs = 0, have = 99;
        CHECK(std::sscanf(need.c_str(), "Needs about %d dB, you have %d dB", &needs, &have) == 2 && needs == 7 && have < needs, "'%s'", need.c_str());
    }
    const struct { int kbps; SignalVariant side; int protection; double betweenDb; const char* text; } other[] = {
        {16, SignalVariant::Weak, 3, 7, "Medium with backup: 9.1 kHz, 11 dB SNR"}, {16, SignalVariant::Weak, 4, 4, "Weak with backup: 12.9 kHz, 7 dB SNR"}, {32, SignalVariant::Strong, 2, 12, "Strong with backup: 10.3 kHz, 16 dB SNR"}};
    for (const auto& o : other) {   // the other signals with a backup: found without a setting, the full sound, and the backup between the two needs
        if (!want("G5")) continue;
        const double sec = 24;
        const ProfileId id = widthProfileId(1, shareRateIndex(o.kbps), o.side);
        const double width = kaalmSignal(id, false, o.protection, true).widthHz();
        const std::vector<cf32> s = station(true, 0, sec, 15.0, id, o.protection);
        for (const double db : {25.0, o.betweenDb}) {
            std::vector<cf32> q;
            add(q, s, (size_t)(pre * kRate), 37);
            noise(q, db, width);
            const Run r = receive(q);
            const AutoView& v = r.seen.back().v;
            const char* word = db == 25.0 ? "Full quality" : "Backup sound";
            const double first = r.firstSound(pre), f = r.firstQuality(pre, word, width);
            const int bad = r.badSeconds(pre + first + 1.5, pre + sec, 0);
            printf("G5 %s at %.0f dB: first sound %.2f s, '%s' from %.2f s, '%s', seconds not whole %d\n", signalText(v).c_str(), db, first, v.quality.c_str(), f, v.stationName.c_str(), bad);
            CHECK(first >= 0 && first < 7 && f >= 0 && f < 7 + full && v.quality == word && bad == 0, "first %.2f, %s %.2f, bad %d", first, word, f, bad);
            CHECK(signalText(v) == o.text && v.stationName == nameOf(true), "'%s'", signalText(v).c_str());
        }
    }
    for (const bool begin : {false, true}) {
        if (!want("G4")) continue;
        const double sec = 24;
        std::vector<cf32> q;
        const bool is[3] = {begin, !begin, begin};
        for (int k = 0; k < 3; k++) add(q, station(is[k], k % 2, sec, 0), q.size(), 37);   // every programme from its beginning, as a sender started anew
        noise(q, 25, widthOf(true));
        const Run r = receive(q);
        show(r);
        for (int k = 0; k < 3; k++) {
            const double from = k * sec, f = r.firstQuality(from, "Full quality", widthOf(is[k]));
            std::string name;
            for (const Seen& e : r.seen) if (e.t < from + sec) name = e.v.stationName;
            const int bad = f < 0 ? -1 : r.badSeconds(from + f + 1.5, from + sec, k % 2);
            printf("G4 %d. %s: full from %.2f s, '%s', seconds not its own song %d\n", k + 1, nameOf(is[k]), f, name.c_str(), bad);
            CHECK(f >= 0 && f < 9 + (is[k] ? full : 0) && name == nameOf(is[k]), "full %.2f '%s'", f, name.c_str());
            CHECK(bad == 0, "%d", bad);
        }
    }
    printf(fails ? "FAILED\n" : "ok\n");
    return fails != 0;
}
