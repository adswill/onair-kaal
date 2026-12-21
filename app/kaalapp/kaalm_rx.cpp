// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "kaalm_rx.h"
#include "kaalm_rx_channel.h"
#include "kaalm_tx.h"
#include "dect2/audio/audioout.h"
#include "dect2/common/window.h"
#include "dect2/common/incognito.h"
#include "dect2/dsp/resampler.h"
#include "dect2/kaalm/receiver.h"
#include "dect2/kaalm/rxprof.h"
#include "lock_debug.h"
#include "sound_reserve.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>
#include <thread>

// localtime() shares one buffer between threads: use the thread-safe forms
static std::tm localTm(std::time_t t) {
    std::tm lt{};
#ifdef _WIN32
    localtime_s(&lt, &t);
#else
    localtime_r(&t, &lt);
#endif
    return lt;
}

#include "dect2/kaalm/m2_kava.h"

namespace kaalapp {

using dect2::kaalm::KaalmReceiver;
using dect2::kaalm::ProfileId;

// ---- WAV ----
static void le32(unsigned char* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (unsigned char)(v >> (8 * i)); }
static void le16(unsigned char* p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }

bool WavWriter::open(const std::string& path, int channels, int rate) {
    close();
    f_ = dect2::saveFopen(path.c_str(), "wb");
    if (!f_) return false;
    ch_ = channels; frames_ = 0;
    unsigned char h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0};
    le16(h + 22, (uint16_t)channels); le32(h + 24, (uint32_t)rate); le32(h + 28, (uint32_t)(rate * channels * 2));
    le16(h + 32, (uint16_t)(channels * 2)); le16(h + 34, 16);
    std::memcpy(h + 36, "data", 4);
    std::fwrite(h, 1, 44, f_);
    return true;
}

void WavWriter::write(const float* x, size_t n) {
    if (!f_) return;
    std::vector<unsigned char> b(n * 2);
    for (size_t i = 0; i < n; i++) {
        const long v = std::lround(std::max(-1.f, std::min(1.f, x[i])) * 32767.f);
        le16(&b[2 * i], (uint16_t)(int16_t)v);
    }
    std::fwrite(b.data(), 1, b.size(), f_);
    frames_ += n / (size_t)ch_;
}

void WavWriter::takeBack(uint64_t n) {
    if (!f_) return;
    n = std::min(n, frames_);
    frames_ -= n;
    std::fseek(f_, -(long)(n * (uint64_t)ch_ * 2), SEEK_CUR);   // as many are written again at once
}

void WavWriter::close() {
    if (!f_) return;
    unsigned char t[4];
    const uint32_t bytes = (uint32_t)(frames_ * (uint64_t)ch_ * 2);
    std::fseek(f_, 4, SEEK_SET); le32(t, 36 + bytes); std::fwrite(t, 1, 4, f_);
    std::fseek(f_, 40, SEEK_SET); le32(t, bytes); std::fwrite(t, 1, 4, f_);
    std::fclose(f_);
    f_ = nullptr;
}

// ---- the engine adapter: the only place that knows the receiver class ----
namespace {
struct Engine {
    std::unique_ptr<KaalmReceiver> rx;
    Engine(ProfileId id, int sampleRate) : rx(new KaalmReceiver(id, sampleRate)) { rx->setBackupCodec(dect2::kaalm::kavaBackupCodec()); }
    void select(int s) { rx->selectSlot(s); }
    void retuned(double d) { rx->retuned(d); }
    void reset() { rx->reset(); }
    double channelHz() const { return rx->profile().channelHz(); }
    void feedBaseband(const std::complex<float>* iq, size_t n) { rx->feedBaseband(iq, n); }
    std::vector<std::vector<uint8_t>> data(int slot) { return rx->takeData(slot); }
    std::vector<float> audio() { return rx->takeAudio(); }
    int channels() const { return rx->audioChannels(); }
    int channels(int slot) const { return rx->audioChannels(slot); }
    const dect2::kaalm::KaalmStatus& status() const { return rx->status(); }
    dect2::kaalm::StationMetadata metadata() const { return rx->metadata(); }
    Constellations points() const { return rx->constellation(); }
    dect2::kaalm::StationMetadata metadata(int slot) const { return rx->metadata(slot); }
    std::vector<dect2::kaalm::Picture> pictures() const { return rx->pictures(); }
    size_t pictureCount() const { return rx->pictureCount(); }
    dect2::kaalm::GuideView guide(int slot) const { return rx->guide(slot); }
    const dect2::kaalm::BroadcastProfile& profile() const { return rx->profile(); }
    dect2::kaalm::SkipState skipState() const { return rx->skipState(); }
    bool skip(std::vector<float>* unplayed) { return rx->skip(unplayed); }
    bool backToLive(std::vector<float>* unplayed) { return rx->backToLive(unplayed); }
};

// "2 x 24 kbit/s, 18.75 kHz wide, 48 kHz rate": the width and the rate come from the profile table
std::string trimmed(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f", v);
    std::string t = b;
    while (!t.empty() && t.back() == '0') t.pop_back();
    if (!t.empty() && t.back() == '.') t.pop_back();
    return t;
}
std::string profileText(const dect2::kaalm::BroadcastProfile& p) {
    if (p.autoLayers) {
        const double a = dect2::kaalm::profileInfo(dect2::kaalm::codecConfigFor(p, 1)).groupBytes * 0.2;
        char b[96];
        std::snprintf(b, sizeof b, "%.1f kbit/s speech, ", a);
        return std::string(b) + trimmed(p.widthHz() / 1000.0) + " kHz wide, " + trimmed(p.sampleRate / 1000.0) + " kHz rate";
    }
    const std::string kbit = trimmed(p.netKbps > 0 ? p.netKbps : 6.5);
    const std::string tail = ", " + trimmed(p.widthHz() / 1000.0) + " kHz wide, " + trimmed(p.sampleRate / 1000.0) + " kHz rate";
    return (p.slots > 1 ? std::to_string(p.slots) + " x " : std::string()) + kbit + " kbit/s" + tail;
}
// The protection level the signal was sent with (Standard: none, the first code family or a rate without levels).
dect2::kaalm::LevelInfo levelOf(const dect2::kaalm::BroadcastProfile& p) {
    if (p.level != dect2::kaalm::ProtectionLevel::Standard)
        for (const auto& l : dect2::kaalm::protectionLevels(p.id)) if (l.level == p.level) return l;
    if (p.level == dect2::kaalm::ProtectionLevel::StrongPool) for (const auto& l : dect2::kaalm::poolLevels(p.id)) return l;
    return {};
}
// The base threshold the view quotes: measured, else the estimate for a width variant (strong 14 dB, weak 10 dB).
int needBaseDb(const dect2::kaalm::BroadcastProfile& p) {
    if (const auto l = levelOf(p); l.level != dect2::kaalm::ProtectionLevel::Standard) return (int)std::ceil(l.neededCnDb);
    if (p.baseThresholdDb > 0) return p.baseThresholdDb;
    return p.variantProfile ? (p.variant == dect2::kaalm::SignalVariant::Strong ? 14 : 10) : 0;
}
}  // namespace

