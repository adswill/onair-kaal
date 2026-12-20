// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "lite_lane.h"
#include "lite_tx.h"
#include "dect2/audio/audioout.h"
#include "dect2/dsp/resampler.h"
#include "dect2/narrow/lite.h"
#include "kava.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace kaalapp {
using namespace dect2::narrow;

constexpr double kHoldSec = 20.0;           // after an over the view still says so
constexpr size_t kMaxQueued = 48000 * 20;
constexpr size_t kPiece = 480;              // radio samples handled at a time (10 ms at 48 kHz)
constexpr double kJitterSec = 0.020;        // the jitter buffer of the first frame of an over; later frames follow the one before
constexpr int kTextChunk = lite::kFarData;  // bytes of a text burst's chunk (24)

struct LiteLane::Impl {
    std::mutex in;
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex work;                        // the receiver and the voice decoders
    std::unique_ptr<lite::Receiver> rx;
    kava_voice_decoder* dec[2] = {nullptr, nullptr};   // 0 Far (K1_2), 1 Clear (K2_4)
    uint64_t fed = 0;
    lite::SideReader side;                  // the message of the over's voice frames
    std::map<int, std::string> chunks;      // of a text burst
    int lastIdx = -1;
    bool firstFrame = true;                 // the next voice frame is the first of an over
    double playEnd = -1e9;                  // clock time the scheduled sound ends
    std::function<double()> clock;
    std::function<void(double, size_t, bool)> hook;
    std::unique_ptr<dect2::AudioOut> out;

    mutable std::mutex mu;
    LiteView v;
    double heardAt = -1e9, now = 0;
    float volume = 0.8f; bool muted = false, silent = true;
    std::function<void(const int16_t*, size_t)> tap;
    bool keep = false;
    std::vector<int16_t> kept;

    std::mutex qm;
    std::condition_variable cv, idle;
    std::deque<std::vector<dect2::cf32>> q;
    size_t queued = 0;
    bool busy = false, quit = false, async = false;
    std::thread th;

