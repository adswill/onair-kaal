// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the sender with the new KAVA sound. The WAV file is, sample for sample, the signal with the packets one lasting encoder makes of
// the same sound; the sound comes out as late as the guide and the names are moved; a slow encoder, Stop, a live input and a switch to mono.
// With a KAVA library without the new sound only the fallback is checked. No GUI, no sound, no network.
#include "kaalm_tx.h"
#include "dect2/kaalm/music4.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

using namespace kaalapp;
using namespace dect2::kaalm;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace {
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void nap(double sec) { std::this_thread::sleep_for(std::chrono::duration<double>(sec)); }

constexpr size_t kOnset = 100000;   // frames of silence before the tones
// silence, then two tones and a little noise
class Tones : public IAudioSource {
public:
    size_t read(float* x, size_t frames) override {
        for (size_t i = 0; i < frames; i++, n_++)
            for (int c = 0; c < 2; c++) {
                s_ = s_ * 1664525u + 1013904223u;
                x[2 * i + c] = n_ < kOnset ? 0.f : (float)(0.3 * std::sin(0.05 * (c + 1) * (double)n_) + 0.02 * ((double)(s_ >> 8) / 8388608.0 - 1.0));
            }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
private:
    uint32_t s_ = 1; uint64_t n_ = 0;
};
// the same, delivered as fast as it happens
class LiveTones : public Tones {
public:
    size_t read(float* x, size_t frames) override { got_ += frames; return Tones::read(x, frames); }
    bool isLive() const override { return true; }
    void beginLive() override { t0_ = now(); got_ = 0; }
    double readySeconds() const override { return now() - t0_ - (double)got_ / 48000; }
private:
    double t0_ = 0; size_t got_ = 0;
};
// paced like the link to SimTX; notes silent blocks
struct Counts { std::atomic<size_t> silentBlocks{0}; };
class PacedSink : public dect2::TxSink {
public:
    explicit PacedSink(Counts* n) : n_(n) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override {
        bool any = false;
        for (size_t i = 0; i < n && !any; i++) any = x[i] != dect2::cf32(0, 0);
        if (!any) n_->silentBlocks++;
        if (!started_) { started_ = true; next_ = std::chrono::steady_clock::now(); }   // a radio starts with the first sample
        next_ += std::chrono::nanoseconds((long long)(1e9 * (double)n / rate_));
        std::this_thread::sleep_until(next_);
        return true;
    }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return true; }
private:
    double rate_ = 0;
    bool started_ = false;
    Counts* n_;
    std::chrono::steady_clock::time_point next_;
};

ProfileId rowOf(int services, int kbps) {
    for (ProfileId id : profileList(services)) if (profileById(id).netKbps == kbps && profileById(id).variant == SignalVariant::Strong) return id;
    return ProfileId::Layered2x24;
}
bool wait(KaalmTxController& c) {
    for (int i = 0; i < 12000 && c.running(); i++) nap(0.01);
    return !c.running();
}
std::vector<float> readWav(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    char h[44];
    if (!f.read(h, 44)) return {};
    std::vector<int16_t> b(*(uint32_t*)(h + 40) / 2);
    f.read((char*)b.data(), (std::streamsize)(b.size() * 2));
    std::vector<float> x(b.size());
    for (size_t i = 0; i < b.size(); i++) x[i] = b[i] / 32768.f;
    return x;
}
KaalmTxConfig config(int services, int kbps) {
    KaalmTxConfig c;
    c.profile = rowOf(services, kbps);
    c.oldSignal = false; c.protection = 2;
    for (int i = 0; i < services; i++) { c.slot[i].source = std::make_shared<Tones>(); c.slot[i].name = "S" + std::to_string(i); c.slot[i].callsign = "NEW"; }
    c.meta.stationName = "S0"; c.meta.callsign = "NEW";
    return c;
}
double segmentSeconds(const KaalmTxConfig& c) { return c.segmentSuperframes * kaalmSignal(c.profile, false, c.protection).superframeSeconds(); }
}  // namespace