namespace {
// The channel filter at the profile rate: the receiver sees the whole profile band (+-24 / 48 / 96 kHz) although the signal fills only its own width, so a strong
// neighbour inside that span (a narrow station 20..60 kHz away) filled the cyclic prefix correlation's energy and the AGC with something that is not ours. A linear
// phase low-pass keeps the width plus the carrier offset range (kGuardHz, the search is +-5 kHz) and stops what lies beyond (65 dB). Off (taps empty) when the band
// fills the profile span anyway: the resampler's own low-pass is the channel filter then.
struct ChannelFilter {
    static constexpr double kGuardHz = 5300;
    std::vector<float> h, hr, hi;   // taps; the history of the last taps-1 samples (split I / Q)
    std::vector<float> xr, xi, yr, yi;
    bool active() const { return !h.empty(); }
    void design(double rate, double widthHz) {
        h.clear(); hr.clear(); hi.clear();
        const double fp = 0.5 * widthHz + kGuardHz, trans = std::max(2500.0, 0.2 * 0.5 * widthHz), fs = fp + trans;
        if (fs > 0.8 * 0.5 * rate) return;
        const double fc = 0.5 * (fp + fs) / rate;   // cycles per sample
        const double A = 65.0, beta = 0.1102 * (A - 8.7);
        int T = (int)std::ceil((A - 7.95) / (2.285 * 2 * M_PI * trans / rate)) + 1;
        if (T % 2 == 0) T++;
        h.resize((size_t)T);
        const double i0b = dect2::window::besselI0(beta);
        double sum = 0;
        for (int k = 0; k < T; k++) {
            const double x = k - 0.5 * (T - 1), r = 2.0 * k / (T - 1) - 1.0;
            const double sinc = std::fabs(x) < 1e-12 ? 2 * fc : std::sin(2 * M_PI * fc * x) / (M_PI * x);
            h[(size_t)k] = (float)(sinc * dect2::window::besselI0(beta * std::sqrt(std::max(0.0, 1 - r * r))) / i0b);
            sum += h[(size_t)k];
        }
        for (float& v : h) v = (float)(v / sum);
        reset();
    }
    void reset() { hr.assign(h.size() > 0 ? h.size() - 1 : 0, 0.f); hi = hr; }
    // n outputs, 32 at a time with their sums in registers. The taps are the same from both ends: one multiplication for two of them.
    void run(const float* x, size_t n, float* y) const {
        typedef float V __attribute__((vector_size(16)));
        constexpr size_t R = 8, B = 4 * R;
        const size_t T = h.size(), half = T / 2;   // an odd number of taps
        const float mid = h[half];
        size_t i = 0;
        for (; i + B <= n; i += B) {
            V s[R] = {}, a[R], b[R];
            for (size_t k = 0; k < half; k++) {
                const float c = h[k];
                std::memcpy(a, x + i + k, sizeof a);
                std::memcpy(b, x + i + (T - 1 - k), sizeof b);
                for (size_t r = 0; r < R; r++) s[r] += c * (a[r] + b[r]);
            }
            std::memcpy(a, x + i + half, sizeof a);
            for (size_t r = 0; r < R; r++) s[r] += mid * a[r];
            std::memcpy(y + i, s, sizeof s);
        }
        for (; i < n; i++) {
            float s = 0;
            for (size_t k = 0; k < half; k++) s += h[k] * (x[i + k] + x[i + T - 1 - k]);
            y[i] = s + mid * x[i + half];
        }
    }
    // in place; the output is delayed by (taps-1)/2 samples
    void process(std::vector<dect2::cf32>& b) {
        if (!active() || b.empty()) return;
        const size_t T = h.size(), n = b.size(), hl = T - 1;
        xr.resize(hl + n); xi.resize(hl + n);
        std::copy(hr.begin(), hr.end(), xr.begin()); std::copy(hi.begin(), hi.end(), xi.begin());
        for (size_t i = 0; i < n; i++) { xr[hl + i] = b[i].real(); xi[hl + i] = b[i].imag(); }
        yr.resize(n); yi.resize(n);
        run(xr.data(), n, yr.data());
        run(xi.data(), n, yi.data());
        for (size_t i = 0; i < n; i++) b[i] = dect2::cf32(yr[i], yi[i]);
        std::copy(xr.end() - (long)hl, xr.end(), hr.begin()); std::copy(xi.end() - (long)hl, xi.end(), hi.begin());
    }
};
}  // namespace

