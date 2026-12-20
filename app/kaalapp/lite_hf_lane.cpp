// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "lite_hf_lane.h"
#include "lite_tx.h"   // kLiteSep
#include "dect2/audio/audioout.h"
#include "dect2/dsp/resampler.h"
#include "dect2/narrow/lite_hf.h"
#include "kava.h"
#include <algorithm>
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

struct LiteHfLane::Impl {
    std::mutex in;
    dect2::RationalResampler rs;
    bool usable = false;
    std::vector<dect2::cf32> b48;

    std::mutex work;                        // the receiver and the voice decoders
    std::unique_ptr<lite_hf::Receiver> rx;
    kava_voice_decoder* dec[2] = {nullptr, nullptr};   // 0 Far (K1_2), 1 Clear (K2_4)
    uint64_t fed = 0;
    std::map<int, std::string> chunks;      // of the message being collected
    int msgId = -1, lastIdx = -1, chunkLen = 0;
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
    void fresh() { std::lock_guard<std::mutex> l(work); rx = std::make_unique<lite_hf::Receiver>(); chunks.clear(); msgId = -1; }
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
    void message(const lite_hf::Super& s, int chunkBytes) {
        const int idx = s.sideIdx & 0x7f;
        if (s.msgId != msgId) { chunks.clear(); msgId = s.msgId; lastIdx = -1; }
        chunkLen = chunkBytes;
        std::string c = chunkBytes == 7 ? std::string((const char*)s.side, 7) : std::string(s.area.begin(), s.area.begin() + std::min<size_t>(s.area.size(), (size_t)chunkBytes));
        chunks[idx] = c;
        if (s.sideIdx & 0x80) lastIdx = idx;
        if (lastIdx < 0 || (int)chunks.size() != lastIdx + 1) return;
        std::string m;
        for (int i = 0; i <= lastIdx; i++) { if (!chunks.count(i)) return; m += chunks[i]; }
        while (!m.empty() && m.back() == 0) m.pop_back();
        const size_t sep = m.find(kLiteSep);
        if (sep == std::string::npos) return;
        std::lock_guard<std::mutex> g(mu);
        v.callsign = clean(m.substr(0, sep));
        const std::string t = clean(m.substr(sep + 1));
        v.text = t;
        if (!t.empty() && (v.texts.empty() || v.texts.front() != t)) { v.texts.insert(v.texts.begin(), t); if (v.texts.size() > 5) v.texts.pop_back(); }
    }
    void speak(const std::vector<int16_t>& pcm8) {
        if (pcm8.empty()) return;
        float pk = 0;
        for (int16_t x : pcm8) pk = std::max(pk, std::fabs(x / 32768.f));
        std::function<void(const int16_t*, size_t)> t; float vol; bool mt, si;
        {
            std::lock_guard<std::mutex> g(mu);
            v.level = pk; t = tap; vol = volume; mt = muted; si = silent;
            if (keep) kept.insert(kept.end(), pcm8.begin(), pcm8.end());
        }
        if (!t && si) return;
        std::vector<int16_t> p48(pcm8.size() * 6);
        for (size_t i = 0; i < pcm8.size(); i++) {
            const float a = pcm8[i], b = i + 1 < pcm8.size() ? pcm8[i + 1] : a;
            for (int k = 0; k < 6; k++) p48[i * 6 + (size_t)k] = (int16_t)std::lround(a + (b - a) * k / 6.f);
        }
        if (t) t(p48.data(), p48.size());
        if (si) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); out->setStartThreshold(9600); }
        out->setVolume(vol); out->setMuted(mt);
        if (out->bufferedFrames() > 48000 * 2) out->flush();
        std::vector<float> st(p48.size() * 2);
        for (size_t i = 0; i < p48.size(); i++) st[2 * i] = st[2 * i + 1] = p48[i] / 32768.f;
        out->write(st.data(), (int)p48.size());
    }
    void run(const std::vector<dect2::cf32>& x) {
        std::lock_guard<std::mutex> l(work);
        rx->push(x.data(), x.size());
        fed += x.size();
        for (const lite_hf::Event& e : rx->take()) {
            if (e.kind == lite_hf::Event::Start) {
                std::lock_guard<std::mutex> g(mu);
                v.receiving = true; v.overs++; heardAt = (double)fed / 48000.0;
                for (auto* d : dec) if (d) kava_voice_decoder_reset(d);
                chunks.clear(); msgId = -1;
            } else if (e.kind == lite_hf::Event::End || e.kind == lite_hf::Event::Lost) {
                std::lock_guard<std::mutex> g(mu);
                v.receiving = false; v.level = 0;
            } else if (e.kind == lite_hf::Event::Frame) {
                { std::lock_guard<std::mutex> g(mu); heardAt = (double)fed / 48000.0; v.speed = "Fading HF"; v.snrDb = e.snrDb; }
                if (e.ok) { std::lock_guard<std::mutex> g(mu); v.lastOk = (double)fed / 48000.0; }
                if (e.ok) message(e.s, e.s.voice ? 7 : lite_hf::kFarAreaBytes);
                if (e.ok && !e.s.voice) continue;   // a text burst has no sound
                const int fb = e.far ? 6 : lite_hf::kVoiceBytes;
                kava_voice_decoder* d = decoder(e.far);
                if (!d) continue;
                std::vector<int16_t> pcm((size_t)lite_hf::kVoiceFrames * 320);
                for (int f = 0; f < lite_hf::kVoiceFrames; f++) {
                    if (e.ok && (size_t)(f + 1) * (size_t)fb <= e.s.area.size()) kava_voice_decode(d, KAVA_VOICE_SPEECH, e.s.area.data() + f * fb, (size_t)fb, &pcm[(size_t)f * 320], 0);
                    else kava_voice_decode(d, KAVA_VOICE_SPEECH, nullptr, 0, &pcm[(size_t)f * 320], 0);
                }
                speak(pcm);
            }
        }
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

LiteHfLane::LiteHfLane() : p_(new Impl) {}
LiteHfLane::~LiteHfLane() { p_->stop(); }
void LiteHfLane::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    { std::lock_guard<std::mutex> l(m.qm); m.q.clear(); m.queued = 0; }
    m.b48.clear();
    m.usable = r >= 8000 && m.rs.configure(r, 48000);
    m.rs.reset();
    m.fresh();
}
void LiteHfLane::clear() { std::lock_guard<std::mutex> g(p_->mu); p_->v = LiteView(); p_->heardAt = -1e9; }
void LiteHfLane::setAsync(bool on) {
    Impl& m = *p_;
    if (on == m.async) return;
    if (on) { m.async = true; m.th = std::thread([&m] { m.loop(); }); return; }
    flush(); m.stop(); m.async = false;
}
void LiteHfLane::setPlay(float volume, bool muted, bool silent, std::function<void(const int16_t*, size_t)> tap) {
    std::lock_guard<std::mutex> g(p_->mu);
    p_->volume = volume; p_->muted = muted; p_->silent = silent; p_->tap = std::move(tap);
}
void LiteHfLane::feed(const std::complex<float>* iq, size_t n) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> li(m.in);
    if (!m.usable) return;
    if (m.rs.passthrough()) m.b48.insert(m.b48.end(), iq, iq + n); else m.rs.process(iq, n, m.b48);
    if (m.b48.size() < 2400) return;
    std::vector<dect2::cf32> x; x.swap(m.b48);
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
void LiteHfLane::flush() {
    Impl& m = *p_;
    if (!m.async) return;
    std::unique_lock<std::mutex> l(m.qm);
    m.idle.wait(l, [&] { return m.q.empty() && !m.busy; });
}
LiteView LiteHfLane::view() const {
    std::lock_guard<std::mutex> g(p_->mu);
    LiteView v = p_->v;
    v.on = p_->now - p_->heardAt <= kHoldSec;
    v.lastHeard = p_->heardAt;
    if (!v.on) v.speed.clear();
    return v;
}
void LiteHfLane::keepVoice(bool on) { std::lock_guard<std::mutex> g(p_->mu); p_->keep = on; }
std::vector<int16_t> LiteHfLane::takeVoice() { std::lock_guard<std::mutex> g(p_->mu); std::vector<int16_t> o; o.swap(p_->kept); return o; }

}  // namespace kaalapp