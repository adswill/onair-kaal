// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "lite_tx.h"
#include "kava.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace kaalapp {
using namespace dect2::narrow;

namespace {
constexpr int kPerBlock = lite::kVoiceFrames * lite::kSupersPerBlock;   // 54 frames of 40 ms
constexpr int kFrameSamples = 320;                                       // 8 kHz
constexpr float kGain = 0.28f;                                             // set from the peak of the modem's signal (see lite_tx test)
constexpr int kTaps = 49;

// 48 kHz -> 8 kHz: a windowed sinc low-pass at 3.6 kHz, then every 6th sample
struct Decimator {
    float h[kTaps];
    float z[kTaps] = {};
    int phase = 0;
    Decimator() {
        double sum = 0;
        for (int i = 0; i < kTaps; i++) {
            const double t = i - (kTaps - 1) / 2.0, fc = 3600.0 / 48000.0;
            const double s = t == 0 ? 2 * fc : std::sin(2 * M_PI * fc * t) / (M_PI * t);
            h[i] = (float)(s * (0.54 - 0.46 * std::cos(2 * M_PI * i / (kTaps - 1))));
            sum += h[i];
        }
        for (float& v : h) v = (float)(v / sum);
    }
    void run(const float* x, size_t n, std::vector<int16_t>& out) {
        for (size_t i = 0; i < n; i++) {
            for (int k = kTaps - 1; k > 0; k--) z[k] = z[k - 1];
            z[0] = x ? x[i] : 0.f;
            if (++phase == 6) {
                phase = 0;
                float a = 0;
                for (int k = 0; k < kTaps; k++) a += h[k] * z[k];
                out.push_back((int16_t)std::lround(std::max(-1.f, std::min(1.f, a)) * 32767.f));
            }
        }
    }
};
}  // namespace

struct LiteTx::Impl {
    bool far;
    int fb;
    kava_voice_config vc;
    kava_voice_encoder* enc = nullptr;
    Decimator dec;
    std::vector<int16_t> pcm;                         // 8 kHz, not yet a frame
    std::deque<std::vector<uint8_t>> frames;
    std::unique_ptr<lite::Modulator> mod;
    std::deque<dect2::narrow::cf> out;
    bool ptt = false, over = false;                   // over: voice over in progress
    bool burst = false, started = false;
    uint8_t seq = 0, msgId = 0, sideAt = 0;
    mutable std::mutex mu;                            // setters from the window thread
    std::string callsign, text, queued;
    bool haveQueued = false;
    float level = 0;

    explicit Impl(bool f) : far(f), fb(f ? 6 : lite::kVoiceBytes) {
        if (kava_abi_version() != KAVA_ABI_VERSION) throw std::runtime_error("KAVA: wrong library version");
        kava_voice_config_init(&vc);
        vc.sample_rate = 8000; vc.frame_ms = 40; vc.profile = far ? KAVA_VOICE_K1_2 : KAVA_VOICE_K2_4; vc.dtx = 0;
        kava_voice_info vi;
        if (kava_voice_get_info(&vc, &vi) != KAVA_OK || vi.payload_bytes != fb || vi.frame_samples != kFrameSamples) throw std::runtime_error("KAVA: the Lite voice profile is not there");
        enc = kava_voice_encoder_create(&vc);
        if (!enc) throw std::runtime_error("KAVA: cannot create the voice encoder");
    }
    ~Impl() { if (enc) kava_voice_encoder_destroy(enc); }

    std::string message() const { return callsign + kLiteSep + text; }
    void push(const std::vector<dect2::narrow::cf>& x) { for (const auto& v : x) out.push_back(v * kGain); }