struct KaalmRx::Impl {
    mutable std::mutex mu;          // guards the snapshot and the pending commands
    KaalmRxView v;
    std::chrono::steady_clock::time_point guideAt;   // when v.guide was taken
    std::vector<std::chrono::steady_clock::time_point> slotGuideAt;   // the same for every slot's own guide (v.slotInfo[i].guide)
    ProfileId profile;              // the one it was opened with
    ProfileId shownId{};            // the one the view describes
    dect2::kaalm::CodeFamily shownFamily{};
    dect2::kaalm::ProtectionLevel shownLevel{};
    std::unique_ptr<Engine> eng;
    dect2::RationalResampler rs;
    ResampleHub* hub = nullptr;
    double inRate = 250000;
    std::vector<dect2::cf32> bProf;   // the input at the profile rate
    ChannelFilter chan;               // a profile with one width
    ChannelPlan plan;                 // a profile with protection levels: the band follows the signal found
    BandFilter band;
    FormatWatch watch;
    int engRate = 0;                  // the sample rate the receiver was opened at (written under mu)
    int wantRate = 0;                 // ... and the one it is to be opened at, 0 = the profile's own (under mu)
    bool rateChanged = false;
    uint64_t decodedSeen = 0;         // superframes read so far, as plan last saw them
    // commands from the UI thread
    int wantSlot = 0;
    std::atomic<float> volume{0.8f};
    std::atomic<bool> muted{false}, silent{false}, recWanted{false}, inactive{false};
    std::atomic<double> fedSec{0}, firstAudio{-1}, firstAudible{-1}, lastAudible{-1};
    bool loggedLock = false, loggedGood = false, loggedIq = false;
    bool profileChanged = false, resetWanted = false, retunePending = false;
    double pendingRetune = 0;
    std::string recDir;
    std::function<void(const int16_t*, size_t)> tap;
    KaalmRx::DataSink dataSink;
    // feed-thread state
    std::shared_ptr<dect2::AudioOut> out;
    WavWriter wav;
    double cpuSmooth = 0;
    size_t picCount = 0;
    int picSong = -1;           // the song ahead that the pictures were put together for, -1 live
    std::vector<float> recent;  // the newest stereo sound given to the speaker, while Skip is offered (before the reserve made it faster or slower)
    int skipsWanted = 0;        // the buttons, under mu
    bool liveWanted = false;
    uint64_t textKey = ~0ull;   // snapshot(): the superframe, lock and selection the texts were last copied at
    int appliedSlot = -1;
    std::vector<float> tmp, held;
    std::vector<float> steered;
    SoundReserve reserve;       // keeps the speaker supplied when a burst of sound comes late
    std::atomic<uint64_t> troubles{0};   // superframes lost or repaired so far
    int heldCh = 0;
    bool goodSeen = false;
    // async mode: feed() queues blocks, the worker runs feedNow() on them
    struct Block { std::vector<dect2::cf32> iq; double retune = 0; bool isRetune = false; };
    std::mutex qmu;
    std::condition_variable qcv, qdone;
    std::deque<Block> queue;
    size_t queuedSamples = 0;
    bool busy = false, stopWorker = false;
    std::thread worker;
    std::atomic<bool> async{false};
    std::atomic<uint64_t> drops{0};

    explicit Impl(ProfileId id) : profile(id) { build(); }
    // A receiver that goes away (the app dropped it, or a new connection replaced it) throws its queued IQ away: decoding seconds of a signal
    // nobody will hear made whoever destroyed it wait (a click on Connect, the station list).
    ~Impl() { discardQueue(); stopAsync(); }
    void discardQueue() {
        std::lock_guard<std::mutex> lk(qmu);
        for (auto it = queue.begin(); it != queue.end();) { if (it->isRetune) ++it; else it = queue.erase(it); }
        queuedSamples = 0;
    }
    void stopAsync() {
        if (!worker.joinable()) return;
        { std::lock_guard<std::mutex> lk(qmu); stopWorker = true; }
        qcv.notify_all();
        worker.join();
        async = false;
    }
    void run(KaalmRx* self);
    void feedNow(const dect2::cf32* iq, size_t n);   // the blocking receive of one block (the whole of feed() in inline mode)
    std::atomic<double> chanHz{20000.0};
    void build() {
        engRate = wantRate > 0 ? wantRate : dect2::kaalm::profileById(profile).sampleRate;
        eng.reset(new Engine(profile, engRate));
        rateChanged = false;
        watch.clear(); v.newerFormat = false; v.needsRate = 0;
        const auto& p = eng->profile();
        chanHz = p.channelHz();
        describe(p);
        v.slots = p.slots; v.speech = p.autoLayers;
        v.audioLayersTotal = p.audioLayers; v.slotInfo.assign((size_t)p.slots, KaalmSlotView()); slotGuideAt.assign((size_t)p.slots, std::chrono::steady_clock::now());
        v.skip = {}; picSong = -1; recent.clear(); skipsWanted = 0; liveWanted = false;
        v.pictures.clear(); v.pictureSeq++; picCount = 0; textKey = ~0ull; appliedSlot = -1;
        v.file = KaalmFile();
        for (auto& l : v.lyrics) l = Lyrics();
        fedSec = 0; firstAudio = -1; firstAudible = -1; lastAudible = -1; loggedLock = loggedGood = loggedIq = false; goodSeen = false; held.clear();
        if (wantSlot >= p.slots) wantSlot = 0;
    }
    // What the view says of the signal's format. The receiver finds the code family and the protection level itself: its profile is another one then.
    void describe(const dect2::kaalm::BroadcastProfile& p) {
        shownId = p.id; shownFamily = p.family; shownLevel = p.level;
        v.profileName = p.name; v.profileText = profileText(p); v.baseNeedDb = needBaseDb(p); v.fullNeedDb = p.fullThresholdDb; v.bandwidthHz = p.widthHz(); v.sampleRateHz = p.sampleRate;
        v.needDb = needBaseDb(p);
        v.levelName = levelOf(p).name;
        v.hasBackup = dect2::kaalm::isBackupLevel(p.level);
        if (v.hasBackup) {
            const dect2::kaalm::M2Profile& m = dect2::kaalm::m2ProfileOf(p);
            for (const auto& l : dect2::kaalm::backupLevels(p.id)) if (l.level == p.level) v.levelName = std::string(l.name) + " with backup";
            v.baseNeedDb = (int)std::ceil(m.backupNeedDb);
            v.needDb = v.fullNeedDb = (int)std::ceil(m.fullNeedDb);
        }
    }
    // each profile receiver is fed at its own OFDM rate (48 / 96 / 192 kHz): the input is brought to that, not to 48 kHz. The width is the opened profile's, not that of
    // the signal found last: the next one may be wider.
    void rebuildResampler() {
        const int rate = engRate;
        rs.configure(inRate, (double)rate); rs.reset();
        decodedSeen = 0;
        plan.init(profile, rate);
        if (plan.on()) { band.init((double)rate); band.setBand(plan.centreHz(), plan.passHalfHz()); }
        else chan.design((double)rate, dect2::kaalm::profileById(profile).widthHz());
    }
    void filter(std::vector<dect2::cf32>& b) { if (plan.on()) band.process(b); else chan.process(b); }
    void followSignal(double seconds) {
        const auto& st = eng->status();
        uint64_t n = 0;
        for (const auto& s : st.slots) n += s.superframesDecoded;
        const bool decoded = n > decodedSeen;
        decodedSeen = n;
        if (const int r = watch.tick(st.newerFormat, st.needsSampleRate, plan.wide(), decoded, inRate); r > engRate) {
            std::lock_guard<std::mutex> lk(mu);
            wantRate = r; rateChanged = true;   // opened at the next block
        }
        if (decoded && plan.aside(eng->profile().widthHz(), st.cfoHz) && band.centreBusy(0.5 * plan.narrowestHz(), st.cfoHz, eng->profile().widthHz(), plan.spanHz())) {
            eng->reset();   // nothing of the neighbour is played or shown
            decodedSeen = 0;
            plan.tryCentre();
            band.setBand(plan.centreHz(), plan.passHalfHz());
            return;
        }
        if (plan.tick(seconds, st.locked, st.relocks, decoded, eng->profile().widthHz(), st.cfoHz)) band.setBand(plan.centreHz(), plan.passHalfHz());
    }

