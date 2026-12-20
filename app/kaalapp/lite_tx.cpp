// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "lite_tx.h"
#include "kava.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace kaalapp {
using namespace dect2::narrow;

namespace {
constexpr int kPerFrame = lite::kVoicePerFrame;                          // KAVA frames of 40 ms in one modem frame
constexpr int kLeadReps = 46;   // preamble repeats: 46 x 192 + 920 = 9752 samples before the first frame. Its voice is ready 7680 samples after PTT, the rest is slack: 6 frames + a sync pair are exactly 6 x 7680 voice samples, so the slack falls by 320 a frame (1600 in 5 frames) and must still cover the mic's jitter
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
    std::deque<std::vector<uint8_t>> frames;          // KAVA frames waiting for a modem frame
    std::unique_ptr<lite::Modulator> mod;
    std::deque<dect2::narrow::cf> out;                // signal made but not yet handed out
    bool ptt = false, over = false, burstOut = false;   // over: voice over in progress; burstOut: a text burst is (or was) in out
    uint8_t seq = 0, msgId = 0;
    mutable std::mutex mu;                            // setters from the window thread
    std::string callsign, text, queued;
    bool haveQueued = false;
    float level = 0;

    explicit Impl(bool f) : far(f), fb(f ? lite::kFarBytes : lite::kClearBytes) {
        kava_voice_config_init(&vc);
        vc.sample_rate = 8000; vc.frame_ms = 40; vc.profile = far ? KAVA_VOICE_K1_2 : KAVA_VOICE_K2_4; vc.dtx = 0;
        kava_voice_info vi;
        if (kava_voice_get_info(&vc, &vi) != KAVA_OK || vi.payload_bytes != fb || vi.frame_samples != kFrameSamples) throw std::runtime_error("KAVA: the Lite voice profile is not there");
        enc = kava_voice_encoder_create(&vc);
        if (!enc) throw std::runtime_error("KAVA: cannot create the voice encoder");
    }
    ~Impl() { if (enc) kava_voice_encoder_destroy(enc); }

    std::string message() const { return (callsign + kLiteSep + text).substr(0, 60); }
    void push(const std::vector<dect2::narrow::cf>& x) { for (const auto& v : x) out.push_back(v * kGain); }

    void encodeFrame(const int16_t* p) {
        uint8_t o[64]; size_t len = 0;
        kava_voice_encode(enc, p, o, sizeof o, &len);
        std::vector<uint8_t> f(o, o + std::min<size_t>(len, (size_t)fb));
        f.resize((size_t)fb, 0);
        frames.push_back(std::move(f));
    }
    // every complete group of 4 KAVA frames goes out as one modem frame; end: the last one closes the over
    void sendFrames(bool end) {
        std::string msg; { std::lock_guard<std::mutex> l(mu); msg = message(); }
        while (frames.size() >= (size_t)kPerFrame) {
            lite::Frame f;
            f.voice = true; f.far = far; f.seq = (uint8_t)(seq++ & 63); f.end = end && frames.size() == (size_t)kPerFrame;
            f.side = lite::sideByte(msg, msgId & 15, f.seq);
            for (int k = 0; k < kPerFrame; k++) { f.data.insert(f.data.end(), frames.front().begin(), frames.front().end()); frames.pop_front(); }
            push(mod->frame(f));
        }
    }
    void startOver() {
        if (burstOut) { out.clear(); burstOut = false; }   // the voice goes first
        mod = std::make_unique<lite::Modulator>();
        kava_voice_encoder_reset(enc);
        dec = Decimator();
        pcm.clear(); frames.clear();
        seq = 0;
        { std::lock_guard<std::mutex> l(mu); msgId = (uint8_t)((msgId + 1) & 15); }
        push(mod->start(far, kLeadReps));   // on the air at once: the first voice frame is not ready for 160 ms
        over = true;
    }
    void endOver() {
        // the part of a KAVA frame that is still waiting, then silence to fill the modem frame; at least one frame carries the end flag
        const std::vector<int16_t> sil(kFrameSamples, 0);
        if (!pcm.empty()) { pcm.resize(kFrameSamples, 0); encodeFrame(pcm.data()); pcm.clear(); }
        while (frames.size() % kPerFrame != 0 || frames.empty()) encodeFrame(sil.data());
        sendFrames(true);
        push(mod->finish());
        over = false;
    }
    void textBurst(const std::string& t) {
        std::string msg;
        { std::lock_guard<std::mutex> l(mu); msg = callsign + kLiteSep + t; msgId = (uint8_t)((msgId + 1) & 15); }
        constexpr size_t per = lite::kFarData;
        msg.resize(std::min<size_t>(msg.size(), 9 * per));
        const size_t chunks = std::max<size_t>(1, (msg.size() + per - 1) / per);
        mod = std::make_unique<lite::Modulator>();
        push(mod->start(true));
        for (int pass = 0; pass < 2; pass++)   // twice: a lost frame is made up by the second round
            for (size_t ci = 0; ci < chunks; ci++) {
                lite::Frame f;
                f.voice = false; f.far = true; f.seq = (uint8_t)(seq++ & 63); f.end = pass == 1 && ci + 1 == chunks;
                f.side = (uint8_t)(ci | (ci + 1 == chunks ? 0x80 : 0));
                for (size_t i = 0; i < per && ci * per + i < msg.size(); i++) f.data.push_back((uint8_t)msg[ci * per + i]);
                f.data.resize(per, 0);
                push(mod->frame(f));
            }
        push(mod->finish());
        burstOut = true;
    }
};

