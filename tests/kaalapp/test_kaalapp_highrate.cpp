// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// onair-kaal: the new KAVA sound at 72 and 128 kbit/s through the app's sender and its receiver. Synthetic music, no sound device, no network.
// With a KAVA library without the new sound there is nothing to check. Arguments: one part by its name (one, several, lost, pace); nothing: all.
// KAAL_PACE_SECONDS: how long each run of "pace" lasts (the sender in real time, 14 s if not set), and its processor time is printed.
#include "kaalm_rx.h"
#include "kaalm_tx.h"
#include "dect2/kaalm/music4.h"
#include "dect2/kaalm/receiver.h"
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <thread>

using namespace kaalapp;
using namespace dect2::kaalm;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

namespace {
double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
double cpuSeconds() { return (double)std::clock() / CLOCKS_PER_SEC; }

constexpr size_t kOnset = 30000;      // frames of silence before the music
constexpr double kHighHz = 15000;     // a quiet tone only the full band brings
// Chords with a beat, a little noise on the beats and a tone at 15 kHz; left and right differ, `key` makes another piece of it.
class Music : public IAudioSource {
public:
    explicit Music(int key, bool live = false) : key_(key), live_(live), s_((uint32_t)key * 77u + 1) {}
    size_t read(float* x, size_t frames) override {
        got_ += frames;
        for (size_t i = 0; i < frames; i++, n_++) {
            const double t = ((double)n_ - (double)kOnset) / 48000;
            for (int c = 0; c < 2; c++) {
                s_ = s_ * 1664525u + 1013904223u;
                if (t < 0) { x[2 * i + c] = 0; continue; }
                const double hz = (180 + 35 * key_) * (1 + 0.125 * (int)std::fmod(t, 4.0)) * (c ? 1.5 : 1), beat = std::exp(-9 * std::fmod(t, 0.5));
                x[2 * i + c] = (float)(0.14 * std::sin(2 * M_PI * hz * t) + 0.07 * std::sin(2 * M_PI * 3.01 * hz * t) + 0.03 * std::sin(2 * M_PI * 9.02 * hz * t) + 0.04 * std::sin(2 * M_PI * kHighHz * t)
                                       + 0.05 * beat * ((double)(s_ >> 8) / 8388608.0 - 1.0));
            }
        }
        return frames;
    }
    int sampleRate() const override { return 48000; }
    int channels() const override { return 2; }
    bool isLive() const override { return live_; }
    void beginLive() override { t0_ = now(); got_ = 0; }
    double readySeconds() const override { return live_ ? now() - t0_ - (double)got_ / 48000 : 0; }
private:
    const int key_;
    const bool live_;
    uint32_t s_;
    uint64_t n_ = 0;
    double t0_ = 0;
    size_t got_ = 0;
};

using Iq = std::vector<dect2::cf32>;
// keeps the signal (to), or takes it in real time like a radio (paced)
class Sink : public dect2::TxSink {
public:
    Sink(Iq* to, bool paced) : to_(to), paced_(paced) {}
    bool open(const dect2::TxTune& t, std::string&) override { rate_ = t.sampleRate; return true; }
    bool write(const dect2::cf32* x, size_t n, std::string&) override {
        if (to_) to_->insert(to_->end(), x, x + n);
        if (!paced_) return true;
        if (!started_) { started_ = true; next_ = std::chrono::steady_clock::now(); }
        next_ += std::chrono::nanoseconds((long long)(1e9 * (double)n / rate_));
        std::this_thread::sleep_until(next_);
        return true;
    }
    void close() override {}
    double sampleRate() const override { return rate_; }
    bool realtime() const override { return paced_; }
private:
    double rate_ = 0;
    Iq* to_;
    bool paced_, started_ = false;
    std::chrono::steady_clock::time_point next_;
};

// The page's own choice of the signal for a bit rate and a protection (2 strong, 3 medium, 4 weak)
KaalmTxConfig config(const std::vector<int>& kbps, int protection, bool live = false) {
    KaalmTxConfig c;
    const int top = *std::max_element(kbps.begin(), kbps.end());
    bool there = false;
    for (const KaalmRow& r : kaalmRowsFor((int)kbps.size(), false, protection)) if (r.kbps == top) { c.profile = r.id; there = true; }
    CHECK(there);
    c.oldSignal = false;
    c.protection = kaalmLevelSent(c.profile, false, protection);
    c.slotB = kbps.size() > 1;
    c.sharePool = false;   // packets of their own size, as the encoder makes them alone (the shared pool: test_kaalapp_pool)
    for (size_t i = 0; i < kbps.size(); i++) {
        c.slot[i].source = std::make_shared<Music>((int)i, live);
        c.slot[i].name = "S" + std::to_string(i);
        c.slot[i].kbps = kbps[i] == top ? 0 : kbps[i];
    }
    c.sampleRateHz = kaalmSignal(c).sampleRate;
    return c;
}

Iq send(KaalmTxConfig c, int superframes) {
    Iq iq;
    c.seconds = superframes * kaalmSignal(c).superframeSeconds();
    c.segmentSuperframes = 4;
    c.sinkFactory = [&iq] { return std::make_unique<Sink>(&iq, false); };
    KaalmTxController ctl;
    std::string err;
    CHECK(ctl.start(c, err));
    while (ctl.running()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(ctl.lastError().empty() && ctl.musicGivenUp() == 0);
    ctl.stop();
    return iq;
}

// What the decoder makes of the packets one encoder makes of this service's music, superframe by superframe; `gone`: lost ones
std::vector<float> wanted(int key, int kbps, int superframes, const std::vector<int>& gone = {}) {
    Music m(key);
    Music4Encoder e(kbps);
    std::vector<float> x(2 * (music4DelayFrames(kbps) - 2 * kMusic4Frames), 0.f), out;
    e.push(x.data(), x.size() / 2);
    x.resize(2 * kMusic4Frames);
    Music4Decoder d(kbps);
    for (int n = 0; n < superframes; n++) {
        m.read(x.data(), kMusic4Frames);
        e.push(x.data(), kMusic4Frames);
        std::vector<uint8_t> p;
        CHECK(e.pull(p) && p.size() == music4PacketBytes(kbps));
        if (std::find(gone.begin(), gone.end(), n) != gone.end()) d.lost(); else CHECK(d.packet(p.data(), p.size()));
    }
    d.read(out);
    return out;
}

double level(const std::vector<float>& a, int c, size_t from, size_t frames) {
    double e = 0;
    for (size_t i = from; i < from + frames; i++) e += (double)a[2 * i + (size_t)c] * a[2 * i + (size_t)c];
    return 10 * std::log10(e / (double)frames + 1e-12);
}
double toneLevel(const std::vector<float>& a, int c, double hz, size_t from, size_t frames) {
    double re = 0, im = 0;
    for (size_t i = from; i < from + frames; i++) { const double w = 2 * M_PI * hz * (double)(i - from) / 48000; re += a[2 * i + (size_t)c] * std::cos(w); im += a[2 * i + (size_t)c] * std::sin(w); }
    return 20 * std::log10(2 * std::hypot(re, im) / (double)frames + 1e-12);
}

// The signal through the core receiver (the exact sound) and through the app's (what reaches the speaker).
void listen(const KaalmTxConfig& c, const Iq& iq, int service, int kbps, int superframes, const std::vector<int>& gone = {}) {
    const BroadcastProfile& p = kaalmSignal(c);
    const std::vector<float> want = wanted(service, kbps, superframes, gone);
    KaalmReceiver rx(c.profile);
    rx.selectSlot(service);
    KaalmRx app(c.profile);
    std::vector<float> got, tap;
    app.setSilent(true);
    app.setAudioTap([&](const int16_t* x, size_t n) { for (size_t i = 0; i < n; i++) tap.push_back(x[i] / 32768.f); });
    app.configure(p.sampleRate);
    app.setPlaySlot(service);
    const double t0 = cpuSeconds();
    for (size_t at = 0; at < iq.size(); at += 4800) app.feed(iq.data() + at, std::min<size_t>(4800, iq.size() - at));
    const double cpu = cpuSeconds() - t0;
    const KaalmRxView v = app.view();   // before the silence at the end
    const Iq quiet((size_t)(p.sampleRate / 2));
    for (const Iq* x : {&iq, &quiet})
        for (size_t at = 0; at < x->size(); at += 4800) {
            rx.feedBaseband(x->data() + at, std::min<size_t>(4800, x->size() - at));
            const auto a = rx.takeAudio();
            got.insert(got.end(), a.begin(), a.end());
        }
    app.feed(quiet.data(), quiet.size());

    size_t same = 0;
    while (same < std::min(got.size(), want.size()) && got[same] == want[same]) same++;
    CHECK(same == want.size() && got.size() >= want.size());   // every packet came as the encoder made it, and so did the gaps
    CHECK(v.slotInfo.size() == (size_t)p.slots && v.audioChannels == 2 && !v.newerFormat && v.selected == service);

    // against the music itself: frame n of the decoder is frame n of what went into the encoder, the silence in front included
    const size_t lead = music4DelayFrames(kbps) - 2 * kMusic4Frames, frames = want.size() / 2;
    Music m(service);
    std::vector<float> in(2 * (frames - lead));
    m.read(in.data(), in.size() / 2);
    const size_t from = kOnset + 4800, n = std::min(got.size() / 2 - lead, in.size() / 2) - from - 4800;
    const auto match = [&](long shift) {   // left and right together
        double ab = 0, aa = 0, bb = 0;
        for (size_t i = from; i < from + n; i++) for (int k = 0; k < 2; k++) { const double a = got[2 * (size_t)((long)(i + lead) + shift) + (size_t)k], b = in[2 * i + (size_t)k]; ab += a * b; aa += a * a; bb += b * b; }
        return ab / std::sqrt(aa * bb);
    };
    const double here = match(0);
    const std::vector<float> sound(got.begin() + 2 * (long)lead, got.end());
    const double dl = level(sound, 0, from, n) - level(in, 0, from, n), dr = level(sound, 1, from, n) - level(in, 1, from, n);
    const double high = toneLevel(sound, 0, kHighHz, from, 48000) - toneLevel(in, 0, kHighHz, from, 48000);
    // the app's speaker: the onset, and the level there
    const auto onset = [](const std::vector<float>& a, size_t step) { for (size_t i = 0; i < a.size(); i++) if (std::fabs(a[i]) > 0.1f) return (double)(i / step) / 48000; return -1.0; };
    const size_t step = tap.size() > got.size() * 3 / 4 ? 2 : 1;   // the tap is mono or stereo
    const double at = onset(tap, step), due = onset(got, 2);
    printf("%s, service %d at %d kbit/s%s: match %.4f, level %+.2f / %+.2f dB, 15 kHz %+.2f dB; speaker %.3f s, sound %.3f s; receiver %.1f %% of a core\n", p.name, service, kbps, gone.empty() ? "" : ", superframes lost",
           here, dl, dr, high, at, due, 100 * cpu / (double)superframes / p.superframeSeconds());
    if (gone.empty()) {
        CHECK(here > (kbps >= 72 ? 0.97 : 0.9) && here > match(12) && here > match(-12));
        CHECK(std::fabs(dl) < 0.5 && std::fabs(dr) < 0.5);
        if (kbps >= 72) CHECK(std::fabs(high) < 1.5);
    }
    CHECK(at > 0 && std::fabs(at - due) < 0.05);
    for (int g : gone) {   // superframe g brings the sound of window g - 1 and is heard there
        const size_t a = (size_t)(g - 1) * kMusic4Frames;
        double quietest = 0;
        for (size_t i = a; i + 12000 <= a + kMusic4Frames; i += 12000) quietest = std::min(quietest, level(got, 0, i, 12000));
        printf("  superframe %d: the quietest quarter second in its place has %.1f dB\n", g, quietest);
    }
    if (!gone.empty()) {   // two packets after the last gap it is the sound without loss again
        const std::vector<float> clean = wanted(service, kbps, superframes);
        const size_t back = 2 * (size_t)(gone.back() + 2) * kMusic4Frames;
        double e = 0, w = 0;
        for (size_t i = back; i < std::min(clean.size(), got.size()); i++) { e += (got[i] - clean[i]) * (double)(got[i] - clean[i]); w += (double)clean[i] * clean[i]; }
        printf("  after it: %.1f dB from the sound without loss\n", 10 * std::log10((e + 1e-12) / (w + 1e-12)));
        // Not the same samples: the decoder's fine filler is drawn from a sequence that goes on from packet to packet, so after a loss it is another draw of
        // the same loudness, for good and at every bitrate (measured: -19 dB at 4 and 8, -20 at 16 and 32, -25 at 72 and 128 kbit/s). It must be no more than that.
        const size_t n = (std::min(clean.size(), got.size()) - back) / 2;
        CHECK(w > 0 && e < 0.006 * w && v.lostSuperframes + v.groupsConcealed > 0);
        for (int ch = 0; ch < 2; ch++) CHECK(std::fabs(level(got, ch, back / 2, n) - level(clean, ch, back / 2, n)) < 0.05);
    }
}

void one() {
    for (int kbps : {72, 128})
        for (int protection : {2, 3, 4}) {   // these rates have no medium signal of their own: the page sends the weak one
            const KaalmTxConfig c = config({kbps}, protection);
            CHECK(protection != 3 || (c.protection == 4 && kaalmSignal(c).widthHz() == kaalmSignal(config({kbps}, 4)).widthHz()));
            CHECK(kaalmSignal(c).netKbps == kbps && music4PacketsPerSuperframe(kaalmSignal(c), kbps) == 1);
            listen(c, send(c, 8), 0, kbps, 8);
        }
}
void several() {
    for (const std::vector<int>& kbps : {std::vector<int>{72, 72}, std::vector<int>{72, 16}, std::vector<int>{8, 128}}) {
        const KaalmTxConfig c = config(kbps, 2);
        const Iq iq = send(c, 8);
        for (int s = 0; s < 2; s++) listen(c, iq, s, kbps[(size_t)s], 8);
    }
}
void lost() {
    for (int kbps : {72, 128}) {
        const KaalmTxConfig c = config({kbps}, 2);
        Iq iq = send(c, 12);
        const size_t sf = (size_t)std::llround(kaalmSignal(c).superframeSeconds() * kaalmSignal(c).sampleRate);
        for (int g : {4, 7, 8}) std::fill(iq.begin() + (long)((size_t)g * sf), iq.begin() + (long)((size_t)(g + 1) * sf), dect2::cf32(0, 0));
        listen(c, iq, 0, kbps, 12, {4, 7, 8});
    }
}
void pace(int which = -1) {   // in real time: nothing given up, no gap. which: one of the four runs
    const char* e = std::getenv("KAAL_PACE_SECONDS");
    const double seconds = e ? std::atof(e) : 14;
    struct Run { std::vector<int> kbps; bool live; };
    const std::vector<Run> runs = {{{72}, false}, {{128}, false}, {{72, 72}, false}, {{128}, true}};
    for (size_t i = 0; i < runs.size(); i++) {
        if (which >= 0 && (size_t)which != i) continue;
        const Run& r = runs[i];
        KaalmTxConfig c = config(r.kbps, 2, r.live);
        c.seconds = seconds;
        c.segmentSuperframes = std::max(1, (int)std::lround(kKaalmLiveSegmentSeconds / kaalmSignal(c).superframeSeconds()));   // as the page does
        c.sinkFactory = [] { return std::make_unique<Sink>(nullptr, true); };
        KaalmTxController ctl;
        std::string err;
        const double t0 = now(), c0 = cpuSeconds();
        double first = 0;
        CHECK(ctl.start(c, err));
        while (ctl.running()) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); if (!first && ctl.seconds() > 0) first = now() - t0; }
        const double cpu = cpuSeconds() - c0;
        printf("in real time, %d x %d kbit/s%s: %.1f s sent, %.2f s to the first sample, %llu gaps, %llu packets given up, sender %.0f %% of a core\n", (int)r.kbps.size(), r.kbps[0], r.live ? " from a live input" : "", ctl.seconds(), first,
               (unsigned long long)ctl.underruns(), (unsigned long long)ctl.musicGivenUp(), 100 * cpu / ctl.seconds());
        CHECK(ctl.lastError().empty() && ctl.underruns() == 0 && ctl.musicGivenUp() == 0 && ctl.seconds() >= seconds - 0.01);
        ctl.stop();
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (!kHasMusic4) { printf("kaalapp_highrate: the library has no new sound, nothing to check\n"); return 0; }
    const std::string only = argc > 1 ? argv[1] : "";
    if (only.empty() || only == "one") one();
    if (only.empty() || only == "several") several();
    if (only.empty() || only == "lost") lost();
    if (only.empty() || only == "pace") pace();
    for (int i = 0; i < 4; i++) if (only == "pace" + std::to_string(i)) pace(i);
    if (fails) { printf("kaalapp_highrate: %d FAILED\n", fails); return 1; }
    printf("kaalapp_highrate: all passed\n");
}