    std::string newWavPath() const {
        const std::time_t t = std::time(nullptr);
        char n[64];
        const std::tm lt = localTm(t);
        std::strftime(n, sizeof n, "kaalm-%Y%m%d-%H%M%S.wav", &lt);
        return recDir.empty() ? std::string(n) : recDir + "/" + n;
    }
    // again: in place of sound that jump() took back from the speaker's queue
    void play(const std::vector<float>& a, int ch, bool again = false) {
        if (!recWanted.load() && wav.isOpen()) {
            wav.close();
            std::lock_guard<std::mutex> lk(mu);
            v.recording = false;
        }
        if (a.empty() || ch <= 0) return;
        float peak = 0;
        for (float x : a) peak = std::max(peak, std::fabs(x));
        { std::lock_guard<std::mutex> lk(mu); v.level = peak; }
        if (recWanted.load()) {
            if (!wav.isOpen()) {
                const std::string path = newWavPath();
                if (wav.open(path, ch, 48000)) { std::lock_guard<std::mutex> lk(mu); v.recordPath = path; v.recording = true; }
            }
            wav.write(a.data(), a.size());
        }
        if (inactive.load()) {
            // not the picked receiver (yet): keep the newest audio, so the first superframe is heard when this one is picked
            held.insert(held.end(), a.begin(), a.end());
            heldCh = ch;
            const size_t cap = (size_t)ch * 48000 * 5;
            if (held.size() > cap) held.erase(held.begin(), held.begin() + (long)(held.size() - cap));
            return;
        }
        std::function<void(const int16_t*, size_t)> t;
        { std::lock_guard<std::mutex> lk(mu); t = tap; }   // setAudioTap() replaces it under mu from another thread
        if (t) {
            std::vector<int16_t> m(a.size() / (size_t)ch);
            for (size_t i = 0; i < m.size(); i++) m[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, a[i * (size_t)ch])) * 32767.f);
            t(m.data(), m.size());
        }
        if (firstAudio.load() < 0) { firstAudio = fedSec.load(); lockLog(v.profileName.c_str(), fedSec.load(), "first audio delivered"); }
        if (firstAudible.load() < 0 && peak > 0.02f) { firstAudible = fedSec.load(); lockLog(v.profileName.c_str(), fedSec.load(), "first audible audio delivered"); }
        if (peak > 0.02f) lastAudible = fedSec.load();
        if (silent.load()) return;
        if (!out) { out = std::make_shared<dect2::AudioOut>(); out->start(48000); out->setStartThreshold(4800); }
        const size_t frames = a.size() / (size_t)ch;
        tmp.resize(frames * 2);
        for (size_t i = 0; i < frames; i++) {
            tmp[2 * i] = a[i * (size_t)ch];
            tmp[2 * i + 1] = a[i * (size_t)ch + (size_t)(ch > 1 ? 1 : 0)];
        }
        if (!again) {
            if (const int quiet = reserve.before(out->bufferedFrames(), frames)) {
                const std::vector<float> none((size_t)quiet * 2, 0.f);
                out->write(none.data(), quiet);
                recent.clear();   // all of it has been heard
                std::lock_guard<std::mutex> lk(mu);
                v.soundGaps = reserve.breaks();
            }
        }
        steered.clear();
        reserve.process(tmp.data(), frames, steered);
        out->setVolume(volume.load());
        out->setMuted(muted.load());
        if (out->bufferedFrames() > 48000 * 6) out->flush();   // the audio arrives in 2.4 s superframes; flush only a real backlog
        out->write(steered.data(), (int)(steered.size() / 2));
        if (v.skip.offered) {   // written by this thread only
            recent.insert(recent.end(), tmp.begin(), tmp.end());
            constexpr size_t cap = 2 * 48000 * 7;
            if (recent.size() > cap) recent.erase(recent.begin(), recent.begin() + (long)(recent.size() - cap));
        } else recent.clear();
    }
    // Skip, or back to live: the sound still waiting for the speaker is replaced too.
    void jump(bool live) {
        if (inactive.load()) return;
        // A quarter of a second of the old sound stays: it plays while the new one is decoded, so there is no gap and it is known what was heard.
        constexpr int keep = 12000;
        const size_t inside = reserve.inside();   // given to the reserve, not yet at the speaker
        size_t n = out && !silent.load() && recent.size() / 2 > inside + 4800 ? std::min((size_t)std::max(0, out->bufferedFrames() - keep), recent.size() / 2 - inside - 4800) : 0;
        std::vector<float> a(recent.end() - (long)(n ? 2 * (reserve.madeOf(n) + inside) : 0), recent.end());
        if (!(live ? eng->backToLive(&a) : eng->skip(&a))) return;
        textKey = ~0ull;
        if (n) {
            n = (size_t)out->takeBack((int)n);   // less when the decoding took longer than that
            const size_t made = reserve.madeOf(n) + inside;
            recent.resize(recent.size() - 2 * made);
            reserve.goOnAfter(recent.data(), recent.size() / 2);
            if (recWanted.load()) wav.takeBack(made);   // else play() closes it
            play(a, 2, true);
        }
        snapshot();
    }

    void snapshot() {
        const auto& st = eng->status();
        const int sel = std::min(st.selectedSlot, (int)st.slots.size() - 1);
        // the station texts and guides change only when a superframe is read (every 2.4 s): copied then, not after every IQ block
        const uint64_t key = st.superframes * 4 + (st.locked ? 2 : 0) + ((uint64_t)st.slots.size() << 56) + ((uint64_t)(st.selectedSlot + 1) << 48);
        const bool fresh = key != textKey;
        textKey = key;
        const auto md = fresh ? eng->metadata() : decltype(eng->metadata())();
        // the pictures are put together from their chunks on every call: only when a new one has completed (this runs after every IQ block)
        const size_t picNow = eng->pictureCount();
        const auto skip = eng->skipState();
        const int song = skip.ahead ? skip.number : -1;
        const auto pics = picNow != picCount || song != picSong ? eng->pictures() : std::vector<dect2::kaalm::Picture>();
        std::lock_guard<std::mutex> lk(mu);
        const auto& p = eng->profile();
        if (p.id != shownId || p.family != shownFamily || p.level != shownLevel) describe(p);
        if (st.locked && !loggedLock) { loggedLock = true; lockLog(v.profileName.c_str(), fedSec.load(), "signal found, frame sync (cfo %.0f Hz)", st.cfoHz); }
        if (!loggedGood && !st.slots.empty() && (st.slots[(size_t)std::max(0, sel)].superframesDecoded > 0 || st.slots[(size_t)std::max(0, sel)].controlOk)) { loggedGood = true; goodSeen = true; lockLog(v.profileName.c_str(), fedSec.load(), "first good superframe"); }
        bool anyCtl = false;
        for (const auto& s : st.slots) anyCtl = anyCtl || s.controlOk;
        v.syncing = st.locked; v.locked = st.locked && anyCtl; v.searching = !v.locked;
        v.newerFormat = watch.newer(); v.needsRate = watch.neededRate();
        v.snrDb = st.snrDb; v.cfoHz = st.cfoHz; v.selected = st.selectedSlot;
        v.superframes = st.superframes; v.lostSuperframes = st.lostSuperframes;
        v.skip = skip;
        size_t shown = 0;   // an early copy is not a station; they come after the stations
        while (shown < st.slots.size() && st.slots[shown].earlyOf < 0) shown++;
        if (shown && shown != v.slotInfo.size()) { v.slotInfo.resize(shown); v.slots = (int)shown; }
        for (size_t i = 0; i < st.slots.size() && i < v.slotInfo.size(); i++) {
            KaalmSlotView& sv = v.slotInfo[i];
            sv.name = st.slots[i].name; sv.callsign = st.slots[i].callsign; sv.controlOk = st.slots[i].controlOk;
            const int kbps = st.slots[i].kbps ? st.slots[i].kbps : eng->profile().netKbps, ch = eng->channels((int)i);
            sv.format = kbps > 0 && ch > 0 ? std::to_string(kbps) + (ch > 1 ? " kbit/s stereo" : " kbit/s mono") : std::string();
            sv.sentWith = dect2::kaalm::sentWithText(st.slots[i]); sv.needVersion = dect2::kaalm::versionNeededText(st.slots[i]);
            if (!fresh) continue;
            const auto m = eng->metadata((int)i);   // every slot's control stream is decoded, so its name, song and guide are known without selecting it
            sv.stationName = m.stationName; sv.nowPlaying = m.nowPlaying; sv.bio = m.bio; sv.serviceBio = m.serviceBio; sv.theme = m.theme; sv.country = m.country; sv.language = m.language;
            dect2::kaalm::GuideView g = st.locked ? eng->guide((int)i) : dect2::kaalm::GuideView();
            if (!g.valid) sv.guide = g;
            else if (!sv.guide.valid || g.superframe != sv.guide.superframe || g.counter != sv.guide.counter) { sv.guide = g; slotGuideAt[i] = std::chrono::steady_clock::now(); }
        }
        if (sel >= 0) {
            const auto& s = st.slots[(size_t)sel];
            v.audioLayersOk = st.locked ? s.audioLayersOk : 0;
            v.levelOk.assign(s.levelOk, s.levelOk + std::max(0, s.levels));
            v.playing = st.locked && s.hasBackup ? s.playing : dect2::kaalm::M2Sound::None;
            v.piecesFull = s.piecesFull; v.piecesBackup = s.piecesBackup; v.piecesLost = s.piecesLost;
            v.groupsConcealed = s.groupsConcealed; v.frameErrors = s.superframesFailed;
            troubles = v.groupsConcealed + v.frameErrors + v.lostSuperframes;
        }
        v.audioChannels = eng->channels();
        v.points = st.locked ? eng->points() : Constellations();
        const int tot = v.audioLayersTotal, ok = v.audioLayersOk;
        v.quality = st.locked && ok > 0 && v.speech ? "Speech" : !st.locked || ok <= 0 ? "No audio" : ok <= 1 ? "Mono base only" : ok >= tot ? "Full" : "Stereo";
        if (v.playing == dect2::kaalm::M2Sound::Backup) v.quality = "Backup sound";
        if (fresh) {
            dect2::kaalm::GuideView g = sel >= 0 && st.locked ? eng->guide(sel) : dect2::kaalm::GuideView();
            if (!g.valid) v.guide = g;
            else if (!v.guide.valid || g.superframe != v.guide.superframe || g.counter != v.guide.counter) { v.guide = g; guideAt = std::chrono::steady_clock::now(); }
        }
        if (fresh) { v.broadcastName = md.broadcastName; v.stationName = md.stationName; v.callsign = md.callsign; v.nowPlaying = md.nowPlaying; v.bio = md.bio; v.serviceBio = md.serviceBio; v.theme = md.theme; v.country = md.country; v.language = md.language; }
        if (picNow != picCount || song != picSong) {
            picCount = picNow;
            picSong = song;
            Lyrics words;
            KaalmPicture cover;   // of the song heard ahead
            int coverSong = -1;
            v.pictures.clear();
            v.info = StationInfo();
            v.alert = Alert();
            for (auto& l : v.lyrics) l = Lyrics();
            for (auto& t : v.thumbs) t.clear();
            v.file = KaalmFile();
            for (const auto& p : pics) {
                if (p.owner >= 1 && p.owner <= st.slots.size() && st.slots[p.owner - 1u].earlyOf >= 0) {
                    if (song < 0 || p.owner != skip.slot + 1) continue;
                    if (p.contentType == kContentLyrics) { const Lyrics l = unpackLyrics(std::string(p.data.begin(), p.data.end())); if (l.song == song) words = l; }
                    else if (std::atoi(p.linkText.c_str()) == song) { coverSong = song; cover.id = p.id; cover.title = p.title; cover.owner = sel + 1; cover.jpeg = p.contentType == kContentJpeg ? p.data : std::vector<uint8_t>(); }
                    continue;
                }
                if (p.contentType == kContentFile) { const std::string n = safeFileName(p.title); if (documentFile(n)) v.file = {n, p.data}; continue; }
                if (p.contentType == kContentLyrics) { if (p.owner >= 1 && p.owner <= 8) v.lyrics[p.owner - 1] = unpackLyrics(std::string(p.data.begin(), p.data.end())); continue; }
                if (p.contentType == kContentThumbs) { if (p.owner >= 1 && p.owner <= 8) v.thumbs[p.owner - 1] = unpackThumbs(p.data); continue; }
                if (p.contentType == kContentStationInfo) { v.info = StationInfo::parse(std::string(p.data.begin(), p.data.end())); continue; }
                if (p.contentType == kContentAlert) { v.alert = parseAlert(std::string(p.data.begin(), p.data.end())); continue; }   // in the order they came: the newest counts
                KaalmPicture k; k.id = p.id; k.title = p.title; k.jpeg = p.data; k.owner = p.owner; k.seconds = slideSecondsFrom(p.displaySeconds); addPicture(v.pictures, k, p.contentType);
            }
            if (song >= 0 && sel >= 0) {
                if (sel < 8) v.lyrics[sel] = words;
                if (coverSong < 0 && sel < 8) {   // not here yet: the small one from the list of the next songs
                    const std::string title = eng->metadata().nowPlaying;
                    for (const Thumb& t : v.thumbs[sel]) if (!t.title.empty() && title.size() >= t.title.size() && title.compare(title.size() - t.title.size(), std::string::npos, t.title) == 0) { cover.id = (uint16_t)(kCoverIdBit | (song & 0x3FFF)); cover.owner = sel + 1; cover.jpeg = t.jpeg; }
                }
                cover.id = cover.id ? cover.id : kCoverIdBit;
                cover.owner = sel + 1;
                addPicture(v.pictures, cover, cover.jpeg.empty() ? kContentNoCover : kContentJpeg);
            }
            v.pictureSeq++;
        }
    }
};

