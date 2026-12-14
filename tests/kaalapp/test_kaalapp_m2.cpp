// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: 16 kbit/s strong with the backup sound (KAAL-M2) through the app's sender (Generator segments, the KAVA encoders) and receiver.
//  G1 clean: full quality, nothing lost  G2 noise at 12 dB: the backup, at the same moment and level  G3 three frames gone: backup, then full by itself
//  G4 the option: saved, refused where it is not offered, no change when off  G7 prints processor time.  A gate's name as argument runs that one only.
#include "auto_rx.h"
#include "dect2/kaalm/m2_kava.h"
#include "kaalm_rx.h"
#include "kaalm_rx_channel.h"
#include "kaalm_tx.h"
#include "kaalm_tx_settings.h"
#include "../kaalm/music4_signal.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <random>
#include <string>
#include <thread>
#include <unistd.h>

using namespace kaalapp;
using namespace dect2::kaalm;
using dect2::cf32;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace {
constexpr size_t kPiece = kMusic4Frames;   // also the samples of a frame
const ProfileId kId = widthProfileId(1, shareRateIndex(16), SignalVariant::Strong);
double cpu() { return (double)std::clock() / CLOCKS_PER_SEC; }

class Song : public IAudioSource {
public:
    explicit Song(double sec) : x_(kaalmtest::music(sec)) {}
    size_t read(float* o, size_t frames) override {
        for (size_t i = 0; i < 2 * frames; i++, at_++) o[i] = at_ < x_.size() ? x_[at_] : 0.f;
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    std::vector<float> x_; size_t at_ = 0;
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
std::vector<cf32> send(double sec, bool backup, int protection = 2) {
    std::vector<cf32> q;
    KaalmTxConfig c;
    c.profile = kId; c.oldSignal = false; c.protection = protection; c.backupSound = backup;
    c.slot[0].source = std::make_shared<Song>(sec + 5); c.slot[0].name = "Backup FM";
    c.seconds = sec; c.segmentSuperframes = 4; c.sampleRateHz = 48000; c.level = 0.5f;
    c.sinkFactory = [&q] { return std::unique_ptr<dect2::TxSink>(new Keep(&q)); };
    KaalmTxController t;
    std::string err;
    CHECK(t.start(c, err));
    while (t.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    t.stop();
    return q;
}
void noise(std::vector<cf32>& q, double cnDb, double widthHz) {
    double p = 0;
    for (const auto& x : q) p += std::norm(x);
    std::mt19937 r(7);
    std::normal_distribution<float> g(0, (float)std::sqrt(p / (double)q.size() * 48000 / widthHz / std::pow(10, cnDb / 10) / 2));
    for (auto& x : q) x += cf32(g(r), g(r));
}
struct Heard { std::vector<float> pcm; KaalmRxView v; bool word = false; std::vector<M2Sound> order; };   // pcm: mono
Heard receive(const std::vector<cf32>& q) {
    Heard h;
    KaalmRx rx(kId);
    rx.configure(48000); rx.setSilent(true);
    rx.setAudioTap([&](const int16_t* x, size_t n) { for (size_t i = 0; i < n; i++) h.pcm.push_back((float)x[i] / 32768); });
    for (size_t at = 0; at < q.size(); at += 4800) {
        rx.feed(&q[at], std::min<size_t>(4800, q.size() - at));
        h.v = rx.view();
        if (h.order.empty() || h.order.back() != h.v.playing) h.order.push_back(h.v.playing);
        h.word = h.word || h.v.quality == "Backup sound";
    }
    return h;
}
double rms(const float* x, size_t n) { double s = 0; for (size_t i = 0; i < n; i++) s += x[i] * x[i]; return std::sqrt(s / (double)n); }
// Where b lies against a (frames), from the best correlation over +-span of one second at `at`.
int offset(const std::vector<float>& a, const std::vector<float>& b, size_t at, int span) {
    double best = -1; int where = span;
    for (int d = -span; d <= span; d++) {
        double ab = 0, bb = 0;
        for (size_t i = at; i < at + 48000; i++) { const double y = b[i + (size_t)(d + span) - (size_t)span]; ab += a[i] * y; bb += y * y; }
        if (const double r = ab / std::sqrt(bb + 1e-9); r > best) { best = r; where = d; }
    }
    return where;
}
}  // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    auto want = [&](const char* g) { return only.empty() || only == g; };
    if (!hasKavaBackup()) {
        CHECK(!kaalmBackupOffered(kId, false, 2));
        CHECK(kaalmSignal(kId, false, 2, true).level == ProtectionLevel::Strong);
        puts("the KAVA library has no backup sound: only the refusal is checked");
        return fails != 0;
    }
    if (want("G4")) {
        KaalmTxSettings s;
        CHECK(!s.backupSound && !KaalmTxSettings::parse("profile=1\noldSignal=0\n").backupSound);
        s.backupSound = true;
        CHECK(KaalmTxSettings::parse(s.text()).backupSound);
        const double plain = kaalmSignal(kId, false, 2).widthHz(), with = kaalmSignal(kId, false, 2, true).widthHz();
        CHECK(std::fabs(with - 252 * 23.4375) < 30 && with > 1.15 * plain && with < 1.35 * plain);
        const ProfileId k32 = widthProfileId(1, shareRateIndex(32), SignalVariant::Strong), two = widthProfileId(2, shareRateIndex(16), SignalVariant::Strong);
        struct { ProfileId id; bool old; int level; } no[] = {{kId, true, 2}, {kId, false, 1}, {kId, false, 3}, {k32, false, 2}, {two, false, 2}};
        for (const auto& n : no) {
            CHECK(!kaalmBackupOffered(n.id, n.old, n.level));
            CHECK(&kaalmSignal(n.id, n.old, n.level, true) == &kaalmSignal(n.id, n.old, n.level));
        }
        bool row = false;
        for (const auto& r : kaalmRowsFor(1, false, 2, 0, true)) if (r.kbps == 16) row = std::fabs(r.widthHz - with) < 1;
        CHECK(row);
        // Refused: the signal is that without the option. It carries the time of day, so both begin in the same second.
        std::vector<cf32> on, off;
        std::this_thread::sleep_until(std::chrono::system_clock::from_time_t(std::time(nullptr) + 1) + std::chrono::milliseconds(20));
        std::thread other([&] { on = send(6, true, 3); });
        off = send(6, false, 3);
        other.join();
        CHECK(!off.empty() && on == off);
        printf("G4 %.2f kHz without, %.2f kHz with\n", plain / 1000, with / 1000);
    }
    const double sec = 12 * 4 * 1.36 / 2;   // 24 pieces
    std::vector<cf32> q;
    double txCpu = 0;
    if (want("G1") || want("G2") || want("G3") || want("G7")) { const double t = cpu(); q = send(sec, true); txCpu = (cpu() - t) / sec; }
    Heard clean;
    if (!q.empty()) {
        CHECK(q.size() == (24 + 5) * kPiece);
        const double t = cpu();
        auto after = q;
        after.resize(q.size() + 3 * 48000);   // nothing is sent any more: the last piece must have come whole
        clean = receive(after);
        const double c1 = (cpu() - t) / ((double)after.size() / 48000);
        const double t2 = cpu();
        if (want("G7")) { send(sec, false); printf("G7 sender without the backup %.1f %% of real time\n", 100 * (cpu() - t2) / sec); }
        printf("G1 full %d backup %d lost %d, %.1f s of sound; G7 sender %.1f %%, receiver %.1f %% of real time\n", (int)clean.v.piecesFull, (int)clean.v.piecesBackup, (int)clean.v.piecesLost, (double)clean.pcm.size() / 48000, 100 * txCpu, 100 * c1);
        CHECK(clean.v.piecesFull == 24 && clean.v.piecesBackup == 0 && clean.v.piecesLost == 0 && !clean.word);
    }
    if (want("G2")) {
        auto n = q;
        noise(n, 12, kaalmSignal(kId, false, 2, true).widthHz());
        const Heard h = receive(n);
        printf("G2 full %d backup %d lost %d, %.1f s of sound\n", (int)h.v.piecesFull, (int)h.v.piecesBackup, (int)h.v.piecesLost, (double)h.pcm.size() / 48000);
        CHECK(h.word && h.v.piecesBackup >= 20 && h.v.piecesFull == 0);
        const size_t len = std::min(h.pcm.size(), clean.pcm.size());
        CHECK(len > 20 * kPiece);
        int worst = 0, quiet = 0;
        double lo = 99, hi = -99;
        for (size_t at = 2 * kPiece; at + kPiece + 9600 < std::min<size_t>(len, 20 * kPiece); at += 3 * kPiece) {
            worst = std::max(worst, std::abs(offset(clean.pcm, h.pcm, at, 480)));
            const double d = 20 * std::log10(rms(&h.pcm[at], 48000) / rms(&clean.pcm[at], 48000));
            lo = std::min(lo, d); hi = std::max(hi, d);
        }
        for (size_t at = 2 * kPiece; at + 4800 < 20 * kPiece && at + 4800 < len; at += 4800) if (rms(&h.pcm[at], 4800) < 0.05 * rms(&clean.pcm[at], 4800)) quiet++;
        printf("   offset at most %d frames, level %.2f .. %.2f dB, silent tenths %d\n", worst, lo, hi, quiet);
        CHECK(worst < 96 && lo > -1 && hi < 1 && quiet == 0);
    }
    if (want("G3")) {
        auto g = q;
        std::fill(g.begin() + 10 * (long)kPiece, g.begin() + 13 * (long)kPiece, cf32(0, 0));
        noise(g, 25, kaalmSignal(kId, false, 2, true).widthHz());
        const Heard h = receive(g);
        std::string o;
        for (M2Sound m : h.order) o += "-FBL"[(int)m];
        printf("G3 full %d backup %d lost %d, heard %s\n", (int)h.v.piecesFull, (int)h.v.piecesBackup, (int)h.v.piecesLost, o.c_str());
        const size_t b = o.rfind('B');
        CHECK(b != std::string::npos && b > 0 && o.find('F') < b && o.find('F', b) != std::string::npos && h.v.piecesBackup > 0);
    }
    printf(fails ? "FAILED\n" : "ok\n");
    return fails != 0;
}