// Parts run side by side, each with one controller through several runs: "file" (every rate), "slow" (a rate, the slow computer, Stop), "live" (Stop, the live input,
// mono ticked). No argument: one after another.
int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const bool file = only.empty() || only == "file", slow = only.empty() || only == "slow", live = only.empty() || only == "live";
    const std::string wav = (std::filesystem::temp_directory_path() / ("kaalm_newsound_" + std::to_string(getpid()) + ".wav")).string();
    std::string err;

    for (int kbps : {4, 8, 16, 24, 32, 72, 128, 192}) {   // the list says what goes out
        const bool has = kHasMusic4 && kbps != 24 && kbps != 192;
        for (const bool old : {true, false}) {
            bool seen = false;
            for (const KaalmRow& r : kaalmRowsFor(2, old, 2)) {
                if (r.kbps != kbps) continue;
                seen = true;
                const std::string want = has && !old ? " - new KAVA" : " - old KAVA";
                CHECK(r.text.size() > want.size() && r.text.compare(r.text.size() - want.size(), want.size(), want) == 0);
            }
            CHECK(seen);
        }
    }
    if (!kHasMusic4) {
        KaalmTxConfig c = config(1, 16);
        c.toWav = true; c.wavPath = wav; c.seconds = 5; c.segmentSuperframes = 1;
        KaalmTxController ctl;
        CHECK(ctl.start(c, err) && wait(ctl) && ctl.lastError().empty() && !readWav(wav).empty());
        std::filesystem::remove(wav);
        printf("kaalapp_newsound: the library has no new sound, only the old one was checked; %d failed\n", fails);
        return fails ? 1 : 0;
    }

    KaalmTxController ctl;   // the same one for every run: a restart begins anew
    for (int kbps : {4, 8, 16, 32, 72, 128}) {
        if (!file && !(slow && kbps == 128)) continue;
        KaalmTxConfig c = config(1, kbps);
        const BroadcastProfile& p = kaalmSignal(c.profile, false, c.protection);
        const double lag = (double)(music4DelayFrames(kbps) - kMusic4Frames) / 48000;
        c.segmentSuperframes = (int)std::lround(5.44 / p.superframeSeconds());
        const double segSec = segmentSeconds(c);
        c.toWav = true; c.wavPath = wav; c.level = 1; c.seconds = 3 * segSec;
        // song 1 in the first segment, song 2 from the start of the second one; every segment asks once
        auto names = std::make_shared<int>(0), guides = std::make_shared<int>(0);
        c.slot[0].nameFn = [names] { return std::string((*names)++ ? "two" : "one"); };
        const auto next = [segSec](int n) { return GuideTrack{(uint16_t)n, "Song " + std::to_string(n), 100, segSec + 1}; };
        c.slot[0].guideFn = [=] {
            const int seg = (*guides)++;
            GuideSchedule g;
            g.trackCount = 3;
            if (seg == 0) g.tracks = {{1, "Song 1", 100, 0}, next(2), next(3)};
            else g.tracks = {{2, "Song 2", 100, seg == 1 ? 0 : -segSec}, next(3)};
            return g;
        };
        const uint32_t t0 = (uint32_t)std::time(nullptr);
        CHECK(ctl.start(c, err));
        CHECK(wait(ctl));
        CHECK(ctl.lastError().empty() && ctl.musicGivenUp() == 0);
        const std::vector<float> got = readWav(wav);

        // the packets of one encoder for the whole sound
        const size_t segFrames = (size_t)std::llround(segSec * 48000), perSeg = segFrames / kMusic4Frames;
        Music4Encoder enc(kbps);
        std::vector<float> pcm(2 * (music4DelayFrames(kbps) - 2 * kMusic4Frames), 0.f);
        enc.push(pcm.data(), pcm.size() / 2);
        Tones src;
        pcm.assign(2 * 3 * segFrames, 0.f);
        src.read(pcm.data(), 3 * segFrames);
        enc.push(pcm.data(), 3 * segFrames);
        std::vector<uint8_t> packets;
        while (enc.pull(packets)) {}
        const size_t segBytes = perSeg * music4PacketBytes(kbps);
        CHECK(packets.size() == 3 * segBytes);
        if (packets.size() != 3 * segBytes) continue;

        double worst = 9;
        for (uint32_t utc = t0; utc < t0 + 4 && worst > 1e-3; utc++) {   // the second the broadcast started in
            std::vector<float> want;
            StationMetadata before;
            for (int seg = 0; seg < 3; seg++) {
                Generator g;
                g.setProfile(c.profile, p.level);
                SlotInput in;
                in.pcm.assign(2 * segFrames, 0.f);
                in.name = seg ? "two" : "one"; in.callsign = "NEW";
                in.music4.assign(packets.begin() + (long)((size_t)seg * segBytes), packets.begin() + (long)((size_t)(seg + 1) * segBytes));
                g.setSlot(0, in);
                StationMetadata m = c.meta;
                g.setMetadata(m);
                g.setSlotMetadata(0, m);
                if (seg) g.setSlotBefore(0, p.superframeSeconds() < 2 ? 2 : 1, seg == 1 ? "one" : "two", m);
                GuideSchedule gs;
                gs.trackCount = 3;
                GuideTrack n2 = next(2), n3 = next(3);
                n2.startSec += lag; n3.startSec += lag;
                if (seg == 0) gs.tracks = {{1, "Song 1", 100, lag}, n2, n3};
                else if (seg == 1) gs.tracks = {{1, "Song 1", 100, lag - segSec}, {2, "Song 2", 100, lag}, n3};
                else gs.tracks = {{2, "Song 2", 100, lag - segSec}, n3};
                g.setSlotGuide(0, gs);
                g.setCarouselPosition((uint64_t)(seg * c.segmentSuperframes));
                g.setUtcStart(utc);
                const std::vector<float> x = g.render();
                want.insert(want.end(), x.begin(), x.end());
            }
            double d = got.size() == want.size() ? 0 : 9;
            for (size_t i = 0; i < want.size() && d < 1e-3; i++) d = std::max(d, (double)std::fabs(got[i] - std::max(-1.f, std::min(1.f, want[i]))));
            worst = std::min(worst, d);
        }
        printf("%2d kbit/s: the file differs from the signal with the encoder's packets by %.6f at most\n", kbps, worst);
        CHECK(worst < 1e-3);

        // when the sound is heard: packet n is sent in the place of window n, and the decoder plays what it gives at once
        Music4Decoder dec(kbps);
        std::vector<float> out;
        size_t onset = 0;
        for (size_t n = 0; n < 3 * perSeg && !onset; n++) {
            CHECK(dec.packet(packets.data() + n * music4PacketBytes(kbps), music4PacketBytes(kbps)));
            const size_t had = out.size() / 2;
            dec.read(out);
            CHECK(out.size() / 2 <= n * kMusic4Frames && out.size() / 2 + 48 >= n * kMusic4Frames);   // the sound goes on without a gap, a millisecond short at its start
            for (size_t i = had; i < out.size() / 2 && !onset; i++) if (std::fabs(out[2 * i]) > 0.15f) onset = i + kMusic4Frames;   // the first packet gave none
        }
        const double late = ((double)onset - (double)kOnset) / 48000;
        printf("%2d kbit/s: heard %.3f s later, the guide is moved by %.3f s\n", kbps, late, lag);
        CHECK(std::fabs(late - lag) < 0.03);
    }

    if (slow) {   // a computer that is too slow for a while: silence in the sound, never a gap in the signal, and the sound comes back
        Counts n;
        KaalmTxConfig c = config(2, 4);
        c.segmentSuperframes = (int)std::lround(5.44 / kaalmSignal(c.profile, false, 2).superframeSeconds());
        const int perSeg = (int)std::lround(segmentSeconds(c) * 48000 / (double)kMusic4Frames);
        c.seconds = 6 * segmentSeconds(c);
        c.sampleRateHz = 48000;
        c.sinkFactory = [&] { return std::unique_ptr<dect2::TxSink>(new PacedSink(&n)); };
        std::atomic<int> made{0};
        c.beforeMusicPacket = [&] { const int i = made++; if (i >= 4 * perSeg && i < 4 * perSeg + 4) nap(9); };   // two in a row for each service
        std::atomic<uint64_t> givenUpBefore{0};
        c.beforeSegment = [&](double t) { if (t > 4.5 * segmentSeconds(c)) givenUpBefore = ctl.musicGivenUp(); };
        CHECK(ctl.start(c, err));
        CHECK(wait(ctl));
        printf("slow encoder: %llu packets given up, %llu before the last segment, %llu gaps, %zu silent blocks, %.1f s sent\n", (unsigned long long)ctl.musicGivenUp(),
               (unsigned long long)givenUpBefore.load(), (unsigned long long)ctl.underruns(), n.silentBlocks.load(), ctl.seconds());
        CHECK(ctl.musicGivenUp() > 0 && ctl.musicGivenUp() == givenUpBefore);
        CHECK(ctl.underruns() == 0 && n.silentBlocks == 0 && ctl.lastError().empty() && std::fabs(ctl.seconds() - c.seconds) < 0.01);
    }
    if (slow || live) {   // Stop while the packets are made: it waits for one packet, not for the segment
        KaalmTxConfig c = config(4, 4);
        c.toWav = true; c.wavPath = wav; c.seconds = 600;
        std::atomic<int> made{0};
        c.beforeMusicPacket = [&] { made++; nap(0.8); };
        CHECK(ctl.start(c, err));
        for (int i = 0; i < 2000 && made < 5; i++) nap(0.01);
        const double t0 = now();
        ctl.stop();
        printf("stop: %.2f s\n", now() - t0);
        CHECK(made >= 5 && now() - t0 < 2.0 && !ctl.running() && ctl.lastError().empty());
    }
    if (live) {   // a live input on a real-time link
        Counts n;
        KaalmTxConfig c = config(1, 16);
        c.slot[0].source = std::make_shared<LiveTones>();
        c.seconds = 20; c.sampleRateHz = 48000;
        c.sinkFactory = [&] { return std::unique_ptr<dect2::TxSink>(new PacedSink(&n)); };
        CHECK(ctl.start(c, err));
        CHECK(wait(ctl));
        printf("live input: %llu packets given up, %llu gaps, %zu silent blocks\n", (unsigned long long)ctl.musicGivenUp(), (unsigned long long)ctl.underruns(), n.silentBlocks.load());
        CHECK(ctl.musicGivenUp() == 0 && ctl.underruns() == 0 && n.silentBlocks == 0 && ctl.lastError().empty() && std::fabs(ctl.seconds() - 20) < 0.01);
    }
    if (live) {   // mono ticked and unticked on air: the old sound in between
        KaalmTxConfig c = config(1, 16);
        c.toWav = true; c.wavPath = wav; c.segmentSuperframes = 2; c.seconds = 4 * segmentSeconds(c);
        std::atomic<int> made{0}, atMono{0}, afterMono{0};
        c.beforeMusicPacket = [&] { made++; };
        int seg = 0;
        c.beforeSegment = [&](double) {
            KaalmLiveText t;
            t.name[0] = "S0"; t.meta = c.meta; t.mono[0] = seg == 1 || seg == 2;
            if (seg == 1) atMono = made.load();
            if (seg == 3) afterMono = made.load();
            seg++;
            ctl.setText(t);
        };
        CHECK(ctl.start(c, err));
        CHECK(wait(ctl));
        CHECK(atMono > 0 && afterMono == atMono && made == 2 * atMono && ctl.lastError().empty() && !readWav(wav).empty());
    }
    std::filesystem::remove(wav);
    if (fails) { printf("kaalapp_newsound: %d FAILED\n", fails); return 1; }
    printf("kaalapp_newsound: all passed\n");
}