KaalmRx::KaalmRx(ProfileId id) : p_(new Impl(id)) { p_->rebuildResampler(); }
// The worker thread uses this object: it must be gone before p_ is reset (the default destructor cleared p_ while the thread could still read it).
KaalmRx::~KaalmRx() {
    if (!p_) return;
    p_->discardQueue();
    p_->stopAsync();
}

void KaalmRx::configure(double r) { std::lock_guard<std::mutex> lk(p_->mu); p_->inRate = r; p_->rebuildResampler(); }
void KaalmRx::retuned(double d) {
    Impl& m = *p_;
    if (m.async.load()) {   // in order with the queued blocks; a hard retune drops the ones of the old station
        std::lock_guard<std::mutex> lk(m.qmu);
        if (std::fabs(d) >= m.chanHz.load()) { m.queue.clear(); m.queuedSamples = 0; }
        Impl::Block b; b.isRetune = true; b.retune = d;
        m.queue.push_back(std::move(b));
        m.qcv.notify_one();
        return;
    }
    std::lock_guard<std::mutex> lk(m.mu); m.pendingRetune += d; m.retunePending = true;
}
void KaalmRx::reset() { p_->discardQueue(); std::lock_guard<std::mutex> lk(p_->mu); p_->resetWanted = true; }   // the queued IQ is from before the reset
void KaalmRx::setPlaySlot(int s) { std::lock_guard<std::mutex> lk(p_->mu); p_->wantSlot = std::max(0, s); }
void KaalmRx::setVolume(float v) { p_->volume = std::max(0.f, std::min(1.f, v)); }
void KaalmRx::setMuted(bool m) { p_->muted = m; }
void KaalmRx::setSilent(bool s) { p_->silent = s; }
bool KaalmRx::skip() {
    std::lock_guard<std::mutex> lk(p_->mu);
    if (!p_->v.skip.possible) return false;
    p_->skipsWanted++;
    p_->liveWanted = false;
    return true;
}
bool KaalmRx::backToLive() {
    std::lock_guard<std::mutex> lk(p_->mu);
    if (!p_->v.skip.ahead && !p_->skipsWanted) return false;
    p_->skipsWanted = 0;
    p_->liveWanted = true;
    return true;
}
void KaalmRx::setSpeaker(std::shared_ptr<dect2::AudioOut> o) { p_->out = std::move(o); }
void KaalmRx::setActive(bool a) { p_->inactive = !a; }
double KaalmRx::firstAudioSec() const { return p_->firstAudio.load(); }
double KaalmRx::firstAudibleSec() const { return p_->firstAudible.load(); }
double KaalmRx::lastAudibleSec() const { return p_->lastAudible.load(); }
double KaalmRx::streamSec() const { return p_->fedSec.load(); }
void KaalmRx::setDataSink(DataSink cb) { std::lock_guard<std::mutex> lk(p_->mu); p_->dataSink = std::move(cb); }
void KaalmRx::setAudioTap(std::function<void(const int16_t*, size_t)> cb) { std::lock_guard<std::mutex> lk(p_->mu); p_->tap = std::move(cb); }
void KaalmRx::setProfile(ProfileId id) { std::lock_guard<std::mutex> lk(p_->mu); if (id != p_->profile) { p_->profile = id; p_->profileChanged = true; } }
void KaalmRx::openAtRate(int r) { std::lock_guard<std::mutex> lk(p_->mu); p_->wantRate = r; p_->rateChanged = true; }
int KaalmRx::openedRate() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->engRate; }
void KaalmRx::setRecordDir(const std::string& d) { std::lock_guard<std::mutex> lk(p_->mu); p_->recDir = d; }
void KaalmRx::setRecording(bool on) { p_->recWanted = on; }
KaalmRxView KaalmRx::view() const {
    std::lock_guard<std::mutex> lk(p_->mu);
    KaalmRxView v = p_->v;
    v.decodeDrops = p_->drops.load();
    const auto now = std::chrono::steady_clock::now();
    if (v.guide.valid) v.guide.advance(std::chrono::duration<double>(now - p_->guideAt).count());   // between control blocks the clock runs on
    for (size_t i = 0; i < v.slotInfo.size() && i < p_->slotGuideAt.size(); i++)
        if (v.slotInfo[i].guide.valid) v.slotInfo[i].guide.advance(std::chrono::duration<double>(now - p_->slotGuideAt[i]).count());
    v.decodeDrops = p_->drops.load();
    return v;
}
bool KaalmRx::syncInfo(float& snr) const { std::lock_guard<std::mutex> lk(p_->mu); snr = p_->v.snrDb; return p_->v.syncing; }
bool KaalmRx::cannotRead(bool& nw, int& rate) const { std::lock_guard<std::mutex> lk(p_->mu); nw = p_->v.newerFormat; rate = p_->v.needsRate; return nw || rate > 0; }
bool KaalmRx::streamLocked() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->v.locked; }
bool KaalmRx::lockInfo(float& snr) const { std::lock_guard<std::mutex> lk(p_->mu); snr = p_->v.snrDb; return p_->v.locked && p_->goodSeen; }   // locked and a CRC-good superframe seen: a false sync on noise never counts
uint64_t KaalmRx::troubles() const { return p_->troubles.load(); }
int KaalmRx::slotCount() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->v.slots; }