    void encodeFrame(const int16_t* p) {
        uint8_t o[64]; size_t len = 0;
        kava_voice_encode(enc, p, o, sizeof o, &len);
        std::vector<uint8_t> f(o, o + std::min<size_t>(len, (size_t)fb));
        f.resize((size_t)fb, 0);
        frames.push_back(std::move(f));
    }
    // one block of 54 frames; end: the last Super closes the over
    void voiceBlock(bool end) {
        std::string msg; { std::lock_guard<std::mutex> l(mu); msg = message(); }
        const size_t chunks = std::max<size_t>(1, (msg.size() + 6) / 7);
        std::vector<lite::Super> sv((size_t)lite::kSupersPerBlock);
        for (size_t k = 0; k < sv.size(); k++) {
            lite::Super& s = sv[k];
            s.far = far; s.voice = true; s.msgId = msgId; s.seq = seq++; s.end = end && k + 1 == sv.size();
            const size_t ci = sideAt++ % chunks;
            for (size_t i = 0; i < 7; i++) if (ci * 7 + i < msg.size()) s.side[i] = (uint8_t)msg[ci * 7 + i];
            s.sideIdx = (uint8_t)(ci | (ci + 1 == chunks ? 0x80 : 0));
            for (int f = 0; f < lite::kVoiceFrames; f++) { s.area.insert(s.area.end(), frames.front().begin(), frames.front().end()); frames.pop_front(); }
            s.area.resize(far ? lite::kFarAreaBytes : lite::kAreaBytes);
        }
        if (!started) { out.insert(out.end(), 24000, dect2::narrow::cf(0, 0)); push(mod->start()); started = true; }   // the preamble goes with the first block; 0.5 s of slack keeps later blocks on time
        push(mod->block(sv));
    }
    void startOver() {
        mod = std::make_unique<lite::Modulator>();
        started = false;
        kava_voice_encoder_reset(enc);
        dec = Decimator();
        pcm.clear(); frames.clear();
        seq = 0; sideAt = 0;
        { std::lock_guard<std::mutex> l(mu); msgId = (uint8_t)((msgId + 1) & 63); }
        over = true;
    }
    void endOver() {
        // the part of a frame that is still waiting, then silence to fill the block; at least one block carries the end
        if (!pcm.empty()) { pcm.resize(kFrameSamples, 0); encodeFrame(pcm.data()); pcm.clear(); }
        const std::vector<int16_t> sil(kFrameSamples, 0);
        do { while (frames.size() < (size_t)kPerBlock) encodeFrame(sil.data()); voiceBlock(true); } while (!frames.empty());
        push(mod->finish());
        over = false;
    }
    void textBurst(const std::string& t) {
        std::string msg;
        { std::lock_guard<std::mutex> l(mu); msg = callsign + kLiteSep + t; msgId = (uint8_t)((msgId + 1) & 63); }
        constexpr size_t per = lite::kFarAreaBytes;
        msg.resize(std::min<size_t>(msg.size(), per * 3));
        const size_t chunks = std::max<size_t>(1, (msg.size() + per - 1) / per);
        mod = std::make_unique<lite::Modulator>();
        push(mod->start());
        std::vector<lite::Super> sv((size_t)lite::kSupersPerBlock);
        for (size_t k = 0; k < sv.size(); k++) {
            lite::Super& s = sv[k];
            s.far = true; s.voice = false; s.msgId = msgId; s.seq = (uint8_t)k; s.end = k + 1 == sv.size();
            const size_t ci = k % chunks;
            for (size_t i = 0; i < per && ci * per + i < msg.size(); i++) s.area.push_back((uint8_t)msg[ci * per + i]);
            s.area.resize(per);
            s.sideIdx = (uint8_t)(ci | (ci + 1 == chunks ? 0x80 : 0));
        }
        push(mod->block(sv));
        push(mod->finish());
    }
};

LiteTx::LiteTx(bool far) : p_(new Impl(far)) {}
LiteTx::~LiteTx() = default;
void LiteTx::setPtt(bool on) { p_->ptt = on; }
void LiteTx::setCallsign(const std::string& c) { std::lock_guard<std::mutex> l(p_->mu); p_->callsign = c.substr(0, 12); }
void LiteTx::setText(const std::string& t) { std::lock_guard<std::mutex> l(p_->mu); if (t != p_->text) { p_->text = t.substr(0, kLiteMaxText); p_->msgId = (uint8_t)((p_->msgId + 1) & 63); } }
void LiteTx::sendText(const std::string& t) { std::lock_guard<std::mutex> l(p_->mu); p_->queued = t.substr(0, kLiteMaxText); p_->haveQueued = true; }
bool LiteTx::inOver() const { return p_->over || p_->burst || !p_->out.empty(); }
float LiteTx::micLevel() const { return p_->level; }

std::vector<cf> LiteTx::step(size_t n, const float* mic) {
    Impl& m = *p_;
    float pk = 0;
    if (mic) for (size_t i = 0; i < n; i++) pk = std::max(pk, std::fabs(mic[i]));
    m.level = pk;
    const bool ptt = m.ptt;
    if (ptt && !m.over && !m.burst) {
        // a burst waiting is dropped: the voice goes first
        m.startOver();
    }
    if (m.over) {
        std::vector<int16_t> p;
        m.dec.run(ptt ? mic : nullptr, n, p);
        if (!ptt && !mic) {}
        m.pcm.insert(m.pcm.end(), p.begin(), p.end());
        size_t at = 0;
        while (m.pcm.size() - at >= (size_t)kFrameSamples) { m.encodeFrame(&m.pcm[at]); at += kFrameSamples; }
        m.pcm.erase(m.pcm.begin(), m.pcm.begin() + (long)at);
        while (m.frames.size() >= (size_t)kPerBlock) m.voiceBlock(false);
        if (!ptt) m.endOver();
    } else if (!ptt) {
        bool have = false; std::string t;
        { std::lock_guard<std::mutex> l(m.mu); have = m.haveQueued; if (have) { t = m.queued; m.haveQueued = false; } }
        if (have && m.out.empty()) m.textBurst(t);
        else if (have) { std::lock_guard<std::mutex> l(m.mu); m.queued = t; m.haveQueued = true; }
    }
    std::vector<cf> o(n, cf(0, 0));
    for (size_t i = 0; i < n && !m.out.empty(); i++) { o[i] = m.out.front(); m.out.pop_front(); }
    return o;
}

}  // namespace kaalapp