// Everything the first key would otherwise set up on the spot (the modulator's tables, the voice encoder's first frame, the decimator, the
// buffers) is used once here, at Start, on a throwaway over and a throwaway text burst: the first press is as quick as the others.
void LiteTx::warm() {
    Impl& m = *p_;
    std::vector<float> noise(960);
    uint32_t s = 12345;
    for (float& v : noise) { s = s * 1664525u + 1013904223u; v = 0.2f * ((float)(s >> 8) / 8388608.f - 1.f); }
    m.ptt = true;
    for (int i = 0; i < 12; i++) step(noise.size(), noise.data());   // 240 ms: the preamble and one whole modem frame
    m.ptt = false;
    step(noise.size(), nullptr);                                       // the end of the over
    m.textBurst("warm");
    m.out.clear();
    m.over = false; m.burstOut = false;
    m.ptt = false; m.haveQueued = false; m.level = 0;
    m.seq = 0; m.msgId = 0;
    m.pcm.clear(); m.frames.clear();
    m.dec = Decimator();
    kava_voice_encoder_reset(m.enc);
    m.mod.reset();
}
LiteTx::LiteTx(bool far) : p_(new Impl(far)) { warm(); }
LiteTx::~LiteTx() = default;
void LiteTx::setPtt(bool on) { p_->ptt = on; }
void LiteTx::setCallsign(const std::string& c) { std::lock_guard<std::mutex> l(p_->mu); p_->callsign = c.substr(0, 12); }
void LiteTx::setText(const std::string& t) { std::lock_guard<std::mutex> l(p_->mu); if (t != p_->text) { p_->text = t.substr(0, kLiteMaxText); p_->msgId = (uint8_t)((p_->msgId + 1) & 15); } }
void LiteTx::sendText(const std::string& t) { std::lock_guard<std::mutex> l(p_->mu); p_->queued = t.substr(0, kLiteMaxBurst); p_->haveQueued = true; }
bool LiteTx::inOver() const { return p_->over || !p_->out.empty(); }
float LiteTx::micLevel() const { return p_->level; }

std::vector<cf> LiteTx::step(size_t n, const float* mic) {
    Impl& m = *p_;
    float pk = 0;
    if (mic) for (size_t i = 0; i < n; i++) pk = std::max(pk, std::fabs(mic[i]));
    m.level = pk;
    const bool ptt = m.ptt;
    if (ptt && !m.over) m.startOver();
    if (m.over) {
        std::vector<int16_t> p;
        m.dec.run(ptt ? mic : nullptr, n, p);
        m.pcm.insert(m.pcm.end(), p.begin(), p.end());
        size_t at = 0;
        while (m.pcm.size() - at >= (size_t)kFrameSamples) { m.encodeFrame(&m.pcm[at]); at += kFrameSamples; }
        m.pcm.erase(m.pcm.begin(), m.pcm.begin() + (long)at);
        if (ptt) m.sendFrames(false); else m.endOver();
    } else {
        bool have = false; std::string t;
        { std::lock_guard<std::mutex> l(m.mu); have = m.haveQueued; if (have) { t = m.queued; m.haveQueued = false; } }
        if (have && m.out.empty()) m.textBurst(t);
        else if (have) { std::lock_guard<std::mutex> l(m.mu); m.queued = t; m.haveQueued = true; }
    }
    if (m.out.empty()) m.burstOut = false;
    std::vector<cf> o(n, cf(0, 0));
    for (size_t i = 0; i < n && !m.out.empty(); i++) { o[i] = m.out.front(); m.out.pop_front(); }
    return o;
}

}  // namespace kaalapp