std::vector<dect2::KaalSlotInfo> KaalmRx::slots() const {
    std::lock_guard<std::mutex> lk(p_->mu);
    std::vector<dect2::KaalSlotInfo> r;
    for (size_t i = 0; i < p_->v.slotInfo.size(); i++) {
        dect2::KaalSlotInfo k;
        k.index = (int)i; k.profile = "music"; k.talker = p_->v.slotInfo[i].name; k.voice = false; k.playing = (int)i == p_->v.selected;
        r.push_back(k);
    }
    return r;
}

bool KaalmRx::status(dect2::KaalDecoderStatus& o) {
    std::lock_guard<std::mutex> lk(p_->mu);
    const KaalmRxView& v = p_->v;
    o = dect2::KaalDecoderStatus();
    o.state = v.locked ? 2 : 1; o.snrDb = v.snrDb; o.cfoHz = v.cfoHz;
    o.framesOk = v.superframes > v.lostSuperframes ? v.superframes - v.lostSuperframes : 0; o.framesBad = v.lostSuperframes;
    o.text = v.nowPlaying; o.summary = v.profileText;
    return true;
}

void KaalmRx::Impl::feedNow(const dect2::cf32* iq, size_t n) {
    Impl& m = *this;
    int slot, skips = 0;
    bool live = false;
    {
        std::unique_lock<std::mutex> lk(m.mu);
        if (m.profileChanged || m.resetWanted) m.wantRate = 0;
        if (m.profileChanged || m.resetWanted || m.rateChanged) { m.profileChanged = false; m.resetWanted = false; m.build(); m.rebuildResampler(); }
        slot = m.wantSlot;
        std::swap(skips, m.skipsWanted);
        std::swap(live, m.liveWanted);
        if (m.retunePending) {
            m.retunePending = false;
            const double d = m.pendingRetune;
            m.pendingRetune = 0;
            lk.unlock();
            m.eng->retuned(d);
            if (std::fabs(d) >= m.eng->channelHz()) {   // another station: nothing of the old one is kept or played
                m.rs.reset(); m.chan.reset(); m.band.reset(); m.plan.reset(); m.watch.clear(); m.held.clear(); m.goodSeen = false; m.loggedLock = m.loggedGood = false;
                if (m.out) m.out->flush();
                m.reserve.restart();
                lockLog(m.v.profileName.c_str(), m.fedSec.load(), "retuned by %.0f Hz: lock dropped", d);
            } else m.plan.retuned(d);
            if (m.plan.on()) m.band.setBand(m.plan.centreHz(), m.plan.passHalfHz());
            lk.lock();
        }
    }
    if (!m.loggedIq) { m.loggedIq = true; lockLog("KAAL-M", 0, "first IQ received (%s)", m.v.profileName.c_str()); }
    if (!m.inactive.load() && !m.held.empty()) { std::vector<float> h; h.swap(m.held); m.fedSec = m.fedSec.load() + (double)n / m.inRate; m.play(h, m.heldCh); m.fedSec = m.fedSec.load() - (double)n / m.inRate; }
    m.fedSec = m.fedSec.load() + (double)n / m.inRate;
    const auto t0 = std::chrono::steady_clock::now();
    const auto& known = m.eng->status().slots;
    if (slot < (int)known.size() && known[(size_t)slot].earlyOf >= 0) slot = known[(size_t)slot].earlyOf;   // not a station
    if (slot != m.appliedSlot) { m.eng->select(slot); m.appliedSlot = slot; }
    else if (live) m.jump(true);
    else for (; skips > 0; skips--) m.jump(false);
    m.bProf.clear();
    {
        dect2::kaalm::rxprof::RxStage st(dect2::kaalm::rxprof::Resample);
        if (m.hub && !m.async.load() && m.hub->matches(iq, n, m.inRate)) m.bProf = m.hub->get(m.engRate);
        else m.rs.process(iq, n, m.bProf);
        m.filter(m.bProf);
    }
    if (!m.bProf.empty()) m.eng->feedBaseband(m.bProf.data(), m.bProf.size());
    m.followSignal((double)n / m.inRate);
    const std::vector<float> a = m.eng->audio();
    for (size_t s = 0; s < m.eng->status().slots.size(); s++) {
        if (!m.eng->status().slots[s].data) continue;
        const auto msgs = m.eng->data((int)s);
        if (msgs.empty() || m.inactive.load()) continue;
        KaalmRx::DataSink sink;
        { std::lock_guard<std::mutex> lk(m.mu); sink = m.dataSink; }   // called without mu: a slow data client must not hold up view() and status()
        if (sink) for (const auto& d : msgs) sink((int)s, d);
    }
    const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    const double dur = (double)n / m.inRate;
    if (dur > 0) m.cpuSmooth = 0.9 * m.cpuSmooth + 0.1 * (wall / dur);
    m.snapshot();
    { std::lock_guard<std::mutex> lk(m.mu); m.v.cpu = (float)m.cpuSmooth; }
    m.play(a, m.eng->channels());
}