    Impl() { fresh(); }
    ~Impl() { for (auto* d : dec) if (d) kava_voice_decoder_destroy(d); }
    // both voice decoders made and run once now: the first frame of the first over then needs no set-up (a cold decoder cost about 50 ms)
    void warmDecoders() {
        // the channel-estimate matrices (shared by the process, about 1 s of work): built once on a thread of their own, so opening a receiver
        // never waits for them (a KA Link "open" must answer within 5 s on a slow machine); a frame that needs one before then builds it itself
        struct Warmer { std::thread t{[] { lite::Receiver::warm(); }}; ~Warmer() { if (t.joinable()) t.join(); } };
        static Warmer warmer;   // started by the first receiver, joined when the program ends
        std::lock_guard<std::mutex> l(work);
        std::vector<int16_t> pcm(320);
        for (int far = 0; far < 2; far++)
            if (kava_voice_decoder* d = decoder(far == 0)) {
                for (int i = 0; i < 4; i++) kava_voice_decode(d, KAVA_VOICE_SPEECH, nullptr, 0, pcm.data(), 0);
                kava_voice_decoder_reset(d);
            }
    }
    void fresh() { std::lock_guard<std::mutex> l(work); rx = std::make_unique<lite::Receiver>(); resetOver(); playEnd = -1e9; }
    void resetOver() { side.reset(); chunks.clear(); lastIdx = -1; firstFrame = true; }
    double clockNow() const {
        if (clock) return clock();
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
    kava_voice_decoder* decoder(bool far) {
        kava_voice_decoder*& d = dec[far ? 0 : 1];
        if (!d) {
            kava_voice_config vc; kava_voice_config_init(&vc);
            vc.sample_rate = 8000; vc.frame_ms = 40; vc.profile = far ? KAVA_VOICE_K1_2 : KAVA_VOICE_K2_4; vc.dtx = 0;
            d = kava_voice_decoder_create(&vc);
        }
        return d;
    }
    static std::string clean(const std::string& t) { std::string o; for (unsigned char c : t) if ((c >= 32 && c != 127) || c == '\n' || c >= 128) o += (char)c; return o; }
    void publish(std::string m) {
        while (!m.empty() && m.back() == 0) m.pop_back();
        const size_t sep = m.find(kLiteSep);
        if (sep == std::string::npos) return;
        std::lock_guard<std::mutex> g(mu);
        v.callsign = clean(m.substr(0, sep));
        const std::string t = clean(m.substr(sep + 1));
        v.text = t;
        if (!t.empty() && (v.texts.empty() || v.texts.front() != t)) { v.texts.insert(v.texts.begin(), t); if (v.texts.size() > 5) v.texts.pop_back(); }
    }
    void textChunk(const lite::Frame& f) {
        const int idx = f.side & 0x7f;
        chunks[idx] = std::string((const char*)f.data.data(), std::min<size_t>(f.data.size(), (size_t)kTextChunk));
        if (f.side & 0x80) lastIdx = idx;
        if (lastIdx < 0 || (int)chunks.size() != lastIdx + 1) return;
        std::string m;
        for (int i = 0; i <= lastIdx; i++) { auto it = chunks.find(i); if (it == chunks.end()) return; m += it->second; }
        publish(m);
    }
    // 8 kHz voice of one frame: scheduled at max(end of the sound before, now + 20 ms for the first frame of an over / now), written at once
    void speak(const std::vector<int16_t>& pcm8) {
        if (pcm8.empty()) return;
        const double t = clockNow();
        double at = std::max(playEnd, firstFrame ? t + kJitterSec : t);
        const bool first = firstFrame;
        firstFrame = false;
        const size_t n48 = pcm8.size() * 6;
        playEnd = at + (double)n48 / 48000.0;
        float pk = 0;
        for (int16_t x : pcm8) pk = std::max(pk, std::fabs(x / 32768.f));
        std::function<void(const int16_t*, size_t)> tp; float vol; bool mt, si;
        {
            std::lock_guard<std::mutex> g(mu);
            v.level = pk; tp = tap; vol = volume; mt = muted; si = silent;
            if (keep) kept.insert(kept.end(), pcm8.begin(), pcm8.end());
        }
        if (hook) hook(at, n48, first);
        if (!tp && si) return;
        std::vector<int16_t> p48(n48);
        for (size_t i = 0; i < pcm8.size(); i++) {
            const float a = pcm8[i], b = i + 1 < pcm8.size() ? pcm8[i + 1] : a;
            for (int k = 0; k < 6; k++) p48[i * 6 + (size_t)k] = (int16_t)std::lround(a + (b - a) * k / 6.f);
        }
        if (tp) tp(p48.data(), p48.size());
        if (si) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); }
        out->setStartThreshold(960);
        out->setVolume(vol); out->setMuted(mt);
        if (out->bufferedFrames() > 48000) out->flush();
        const size_t o = first ? (size_t)std::lround(kJitterSec * 48000) : 0;   // the jitter buffer of an over's first frame: silence in front
        std::vector<float> st((n48 + o) * 2, 0.f);
        for (size_t i = 0; i < n48; i++) st[2 * (o + i)] = st[2 * (o + i) + 1] = p48[i] / 32768.f;
        out->write(st.data(), (int)(st.size() / 2));
    }
    void frame(const lite::Event& e) {
        { std::lock_guard<std::mutex> g(mu); heardAt = (double)fed / 48000.0; v.speed = e.far ? "Far" : "Clear"; v.snrDb = e.snrDb; }
        if (e.ok) {
            { std::lock_guard<std::mutex> g(mu); v.lastOk = (double)fed / 48000.0; }
            if (e.f.voice) { if (side.push(e.f.seq, e.f.side)) publish(side.message()); }
            else { textChunk(e.f); return; }   // a text burst has no sound
        }
        const int fb = e.far ? lite::kFarBytes : lite::kClearBytes;
        kava_voice_decoder* d = decoder(e.far);
        if (!d) return;
        std::vector<int16_t> pcm((size_t)lite::kVoicePerFrame * 320);
        for (int f = 0; f < lite::kVoicePerFrame; f++) {
            if (e.ok && (size_t)(f + 1) * (size_t)fb <= e.f.data.size()) kava_voice_decode(d, KAVA_VOICE_SPEECH, e.f.data.data() + f * fb, (size_t)fb, &pcm[(size_t)f * 320], 0);
            else kava_voice_decode(d, KAVA_VOICE_SPEECH, nullptr, 0, &pcm[(size_t)f * 320], 0);   // lost: concealed, never a gap
        }
        speak(pcm);
    }
    void piece(const dect2::cf32* x, size_t n) {
        rx->push(x, n);
        fed += n;
        for (const lite::Event& e : rx->take()) {
            if (e.kind == lite::Event::Start) {
                std::lock_guard<std::mutex> g(mu);
                v.receiving = true; v.overs++; heardAt = (double)fed / 48000.0;
                for (auto* d : dec) if (d) kava_voice_decoder_reset(d);
                resetOver();
            } else if (e.kind == lite::Event::End || e.kind == lite::Event::Lost) {
                std::lock_guard<std::mutex> g(mu);
                v.receiving = false; v.level = 0;
            } else if (e.kind == lite::Event::Frame) frame(e);
        }
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        for (size_t at = 0; at < x.size(); at += kPiece) piece(&x[at], std::min(kPiece, x.size() - at));
        std::lock_guard<std::mutex> g(mu);
        now = (double)fed / 48000.0;
    }
    void loop() {
        std::unique_lock<std::mutex> l(qm);
        for (;;) {
            cv.wait(l, [&] { return quit || !q.empty(); });
            if (quit) return;
            std::vector<dect2::cf32> x = std::move(q.front());
            q.pop_front(); queued -= x.size(); busy = true;
            l.unlock(); run(x); l.lock();
            busy = false; idle.notify_all();
        }
    }
    void stop() {
        { std::lock_guard<std::mutex> l(qm); quit = true; }
        cv.notify_all();
        if (th.joinable()) th.join();
        quit = false;
    }
};