// ---- async mode ----
void KaalmRx::Impl::run(KaalmRx*) {
    for (;;) {
        Block b;
        {
            std::unique_lock<std::mutex> lk(qmu);
            busy = false;
            qdone.notify_all();
            qcv.wait(lk, [&] { return stopWorker || !queue.empty(); });
            if (queue.empty()) return;   // stop requested and nothing left
            b = std::move(queue.front());
            queue.pop_front();
            if (!b.isRetune) queuedSamples -= b.iq.size();
            busy = true;
        }
        if (b.isRetune) { std::lock_guard<std::mutex> lk(mu); pendingRetune += b.retune; retunePending = true; }
        else feedNow(b.iq.data(), b.iq.size());
    }
}

void KaalmRx::setAsync(bool on) {
    Impl& m = *p_;
    if (on) {
        if (m.worker.joinable()) return;
        { std::lock_guard<std::mutex> lk(m.qmu); m.stopWorker = false; }
        m.async = true;
        Impl* im = p_.get();
        m.worker = std::thread([im, this] { im->run(this); });
        return;
    }
    if (!m.worker.joinable()) return;
    flush();
    m.stopAsync();
}

void KaalmRx::flush() {
    Impl& m = *p_;
    if (!m.worker.joinable()) return;
    std::unique_lock<std::mutex> lk(m.qmu);
    m.qdone.wait(lk, [&] { return m.queue.empty() && !m.busy; });
}

void ResampleHub::begin(const dect2::cf32* iq, size_t n, double inRate) {
    if (inRate != inRate_) lanes_.clear();
    iq_ = iq; n_ = n; inRate_ = inRate;
    for (auto& l : lanes_) l->done = false;
}
const std::vector<dect2::cf32>& ResampleHub::get(int rate) {
    Lane* l = nullptr;
    for (auto& c : lanes_) if (c->rate == rate) l = c.get();
    if (!l) {
        lanes_.push_back(std::make_unique<Lane>());
        l = lanes_.back().get();
        l->rate = rate;
        l->rs.configure(inRate_, (double)rate);
        l->rs.reset();
    }
    if (!l->done) { l->out.clear(); l->rs.process(iq_, n_, l->out); l->done = true; }
    return l->out;
}
void KaalmRx::setHub(ResampleHub* h) { std::lock_guard<std::mutex> lk(p_->mu); p_->hub = h; }

void KaalmRx::feed(const dect2::cf32* iq, size_t n) {
    Impl& m = *p_;
    if (!m.async.load()) { m.feedNow(iq, n); return; }
    Impl::Block b;
    b.iq.assign(iq, iq + n);
    {
        std::lock_guard<std::mutex> lk(m.qmu);
        m.queue.push_back(std::move(b));
        m.queuedSamples += n;
        const size_t cap = (size_t)(12.0 * m.inRate);
        while (m.queuedSamples > cap) {   // the worker lags by more than the limit: the oldest block goes (counted)
            auto it = m.queue.begin();
            while (it != m.queue.end() && it->isRetune) ++it;
            if (it == m.queue.end()) break;
            m.queuedSamples -= it->iq.size();
            m.queue.erase(it);
            m.drops++;
        }
    }
    m.qcv.notify_one();
}

}  // namespace kaalapp