LiteLane::LiteLane() : p_(new Impl) {}
LiteLane::~LiteLane() { p_->stop(); }
void LiteLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
    m.warmDecoders();
}
void LiteLane::clear() { std::lock_guard<std::mutex> g(p_->mu); p_->v = LiteView(); p_->heardAt = -1e9; }
void LiteLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush(); m.stop(); m.async = false;
}
void LiteLane::setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap) {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->volume = volume; p_->muted = muted; p_->silent = silent; p_->tap = std::move(tap);
}
void LiteLane::setClock(std::function<double()> c) { std::lock_guard<std::mutex> l(p_->work); p_->clock = std::move(c); }
void LiteLane::setPlayHook(std::function<void(double, size_t, bool)> h) { std::lock_guard<std::mutex> l(p_->work); p_->hook = std::move(h); }
void LiteLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    if (!m.usable) return;
    if (m.rs.passthrough()) m.b48.insert(m.b48.end(), iq, iq + n); else m.rs.process(iq, n, m.b48);
    const size_t whole = m.b48.size() / kPiece * kPiece;   // whole 10 ms pieces go on at once, the rest waits for the next call
    if (!whole) return;
    std::vector<dect2::cf32> x(m.b48.begin(), m.b48.begin() + (long)whole);
    m.b48.erase(m.b48.begin(), m.b48.begin() + (long)whole);
    if (!m.async) { m.run(x); return; }
    bool late = false;
    {
        std::lock_guard<std::mutex> l(m.qm);
        if (m.queued > kMaxQueued) { m.q.clear(); m.queued = 0; late = true; }
        m.queued += x.size(); m.q.push_back(std::move(x));
    }
    if (late) m.fresh();
    m.cv.notify_one();
}
void LiteLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
LiteView LiteLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    LiteView v = p_->v;
    v.on = p_->now - p_->heardAt <= kHoldSec;
    v.lastHeard = p_->heardAt;
    if (!v.on) v.speed.clear();
    return v;
}
void LiteLane::keepVoice(bool on) { std::lock_guard<std::mutex> g(p_->mu); p_->keep = on; }
std::vector<int16_t> LiteLane::takeVoice() { std::lock_guard<std::mutex> g(p_->mu); std::vector<int16_t> o; o.swap(p_->kept); return o; }

}  // namespace kaalapp
