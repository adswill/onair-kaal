// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

#include "auto_rx.h"
#include "dect2/kaalm/rxprof.h"
#include "kaal_am.h"
#include "kaal_fm.h"
#include "kaalm_rx.h"
#include "kaalm_rx_channel.h"
#include "dect2/dsp/fftutil.h"
#include "dect2/audio/audioout.h"
#include "dect2/dsp/resampler.h"
#include "width_detect.h"
#include "kaan_wide.h"
#include "kaan_data.h"
#include "tv_link.h"
#ifdef KAAL_HAVE_KAHY
#include "kahy_lane.h"
#endif
#include <kaan/kaan.h>
#include <kaan/tv.h>
#include <atomic>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

namespace kaalapp {

using dect2::kaalm::ProfileId;

namespace {
// The thresholds come from the measured profile table (BroadcastProfile::baseThresholdDb / fullThresholdDb).
std::string qualityText(const KaalmRxView& k) {
    const int base = k.baseNeedDb, full = k.fullNeedDb;
    if (k.playing == dect2::kaalm::M2Sound::Backup) return "Backup sound";
    if (k.speech && k.audioLayersOk > 0) return "Speech";
    char b[96];
    if (k.audioLayersOk >= k.audioLayersTotal && k.audioLayersTotal > 0) return "Full quality";
    if (k.audioLayersOk <= 0) {
        if (k.hasBackup && k.snrDb >= (float)base) return "Waiting for the sound";   // strong enough: its first backup comes a frame after the lock
        if (base) std::snprintf(b, sizeof b, "Needs about %d dB, you have %.0f dB", base, std::floor((double)k.snrDb)); else return "Signal too weak for this quality";
        return b;
    }
    const char* head = k.audioLayersOk <= 1 ? "Mono" : "Stereo";
    if (full) { std::snprintf(b, sizeof b, "%s, full quality needs %d dB", head, full); return b; }
    return head;
}
constexpr double kHoldLost = 3.0;      // the shown receiver may be unlocked this long before the view says "Searching"
constexpr double kViewEverySec = 0.2;  // the view is rebuilt at most this often (seconds of signal) while the same lane plays
constexpr double kNeedLocked = 0.0;    // picked on the first CRC-good superframe (the receiver reports locked only after one); the hysteresis is for switching away
constexpr double kBetterFor = 3.0;     // another receiver must be clearly better for this long to take over
constexpr float kBetterDb = 3.f;
constexpr double kSteadyFor = 2.0;     // the picked receiver has been locked this long without a break: the others stop being fed
constexpr double kProbePeriod = 10.0;  // ... except for a probe window once in this many seconds of stream,
constexpr double kLongHold = 60.0, kProbePeriodLong = 30.0;   // ... or once in 30 s after a minute without a break (the probe ran every search 40 % of the time)
constexpr double kProbeAlways = 20.0, kProbeTroubled = 60.0;   // a digital station is probed beside only this long after the lock, and after a lost or repaired frame: while it plays without a fault nothing can be better
constexpr double kProbeLen = 4.0;      // this long (a superframe is 2.4 s: a better receiver needs one whole frame to lock, then kBetterFor)
const ProfileId kLegacy[] = {ProfileId::Layered2x24, ProfileId::Strong2x32, ProfileId::Stereo1x72, ProfileId::Narrow1x32, ProfileId::Narrow1x16,
                             ProfileId::Audio1x12, ProfileId::Audio1x8, ProfileId::Audio1x6, ProfileId::Audio1x4, ProfileId::Audio1x2};
constexpr double kDropAfter = 30.0;    // a width-variant receiver that is not a candidate any more and sees no lock is released after this long
constexpr double kWideAfter = 6.0;     // no receiver picked this long: every variant within [0.5x, 2x] of the measured width gets a receiver (at most kWideMax)
constexpr int kWideMax = 10;
constexpr double kRotateAfter = 10.0;  // ... and after this long every variant is tried in turn, a few at a time
constexpr int kRotateGroup = 3;
constexpr double kRotateSlot = 5.0;
constexpr double kCentreAfter = 3.0;   // nothing picked this long and a signal sits to one side: shift it to the middle (auto-centre)
constexpr double kCentreMin = 2000.0;  // closer than this the receivers find it themselves (they search about 5 kHz either side)
constexpr double kCentreWhole = 4000.0, kCentreTrust = 12.0;   // Hz and seconds, see autoCentre()
constexpr double kCentreAgree = 800.0; // two estimates in a row must agree this well
constexpr double kFreezeAfter = 5.0;   // the shown receiver has held its lock this long: the variant receivers are not needed
}  // namespace

// The music receivers: the ten old profiles run all the time (unchanged); the width variants get a receiver only while the detector names them
// as candidates (cyclic-prefix peak at their sample-rate class plus a matching occupied width), so 26 variants never run in parallel.
// KAAL-AM (kaal_am.h): the input at 48 kHz into the demodulator. It takes the speaker when the carrier is held and the stereo pilot is heard for
// kAmTakeAfter with no KAAL-M station playing, and gives it back after kAmLoseAfter without them.
// KAAL-AM 1.8 has no pilot: a KAAL-M block (kKaalAmBlockProfile) below the carrier instead. Once the carrier has been held kAmBlockAfter the lane
// starts one KAAL-M receiver for it (the demodulator brings the block to 48 kHz baseband); carrier and block locked count as heard, as carrier and
// pilot do. While the block decodes its digital stereo plays, else the AM sound. The receiver goes kAmBlockGone after the carrier is lost.
constexpr double kAmTakeAfter = 1.0, kAmLoseAfter = 2.0;
constexpr double kAmBlockAfter = 0.5, kAmBlockGone = 3.0;
struct AmLane {
    std::mutex mx;   // the feeding thread and configure() / reset() from the window thread
    dect2::RationalResampler rs;
    KaalAmDemodulator dem;
    std::vector<dect2::cf32> b48;
    std::vector<float> lr, tmp;
    std::unique_ptr<dect2::AudioOut> out;
    double heardFor = 0, lostFor = 0;
    double carrierFor = 0, carrierLostFor = 0;   // the carrier held / not held this long (for the block receiver)
    bool active = false;
    bool blockOn = false;                        // a block receiver exists: the demodulator brings the block down into blockBb
    bool blockSeen = false;                      // ... and it has decoded (until it is released): a KAAL-AM station whose block fades still plays
    std::vector<dect2::cf32> blockBb;
    float level = 0;
    void configure(double r) {
        std::lock_guard<std::mutex> l(mx);
        rs.configure(r, kKaalAmRate); rs.reset(); dem.reset(); heardFor = lostFor = carrierFor = carrierLostFor = 0; active = false;
        blockOn = false; blockSeen = false; dem.setBlock(false); blockBb.clear();
        if (out) out->flush();
    }
    // feeds; true when the KAAL-AM signal is heard (carrier and pilot, or carrier and a locked block)
    bool feed(const dect2::cf32* iq, size_t n, double dt, bool blockLocked = false) {
        std::lock_guard<std::mutex> l(mx);
        b48.clear();
        if (rs.passthrough()) b48.assign(iq, iq + n); else rs.process(iq, n, b48);
        lr.clear();
        dem.setListen(active);   // looking for it: carrier, pilot and text only (and the block once its receiver runs)
        dem.setBlock(blockOn);
        dem.process(b48.data(), b48.size(), lr);
        if (blockOn) dem.takeBlock(blockBb);
        const bool car = dem.locked();
        carrierFor = car ? carrierFor + dt : 0;
        carrierLostFor = car ? 0 : carrierLostFor + dt;
        blockSeen = blockSeen || blockLocked;
        // playing, a 1.8 station whose block was decoded stays heard on its carrier alone: its AM sound takes over when the block fades
        const bool heard = car && (dem.stereo() || blockLocked || (active && blockSeen));
        heardFor = heard ? heardFor + dt : 0;
        lostFor = heard ? 0 : lostFor + dt;
        return heard;
    }
    void play(float volume, bool muted, bool silent, const std::function<void(const int16_t*, size_t)>& tap) {
        std::lock_guard<std::mutex> l(mx);
        if (lr.empty()) return;
        float pk = 0;
        for (float x : lr) pk = std::max(pk, std::fabs(x));
        level = pk;
        const size_t frames = lr.size() / 2;
        if (tap) {
            std::vector<int16_t> m(frames);
            for (size_t i = 0; i < frames; i++) m[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, 0.5f * (lr[2 * i] + lr[2 * i + 1]))) * 32767.f);
            tap(m.data(), m.size());
        }
        if (silent) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); out->setStartThreshold(4800); }
        out->setVolume(volume);
        out->setMuted(muted);
        // A live analog signal: keep the delay short. AudioOut waits for 0.8 s before it plays again after a pause, which this lane, flushing
        // at 0.5 s, never reaches: after the first hiccup the sound stayed off while the view said Locked, Stereo. Resume at 0.1 s instead.
        out->setStartThreshold(4800);
        if (out->bufferedFrames() > 48000 / 2) out->flush();
        tmp.resize(lr.size());
        for (size_t i = 0; i < lr.size(); i++) tmp[i] = std::max(-1.f, std::min(1.f, lr[i]));
        out->write(tmp.data(), (int)frames);
    }
};


// KAAL-FM (kaal_fm.h): the input at 456 kHz. Searching costs a resampler and a 1024-point spectrum: the FM-shaped RF spectrum (the FM part
// 10 dB over the gap beyond it) switches the FM demodulator on; the two KAAL-M blocks hidden at 68 and 80 kHz in its multiplex are then found in each block's
// baseband (flat inside its band, 6 dB over the guard next to it). While playing, a decoded block (sideLocked) keeps it, and 10 s without one gives up. Blocks
// and pilot heard for kFmTakeAfter with no other station playing: the lane takes the speaker and starts one KAAL-M receiver per block. It drops
// after kFmLoseAfter with neither the FM (pilot) nor a block, or when a KAAL-M station plays. A plain FM station has no blocks: never taken.
constexpr double kFmTakeAfter = 1.0, kFmLoseAfter = 2.0;
constexpr double kFmMinRate = 250000;   // the FM part reaches 100 kHz, the blocks 86 kHz: a narrower input cannot hold it
constexpr int kFmFft = 1024, kFmLookFrames = 110;   // ~0.25 s of spectrum per decision
struct FmLane {
    std::mutex mx;   // the feeding thread and configure() / reset() / view building
    dect2::RationalResampler rs;
    KaalFmDemodulator dem;
    dect2::Fft fft{kFmFft};
    std::vector<float> win;
    std::vector<dect2::cf32> b456, fbuf, sideBb[2], dbuf[2];
    dect2::Fft fftD{512};
    std::vector<double> dacc[2];
    int dframes = 0;
    bool fmLike = false, sidesOn = false;   // a wide FM-shaped signal is there: the digital blocks are looked for in its multiplex
    double giveUp = 0;                       // taken, but no block has decoded: seconds so far
    std::vector<double> acc;
    int frames = 0;
    bool on = false;          // the input is wide enough to look for it
    bool blocks = false;      // the last look saw both blocks
    bool active = false;      // the lane has the speaker (set under AutoReceiver's mutex, then this one)
    float cnrDb = 0;          // the FM part's density over the gap's, from the last look
    std::vector<float> lr, tmp;
    std::unique_ptr<dect2::AudioOut> out;
    double heardFor = 0, lostFor = 0;
    float level = 0;
    void configure(double r) {
        std::lock_guard<std::mutex> l(mx);
        on = r >= kFmMinRate && rs.configure(r, kKaalFmRate);
        rs.reset(); dem.reset(); dem.setSides(0);
        win.resize(kFmFft);
        for (int i = 0; i < kFmFft; i++) win[(size_t)i] = (float)(0.5 - 0.5 * std::cos(6.283185307179586 * i / kFmFft));
        fbuf.clear(); acc.assign(kFmFft, 0.0); frames = 0;
        blocks = false; active = false; cnrDb = 0; heardFor = lostFor = 0; level = 0;
        sideBb[0].clear(); sideBb[1].clear(); dbuf[0].clear(); dbuf[1].clear(); dacc[0].assign(512, 0.0); dacc[1].assign(512, 0.0); dframes = 0; fmLike = sidesOn = false; giveUp = 0;
        if (out) out->flush();
    }
    double bandDb(double lo, double hi) const {
        double s = 0; int k = 0;
        for (int i = 0; i < kFmFft; i++) {
            const double hz = (i < kFmFft / 2 ? i : i - kFmFft) * (double)kKaalFmRate / kFmFft;
            if (hz >= lo && hz <= hi) { s += acc[(size_t)i]; k++; }
        }
        return 10 * std::log10(s / std::max(1, k) + 1e-30);
    }
    // the RF spectrum only says that a wide FM-shaped signal is there (the FM part 10 dB over the gap beyond it); the digital blocks hidden in its
    // multiplex (kaal_fm.h) are found in the demodulator's baseband for each block: flat inside its band, 8 dB over the guard next to it
    void look() {
        auto zone = [&](double a, double b) { return 0.5 * (bandDb(a, b) + bandDb(-b, -a)); };
        cnrDb = (float)std::max(0.0, std::min(60.0, bandDb(-75000, 75000) - zone(140000, 190000)));
        fmLike = cnrDb >= 10;
        std::fill(acc.begin(), acc.end(), 0.0);
        frames = 0;
    }
    void lookBlocks() {
        bool any = false;
        for (int k = 0; k < 2; k++) {
            auto band = [&](double lo, double hi) {
                double s = 0; int n = 0;
                for (int i = 0; i < 512; i++) { const double hz = (i < 256 ? i : i - 512) * 48000.0 / 512; if (std::fabs(hz) >= lo && std::fabs(hz) <= hi) { s += dacc[k][(size_t)i]; n++; } }
                return 10 * std::log10(s / std::max(1, n) + 1e-30);
            };
            // the lower block's guard is its low side (above it the neighbour starts), the upper one's its high side; 0.3 kHz inside the band edge
            const double gLo = 0.5 * kKaalFmSideWidthHz + 300, gHi = gLo + 1800;
            auto guard = [&](bool neg) { double s = 0; int n = 0; for (int i = 0; i < 512; i++) { const double hz = (i < 256 ? i : i - 512) * 48000.0 / 512; if ((hz < 0) == neg && std::fabs(hz) >= gLo && std::fabs(hz) <= gHi) { s += dacc[k][(size_t)i]; n++; } } return 10 * std::log10(s / std::max(1, n) + 1e-30); };
            any = any || (band(0, 0.4 * kKaalFmSideWidthHz) - guard(k == 0) >= 6);
            std::fill(dacc[k].begin(), dacc[k].end(), 0.0);
        }
        blocks = any; dframes = 0;
    }
    // feeds; true when KAAL-FM is heard (searching: both blocks and the pilot; playing: the pilot, the blocks or a decoded block)
    bool feed(const dect2::cf32* iq, size_t n, double dt, bool sideLocked) {
        std::lock_guard<std::mutex> l(mx);
        lr.clear();
        if (!on) return false;
        b456.clear();
        rs.process(iq, n, b456);
        for (const dect2::cf32& x : b456) {
            fbuf.push_back(x * win[fbuf.size()]);
            if (fbuf.size() < (size_t)kFmFft) continue;
            fft.forward(fbuf.data());
            for (int i = 0; i < kFmFft; i++) acc[(size_t)i] += std::norm(fbuf[(size_t)i]);
            fbuf.clear();
            if (++frames >= kFmLookFrames) look();
        }
        const bool run = active || fmLike;
        if (run != sidesOn) { sidesOn = run; dem.setSides(run ? kKaalFmSideC | kKaalFmSideD : 0); }
        if (run) dem.process(b456.data(), b456.size(), lr);
        for (int i = 0; i < 2; i++) {
            if (!run) break;
            if (active) { dem.takeSide(i ? kKaalFmSideD : kKaalFmSideC, sideBb[i]); continue; }
            dem.takeSide(i ? kKaalFmSideD : kKaalFmSideC, dbuf[i]);
            for (size_t o = 0; o + 512 <= dbuf[i].size(); o += 512) {
                std::vector<dect2::cf32> f(dbuf[i].begin() + (long)o, dbuf[i].begin() + (long)o + 512);
                for (int j = 0; j < 512; j++) f[(size_t)j] *= (float)(0.5 - 0.5 * std::cos(6.283185307179586 * j / 512));
                fftD.forward(f.data());
                for (int j = 0; j < 512; j++) dacc[i][(size_t)j] += std::norm(f[(size_t)j]);
                if (i == 0) dframes++;
            }
            dbuf[i].erase(dbuf[i].begin(), dbuf[i].begin() + (long)(dbuf[i].size() / 512 * 512));
        }
        if (!active && dframes >= 40) lookBlocks();
        if (!run) { blocks = false; dframes = 0; }
        if (!active) lr.clear();
        giveUp = active && !sideLocked ? giveUp + dt : 0;
        const bool heard = active ? (dem.stereo() || blocks || sideLocked) && giveUp < 10 : blocks && dem.stereo();
        heardFor = heard ? heardFor + dt : 0;
        lostFor = heard ? 0 : lostFor + dt;
        return heard;
    }
    void setActive(bool a) { std::lock_guard<std::mutex> l(mx); active = a; dem.setSides(a ? kKaalFmSideC | kKaalFmSideD : 0); heardFor = lostFor = 0; if (!a && out) out->flush(); }
    void play(float volume, bool muted, bool silent, const std::function<void(const int16_t*, size_t)>& tap) {   // service 1, the FM programme
        std::lock_guard<std::mutex> l(mx);
        if (lr.empty()) return;
        float pk = 0;
        for (float x : lr) pk = std::max(pk, std::fabs(x));
        level = pk;
        const size_t frames2 = lr.size() / 2;
        if (tap) {
            std::vector<int16_t> m(frames2);
            for (size_t i = 0; i < frames2; i++) m[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, 0.5f * (lr[2 * i] + lr[2 * i + 1]))) * 32767.f);
            tap(m.data(), m.size());
        }
        if (silent) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); out->setStartThreshold(4800); }
        out->setVolume(volume);
        out->setMuted(muted);
        out->setStartThreshold(4800);   // AudioOut otherwise waits for 0.8 s after a pause, which flushing at 0.5 s never reaches: silence
        if (out->bufferedFrames() > 48000 / 2) out->flush();
        tmp.resize(lr.size());
        for (size_t i = 0; i < lr.size(); i++) tmp[i] = std::max(-1.f, std::min(1.f, lr[i]));
        out->write(tmp.data(), (int)frames2);
    }
};

// KAAN (kaan/include/kaan/kaan.h): the owner's analog audio mode, 12 kHz wide, mono sound to 5 kHz. The input at 24 kHz into the demodulator,
// which says locked once it has found the spreading wave's timing: noise, a carrier or a KAAL signal never gives it that. Locked for kKaanTakeAfter
// with nothing else playing: the lane takes the speaker; it drops after kKaanLoseAfter unlocked or when another lane or station takes it.
// The demodulator runs on every input while searching, like the KAAL-AM lane: measured 0.3 % of one core on noise, 1.6 % locked.
constexpr double kKaanTakeAfter = 1.0, kKaanLoseAfter = 2.0;
constexpr double kKaanRetuneHz = 1500.0;   // a smaller dial step stays inside the demodulator's own pull-in: it keeps its lock
struct KaanLane {
    std::mutex mx;   // the feeding thread and configure() / view building
    dect2::RationalResampler rs, up;   // input -> 24 kHz; the sound 24 -> 48 kHz
    kaan::Demodulator dem;
    std::vector<dect2::cf32> b24, a24, a48;
    std::vector<float> left, right, lr, tmp;
    std::unique_ptr<dect2::AudioOut> out;
    double heardFor = 0, lostFor = 0;
    bool active = false;   // set under AutoReceiver's mutex
    float level = 0, snrDb = 0;
    void configure(double r) {
        std::lock_guard<std::mutex> l(mx);
        rs.configure(r, kaan::kFs); rs.reset(); up.configure(kaan::kFs, 48000); up.reset(); dem.reset();
        heardFor = lostFor = 0; active = false; level = 0; snrDb = 0; lr.clear();
        if (out) out->flush();
    }
    // feeds; true when KAAN is heard (the demodulator has its timing)
    bool feed(const dect2::cf32* iq, size_t n, double dt) {
        std::lock_guard<std::mutex> l(mx);
        b24.clear();
        if (rs.passthrough()) b24.assign(iq, iq + n); else rs.process(iq, n, b24);
        left.resize(b24.size()); right.resize(b24.size());
        dem.process(reinterpret_cast<const kaan::cf*>(b24.data()), b24.size(), left.data(), right.data());
        const kaan::DemodStatus st = dem.status();
        snrDb = (float)st.snrDb;
        lr.clear();
        if (active) {   // only the playing lane brings its sound to 48 kHz
            a24.resize(left.size());
            for (size_t i = 0; i < left.size(); i++) a24[i] = dect2::cf32(left[i], 0.f);
            a48.clear();
            up.process(a24.data(), a24.size(), a48);
            lr.resize(2 * a48.size());
            for (size_t i = 0; i < a48.size(); i++) lr[2 * i] = lr[2 * i + 1] = a48[i].real();
        }
        heardFor = st.locked ? heardFor + dt : 0;
        lostFor = st.locked ? 0 : lostFor + dt;
        return st.locked;
    }
    void setActive(bool a) { std::lock_guard<std::mutex> l(mx); active = a; heardFor = lostFor = 0; up.reset(); if (!a && out) out->flush(); }
    void play(float volume, bool muted, bool silent, const std::function<void(const int16_t*, size_t)>& tap) {
        std::lock_guard<std::mutex> l(mx);
        if (lr.empty()) return;
        float pk = 0;
        for (float x : lr) pk = std::max(pk, std::fabs(x));
        level = pk;
        const size_t frames = lr.size() / 2;
        if (tap) {
            std::vector<int16_t> m(frames);
            for (size_t i = 0; i < frames; i++) m[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, lr[2 * i])) * 32767.f);
            tap(m.data(), m.size());
        }
        if (silent) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); out->setStartThreshold(4800); }
        out->setVolume(volume);
        out->setMuted(muted);
        out->setStartThreshold(4800);   // AudioOut otherwise waits for 0.8 s after a pause, which flushing at 0.5 s never reaches: silence
        if (out->bufferedFrames() > 48000 / 2) out->flush();
        tmp.resize(lr.size());
        for (size_t i = 0; i < lr.size(); i++) tmp[i] = std::max(-1.f, std::min(1.f, lr[i]));
        out->write(tmp.data(), (int)frames);
    }
};

// KAAN stereo (kaan_wide.h): analog stereo to 15 kHz, 38 kHz wide, its music visible on the waterfall. The demodulator says locked
// for nothing else, so the lane takes the speaker almost at once. Otherwise as the KAAN lane.
constexpr double kKaanWideTakeAfter = 0.1, kKaanWideLoseAfter = 2.0;
struct KaanWideLane {
    std::mutex mx;   // the feeding thread and configure() / view building
    KaanWideDemodulator dem;
    KaanDataReceiver data;   // the station's name, the song and a small picture, next to the sound
    std::vector<uint8_t> packet;
    std::vector<float> lr, tmp;
    std::unique_ptr<dect2::AudioOut> out;
    double heardFor = 0, lostFor = 0;
    bool active = false;   // set under AutoReceiver's mutex
    float level = 0, snrDb = 0;
    void configure(double r) {
        std::lock_guard<std::mutex> l(mx);
        dem.configure(r); dem.setListen(false);
        heardFor = lostFor = 0; active = false; level = 0; snrDb = 0; lr.clear(); data.reset();
        if (out) out->flush();
    }
    bool feed(const dect2::cf32* iq, size_t n, double dt) {
        std::lock_guard<std::mutex> l(mx);
        lr.clear();
        dem.process(iq, n, lr);
        while (dem.takePacket(packet)) data.take(packet);
        const KaanWideStatus st = dem.status();
        snrDb = (float)st.snrDb;
        heardFor = st.locked ? heardFor + dt : 0;
        lostFor = st.locked ? 0 : lostFor + dt;
        return st.locked;
    }
    void retuned(double d) { std::lock_guard<std::mutex> l(mx); dem.retuned(d); }
    void setActive(bool a) { std::lock_guard<std::mutex> l(mx); active = a; dem.setListen(a); heardFor = lostFor = 0; if (!a) data.reset(); if (!a && out) out->flush(); }
    void play(float volume, bool muted, bool silent, const std::function<void(const int16_t*, size_t)>& tap) {
        std::lock_guard<std::mutex> l(mx);
        if (lr.empty()) return;
        float pk = 0;
        for (float x : lr) pk = std::max(pk, std::fabs(x));
        level = std::min(1.f, pk);
        const size_t frames = lr.size() / 2;
        if (tap) {
            std::vector<int16_t> m(frames);
            for (size_t i = 0; i < frames; i++) m[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, 0.5f * (lr[2 * i] + lr[2 * i + 1]))) * 32767.f);
            tap(m.data(), m.size());
        }
        if (silent) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); }
        out->setVolume(volume);
        out->setMuted(muted);
        out->setStartThreshold(7200);   // the sound comes in blocks of 40 ms; resume soon after a pause, as in the KAAL-AM lane
        if (out->bufferedFrames() > 48000 / 2) out->flush();
        tmp.resize(lr.size());
        for (size_t i = 0; i < lr.size(); i++) tmp[i] = std::max(-1.f, std::min(1.f, lr[i]));
        out->write(tmp.data(), (int)frames);
    }
};

// KAAN-TV (kaan/tv.h): television, 470 kHz wide. The input goes to 512 kHz; slower than that it cannot hold the signal (no lane). The pictures
// go to the window through TvFrames, the sound (30.72 kHz) out at 48 kHz like the other lanes', the station's packets as KAAN stereo's.
constexpr double kTvTakeAfter = 0.3, kTvLoseAfter = 2.0;
struct TvLane {
    std::mutex mx;
    std::unique_ptr<kaan::TvDemodulator> dem;   // null: the input is too slow
    dect2::RationalResampler in, up;            // input -> 512 kHz; sound 30.72 -> 48 kHz (left real, right imaginary)
    std::vector<dect2::cf32> buf, snd, sndUp;
    std::vector<float> got, lr, tmp;
    std::vector<uint8_t> frame, block, packet;
    TvDataJoiner join;
    KaanDataReceiver data;
    std::shared_ptr<TvFrames> frames = std::make_shared<TvFrames>();
    std::unique_ptr<dect2::AudioOut> out;
    double heardFor = 0, lostFor = 0;
    bool active = false;
    float level = 0, snrDb = 0;
    kaan::TvStatus st;
    int soundProfile = 0;   // the profile `up` was made for
    void configure(double r) {
        std::lock_guard<std::mutex> l(mx);
        dem.reset();
        if (r >= kaan::kTvFs - 1 && in.configure(r, kaan::kTvFs) && up.configure(kaan::tvSoundFs(0), 48000.0)) dem = std::make_unique<kaan::TvDemodulator>();
        heardFor = lostFor = 0; active = false; level = 0; snrDb = 0; st = kaan::TvStatus(); soundProfile = 0; lr.clear(); data.reset(); join.reset(); frames->clear();
        if (out) out->flush();
    }
    bool feed(const dect2::cf32* iq, size_t n, double dt) {
        std::lock_guard<std::mutex> l(mx);
        lr.clear();
        if (!dem) return false;
        const dect2::cf32* p = iq;
        size_t m = n;
        if (!in.passthrough()) { buf.clear(); in.process(iq, n, buf); p = buf.data(); m = buf.size(); }
        dem->process(reinterpret_cast<const std::complex<float>*>(p), m);
        st = dem->status();
        if (st.profile != soundProfile && st.locked) {   // the sender changed profile (or it was found): the sound's rate and the data blocks follow
            soundProfile = st.profile;
            up.configure(kaan::tvSoundFs(soundProfile), 48000.0);
            join.reset();
        }
        kaan::TvShape s;
        while (dem->takeFrame(frame, s)) if (active) frames->push(frame, s, TvFrames::Clock::now(), st.profile);
        while (dem->takeData(block)) if (join.take(block, packet)) data.take(packet);
        if (dem->soundReady()) {
            dem->takeSound(got);
            if (active) {
                snd.resize(got.size() / 2);
                for (size_t i = 0; i < snd.size(); i++) snd[i] = dect2::cf32(got[2 * i], got[2 * i + 1]);
                sndUp.clear();
                up.process(snd.data(), snd.size(), sndUp);
                lr.resize(2 * sndUp.size());
                for (size_t i = 0; i < sndUp.size(); i++) { lr[2 * i] = sndUp[i].real(); lr[2 * i + 1] = sndUp[i].imag(); }
            }
        }
        snrDb = (float)st.snrDb;
        const bool locked = st.locked && st.groups > 0;
        heardFor = locked ? heardFor + dt : 0;
        lostFor = locked ? 0 : lostFor + dt;
        return locked;
    }
    void retuned(double d) {   // the channel moved: looked for again (a small step is followed by the receiver itself)
        std::lock_guard<std::mutex> l(mx);
        if (std::fabs(d) < 1000.0 || !dem) return;
        dem->reset(); heardFor = 0; join.reset(); frames->clear();
    }
    void setActive(bool a) {
        std::lock_guard<std::mutex> l(mx);
        active = a; heardFor = lostFor = 0;
        if (!a) { data.reset(); join.reset(); frames->clear(); if (out) out->flush(); }
    }
    void play(float volume, bool muted, bool silent, const std::function<void(const int16_t*, size_t)>& tap) {
        std::lock_guard<std::mutex> l(mx);
        if (lr.empty()) return;
        float pk = 0;
        for (float x : lr) pk = std::max(pk, std::fabs(x));
        level = std::min(1.f, pk);
        const size_t n = lr.size() / 2;
        if (tap) {
            std::vector<int16_t> mo(n);
            for (size_t i = 0; i < n; i++) mo[i] = (int16_t)std::lround(std::max(-1.f, std::min(1.f, 0.5f * (lr[2 * i] + lr[2 * i + 1]))) * 32767.f);
            tap(mo.data(), mo.size());
        }
        if (silent) return;
        if (!out) { out = std::make_unique<dect2::AudioOut>(); out->start(48000); }
        out->setVolume(volume);
        out->setMuted(muted);
        out->setStartThreshold(14400);   // the sound comes in blocks of 0.2 s
        if (out->bufferedFrames() > 48000) out->flush();
        tmp.resize(lr.size());
        for (size_t i = 0; i < lr.size(); i++) tmp[i] = std::max(-1.f, std::min(1.f, lr[i]));
        out->write(tmp.data(), (int)n);
    }
};

struct AutoReceiver::Impl {
    AmLane am;
    FmLane fm;
    KaanLane kn;   // (not "kaan": the namespace)
    KaanWideLane kw;
    TvLane tv;     // KAAN-TV
    LiteLane lite;   // KAAL-Lite: plays its own voice (not while another lane plays)
    LiteHfLane liteHf;   // KAAL-Lite, Fading HF speed: the same samples, the long-block receiver
    KacwLane kacw; // KACW: only in its own mode
    KvoiceLane kvoice; // KAAN-Voice: only in its own mode
    KaanAmLane kaanam; // KAAN-AM stereo: only in its own mode
    KasiLane kasi; // KASI: only in its own mode
#ifdef KAAL_HAVE_KAHY
    KahyLane kahy; // KAHY-TV: only in its own mode (the same view as KAVL, 512 kS/s and up)
#endif
    KavlLane kavl; // KAVL video: only in its own mode (its own thread, plays its own sound)
    HfLane hf;     // KAAL-HF: no sound, so it never takes the speaker; shown when nothing plays
    KamsLane kams; // KAMS (mode 8 only): text messages, no sound
    KasaLane kasa; // KASA: the same, no sound
    KapsLane kaps; // KAPS (mode 9 only): position beacons, no sound
    std::string amName, amCall;   // the KAAL-AM block's station name and callsign, last seen (view thread only)
    std::unique_ptr<KaalmRx> fmSide[2];   // KAAL-FM services 2 and 3 (blocks C and D), only while the lane plays; fed and released on the feeding thread
    bool fmSeen[2] = {false, false};      // that block has been decoded since the lane took over
    int fmService = 0;                    // 0 the FM programme, 1 C, 2 D
    std::unique_ptr<KaalmRx> amBlock;     // the KAAL-M block of a KAAL-AM 1.8 signal, while a carrier is held; fed and released like fmSide
    bool amBlockLive = false;             // the lane plays and the block decodes: its digital stereo is heard, not the AM sound
    bool fmRetuned = false;
    bool wasSteady = false;   // feeding thread only
    mutable std::mutex mu;
    bool asyncWanted = false;
    double pubAt = -1e9;   // stream time of the last published view
    int pubKey = -100;     // which lane / receiver it showed
    struct Music { ProfileId id; bool variant = false; std::unique_ptr<KaalmRx> rx; double idleFor = 0; bool hold = false; };
    std::vector<std::unique_ptr<KaalmRx>> dead;   // released receivers, destroyed by the next feed() outside mu (a click must never wait for a receiver to stop)
    ResampleHub hub;                        // one resampled copy per OFDM rate for all the music receivers
    std::vector<Music> music;               // legacy first, then every width variant (receiver null while not a candidate)
    std::vector<double> lockedFor;          // index 0 unused (it was the voice decoder), 1.. = music
    WidthDetector det;
    uint64_t seenSeq = 0;
    int mode = 0;                           // setMode(): 0 all kinds, else only that one
    bool newerSeen = false;                 // a receiver met a station this build cannot read (it may be released since): kept until a lock, a reset or a retune
    int rateSeen = 0;                       // ... one that needs this sample rate
    double searchFor = 0;                   // stream seconds with no receiver picked
    double searchedSec = 0;                 // the same, not started again when the centre moves
    double inRate = 250000, lostFor = 0, betterFor = 0, streamSec = 0, heldFor = 0;
    uint64_t troublesSeen = 0;              // of the picked receiver
    double troubledAt = -1e9;               // stream time of its last lost or repaired frame
    int active = -1, betterIdx = -1, slot = 0;    // 1.. = music (0 is never picked)
    float volume = 0.8f;
    bool muted = false, silent = false, rec = false;
    std::string recDir;
    std::function<void(const int16_t*, size_t)> tap;
    std::function<void(const int16_t*, size_t, int)> ratedTap;
    KaalmRx::DataSink dataSink;
    double shiftHz = 0;                     // auto-centre: the music receivers hear the input moved down by this much
    double shiftPhase = 0, lastCentre = 1e12;
    uint64_t centreSeq = 0;
    std::vector<dect2::cf32> shifted;       // feeding thread only
    mutable std::mutex vmu;   // guards snap only, held for a pointer copy: the window thread never waits on mu (feed() holds it while it asks the receivers)
    std::shared_ptr<const AutoView> snap = std::make_shared<const AutoView>();

    Impl() {
        for (ProfileId id : kLegacy) { Music m; m.id = id; music.push_back(std::move(m)); }   // built by ensureMusic() when a KAAL-M mode is on: each one holds several MB
        for (int st = 1; st <= dect2::kaalm::kMaxVariantStations; st++)
            for (ProfileId id : dect2::kaalm::profileList(st)) { Music m; m.id = id; m.variant = true; music.push_back(std::move(m)); }
        lockedFor.assign(music.size() + 1, 0.0);
        det.configure(inRate);
        applyAudio();
    }
    int variantIndex(ProfileId id) const {
        for (size_t i = 0; i < music.size(); i++) if (music[i].variant && music[i].id == id) return (int)i;
        return -1;
    }
    int variantReceivers() const {
        int n = 0;
        for (const auto& m : music) if (m.variant && m.rx) n++;
        return n;
    }
    void applyAudio() {
        const int act = am.active || fm.active ? -2 : active;   // KAAL-AM or KAAL-FM playing: no other receiver is heard
        for (size_t i = 0; i < music.size(); i++) {
            if (!music[i].rx) continue;
            const int a = (int)i + 1;
            music[i].rx->setSilent(silent); music[i].rx->setActive(act == a); music[i].rx->setVolume(volume); music[i].rx->setMuted(muted);
            music[i].rx->setRecordDir(recDir); music[i].rx->setRecording(rec && active == a);
            music[i].rx->setPlaySlot(slot);
        }
        if (amBlock) {
            const bool on = am.active && amBlockLive;
            amBlock->setSilent(silent); amBlock->setActive(on); amBlock->setVolume(volume); amBlock->setMuted(muted);
            amBlock->setRecordDir(recDir); amBlock->setRecording(rec && on); amBlock->setPlaySlot(0);
        }
        fmService = std::max(0, std::min(2, slot));
        for (int i = 0; i < 2; i++) {
            KaalmRx* k = fmSide[i].get();
            if (!k) continue;
            const bool on = fm.active && fmService == i + 1;
            k->setSilent(silent); k->setActive(on); k->setVolume(volume); k->setMuted(muted);
            k->setRecordDir(recDir); k->setRecording(rec && on); k->setPlaySlot(0);
        }
    }
    // KAAL-FM takes the speaker (true) or gives it back: one KAAL-M receiver per block while it plays, service 1 first
    void setFm(bool on) {
        fm.setActive(on);
        for (int i = 0; i < 2; i++) {
            if (fmSide[i]) { fmSide[i]->setActive(false); fmSide[i]->setSilent(true); dead.push_back(std::move(fmSide[i])); }
            fmSeen[i] = false;
            if (!on) continue;
            fmSide[i] = std::make_unique<KaalmRx>((ProfileId)kKaalFmSideProfile);
            fmSide[i]->configure(kKaalFmAudioRate);   // the demodulator brings each block to 48 kHz baseband
            if (asyncWanted) fmSide[i]->setAsync(true);
            if (ratedTap) { auto cb = ratedTap; fmSide[i]->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); }); }
            else if (tap) fmSide[i]->setAudioTap(tap);
            if (dataSink) fmSide[i]->setDataSink(dataSink);
        }
        if (on) { slot = 0; active = -1; }
        applyAudio();
    }
    // KAAL-AM 1.8: a receiver for the block below the carrier (on) or none
    void setAmBlock(bool on) {
        if (amBlock) { amBlock->setActive(false); amBlock->setSilent(true); dead.push_back(std::move(amBlock)); }
        amBlockLive = false;
        { std::lock_guard<std::mutex> l(am.mx); am.blockOn = on; am.blockSeen = false; am.blockBb.clear(); }
        if (on) {
            amBlock = std::make_unique<KaalmRx>((ProfileId)kKaalAmBlockProfile);
            amBlock->configure(kKaalAmRate);   // the demodulator brings the block to 48 kHz baseband
            if (asyncWanted) amBlock->setAsync(true);
            if (ratedTap) { auto cb = ratedTap; amBlock->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); }); }
            else if (tap) amBlock->setAudioTap(tap);
            if (dataSink) amBlock->setDataSink(dataSink);
        }
        applyAudio();
    }
    void start(size_t i) {
        Music& m = music[i];
        if (m.rx) return;
        m.rx = std::make_unique<KaalmRx>(m.id);
        m.rx->setHub(&hub);
        m.rx->configure(inRate);
        if (asyncWanted) m.rx->setAsync(true);   // like the others: or its decoding holds up the radio's thread and the lock
        if (ratedTap) { auto cb = ratedTap; m.rx->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); }); }
        else if (tap) m.rx->setAudioTap(tap);
        if (dataSink) m.rx->setDataSink(dataSink);
        m.idleFor = 0;
        applyAudio();
    }
    // The KAAL-M receivers exist only while the mode listens for KAAL-M (Auto or KAAL-M): the legacy ones are built on the first feed, all
    // of them are released when another kind is chosen (a station they held stops, as when the kind changes while one plays).
    void ensureMusic() {
        for (size_t i = 0; i < music.size(); i++)
            if (!music[i].variant && !music[i].rx) start(i);
    }
    void dropMusic() {
        for (size_t i = 0; i < music.size(); i++) if (music[i].rx) release(i);
        if (active > 0) { active = -1; lostFor = 0; applyAudio(); }
    }
    void release(size_t i) {
        if (music[i].rx) { music[i].rx->setActive(false); music[i].rx->setSilent(true); dead.push_back(std::move(music[i].rx)); }
        lockedFor[i + 1] = 0;
    }
    // The view while KAAL-FM plays: three tabs, 1 the FM programme (RDS), 2 and 3 the KAAL-M stations of blocks C and D (their covers are owned by
    // services 2 and 3). The selected one fills the view's own fields.
    void fmView(AutoView& v) {
        bool st;
        KaalFmText tx;
        float cnr, lvl;
        { std::lock_guard<std::mutex> l(fm.mx); st = fm.dem.stereo(); tx = fm.dem.text(); cnr = fm.cnrDb; lvl = fm.level; }
        std::string ps = tx.ps;
        while (!ps.empty() && ps.back() == ' ') ps.pop_back();
        v.kind = AutoKind::Music;
        v.profileText = "KAAL-FM";
        v.broadcastName = ps.empty() ? std::string("KAAL-FM") : ps;
        AutoStationTab a;
        a.name = v.broadcastName; a.live = st || cnr >= 10; a.nowPlaying = tx.radioText;
        a.format = !a.live ? "Signal lost" : st ? "FM stereo" : "FM mono";
        v.stations.push_back(a);
        KaalmRxView k[2];
        for (int i = 0; i < 2; i++) {
            AutoStationTab t;
            t.name = i ? "Station 3" : "Station 2";
            float s = 0;
            if (fmSide[i]) {
                k[i] = fmSide[i]->view();
                t.live = fmSide[i]->lockInfo(s);
                fmSeen[i] = fmSeen[i] || t.live;
            }
            const KaalmRxView& kv = k[i];
            if (!kv.stationName.empty()) t.name = kv.stationName;
            t.callsign = kv.callsign; t.nowPlaying = kv.nowPlaying; t.bio = kv.bio; t.serviceBio = kv.serviceBio; t.theme = kv.theme; t.guide = kv.guide;
            t.format = t.live ? (!kv.slotInfo.empty() && !kv.slotInfo[0].format.empty() ? kv.slotInfo[0].format : std::string("32 kbit/s stereo"))
                              : fmSeen[i] ? "Signal lost" : "Searching...";
            v.stations.push_back(std::move(t));
            for (const KaalmPicture& pic : kv.pictures) { KaalmPicture q = pic; q.owner = i + 2; v.pictures.push_back(std::move(q)); }
            v.pictureSeq += kv.pictureSeq * (i ? 1000003ull : 1ull);
            v.lyrics[i + 1] = kv.lyrics[0]; v.thumbs[i + 1] = kv.thumbs[0];
        }
        v.selected = fmService;
        const AutoStationTab& sel = v.stations[(size_t)fmService];
        v.stationName = sel.name; v.callsign = sel.callsign; v.nowPlaying = sel.nowPlaying; v.bio = sel.bio; v.serviceBio = sel.serviceBio; v.theme = sel.theme; v.format = sel.format; v.guide = sel.guide;
        if (fmService == 0) {
            v.quality = st ? "Stereo" : "Mono";
            v.bandwidthHz = 2 * kKaalFmEdgeHz;
            v.snrDb = cnr;
            v.level = lvl;
            if (!sel.live) v.status = "Signal lost";
        } else {
            const KaalmRxView& kv = k[fmService - 1];
            v.quality = qualityText(kv);
            v.country = kv.country; v.language = kv.language;
            v.points = kv.points; v.snrDb = kv.snrDb; v.concealed = kv.groupsConcealed; v.soundGaps = kv.soundGaps; v.bandwidthHz = kv.bandwidthHz; v.needDb = kv.needDb; v.level = kv.level;
            v.info = kv.info; v.file = kv.file; v.alert = kv.alert;
            v.recording = kv.recording; v.recordPath = kv.recordPath;
            if (kv.selected >= 0 && kv.selected < (int)kv.slotInfo.size()) v.sentWith = kv.slotInfo[(size_t)kv.selected].sentWith;
            if (!sel.live) v.status = fmSeen[fmService - 1] ? "Signal lost" : "Locked, buffering...";
            else if (lockedStatus(kv) != "Locked, buffering...") v.status = lockedStatus(kv);
        }
    }
    // Auto-centre: a station tuned too far off to be found is moved to the middle for the music receivers.
    void autoCentre() {
        const WidthResult& r = det.result();
        if (r.seq == centreSeq) return;
        centreSeq = r.seq;
        double c = r.widthHz > 0 && !r.fillsSpan && !r.candidates.empty() ? r.centreHz : 1e12;
        // The whole band sits in the middle already and only a part of it does not: most likely one signal with a hole cut by fading. It stays where it is
        // until that has been given a fair try.
        if (c < 1e11 && std::fabs(r.wholeCentreHz) < kCentreWhole && searchedSec < kCentreTrust) c = 0;
        searchedSec = active >= 0 ? 0 : searchedSec + 0.5;   // an estimate comes every half second
        const bool agreed = std::fabs(c - lastCentre) <= kCentreAgree;
        lastCentre = c;
        if (active >= 0 || searchFor < kCentreAfter || c > 1e11 || !agreed || std::fabs(c - shiftHz) < kCentreMin) return;
        shiftHz = std::fabs(c) < kCentreMin ? 0 : c;
        searchFor = 0;   // give the receivers the same time at the new place before moving again
        for (auto& k : music) if (k.rx) k.rx->retuned(1e9);   // what they have heard so far was somewhere else
    }
    // Starts the receivers the detector names, releases the ones nobody asks for any more.
    void updateVariants(double dt) {
        const bool frozen = active > 0 && lostFor <= 0 && lockedFor[(size_t)active] >= kFreezeAfter;
        searchFor = active < 0 && !fm.active ? searchFor + dt : 0;   // KAAL-FM playing is no search (its blocks are no reason to move or widen)
        std::vector<char> want(music.size(), 0);   // receivers a long search asks for besides the detector's candidates
        if (!frozen && searchFor > kWideAfter) {
            const double w = det.result().widthHz;
            // One receiver finds every protection level of its rate. The weakest levels hardly stand out of the noise: the detector may see no width at all.
            for (size_t i = 0; i < music.size(); i++)
                if (music[i].variant && dect2::kaalm::profileById(music[i].id).variant == dect2::kaalm::SignalVariant::Strong && !dect2::kaalm::protectionLevels(music[i].id).empty()) want[i] = 1;
            if (w > 0) {
                std::vector<std::pair<double, size_t>> nearby;
                for (size_t i = 0; i < music.size(); i++) {
                    if (!music[i].variant) continue;
                    const double pw = dect2::kaalm::profileById(music[i].id).widthHz();
                    if (pw >= 0.5 * w && pw <= 2.0 * w) nearby.push_back({std::fabs(pw - w), i});
                }
                std::sort(nearby.begin(), nearby.end());
                for (size_t k = 0; k < nearby.size() && k < (size_t)kWideMax; k++) want[nearby[k].second] = 1;
            }
            if (searchFor > kRotateAfter) {
                std::vector<size_t> all;
                for (size_t i = 0; i < music.size(); i++) if (music[i].variant) all.push_back(i);
                const size_t groups = (all.size() + kRotateGroup - 1) / kRotateGroup;
                const size_t g = groups ? (size_t)((searchFor - kRotateAfter) / kRotateSlot) % groups : 0;
                for (size_t k = g * kRotateGroup; k < all.size() && k < (g + 1) * kRotateGroup; k++) want[all[k]] = 1;
            }
            for (size_t i = 0; i < music.size(); i++)
                if (want[i] && !music[i].rx) { start(i); music[i].hold = true; }
        }
        const WidthResult& r = det.result();
        if (r.seq != seenSeq) {
            seenSeq = r.seq;
            if (!frozen)
                for (ProfileId id : r.candidates) {
                    const int i = variantIndex(id);
                    if (i < 0) continue;
                    if (!music[(size_t)i].rx) start((size_t)i);
                    music[(size_t)i].idleFor = 0; music[(size_t)i].hold = false;
                }
        }
        for (size_t i = 0; i < music.size(); i++) {
            Music& m = music[i];
            if (!m.variant || !m.rx) continue;
            if (active == (int)i + 1) { m.idleFor = 0; m.hold = false; continue; }
            if (m.hold && !want[i]) { release(i); m.hold = false; continue; }   // a long-search receiver goes when its turn is over
            if (frozen) { release(i); continue; }
            float snr = 0;
            if (m.rx->lockInfo(snr)) m.idleFor = 0; else m.idleFor += dt;
            if (m.idleFor > kDropAfter) release(i);
        }
    }
};

AutoReceiver::AutoReceiver() : p_(new Impl) {}
AutoReceiver::~AutoReceiver() = default;

int AutoReceiver::choose(int active, const std::vector<Cand>& c, double lostFor, double& betterFor, int& betterIdx, double dt) {
    int best = -1;
    for (size_t i = 0; i < c.size(); i++)
        if (c[i].locked && c[i].lockedFor >= kNeedLocked && (best < 0 || c[i].snr > c[(size_t)best].snr)) best = (int)i;
    if (active < 0) { betterFor = 0; betterIdx = -1; return best; }
    if (lostFor > kHoldLost) { betterFor = 0; betterIdx = -1; return best; }
    if (best >= 0 && best != active && (!c[(size_t)active].locked || c[(size_t)best].snr > c[(size_t)active].snr + kBetterDb)) {
        betterFor = betterIdx == best ? betterFor + dt : dt; betterIdx = best;
        if (betterFor >= kBetterFor) { betterFor = 0; betterIdx = -1; return best; }
    } else { betterFor = 0; betterIdx = -1; }
    return active;
}

void AutoReceiver::configure(double r) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.inRate = r;
    m.setAmBlock(false);
    m.am.configure(r);
    m.setFm(false);
    m.fm.configure(r);
    m.kn.configure(r);
    m.kw.configure(r);
    m.tv.configure(r);
    m.hf.configure(r);
    m.kams.configure(r);
    m.kasa.configure(r);
    m.lite.configure(r);
    m.liteHf.configure(r);
    m.kacw.configure(r);
    m.kaps.configure(r);
    m.kasi.configure(r);
    m.kvoice.configure(r);
    m.kaanam.configure(r);
    m.kavl.configure(r);
#ifdef KAAL_HAVE_KAHY
    m.kahy.configure(r);
#endif
    for (auto& k : m.music) if (k.rx) k.rx->configure(r);
    m.det.configure(r);
}
void AutoReceiver::reset() {
    Impl& m = *p_;
    std::lock_guard<std::mutex> lk(m.mu);
    m.setAmBlock(false);
    m.am.configure(m.inRate);
    m.setFm(false);
    m.fm.configure(m.inRate);
    m.kn.configure(m.inRate);
    m.kw.configure(m.inRate);
    m.tv.configure(m.inRate);
    m.hf.configure(m.inRate);
    m.hf.clear();
    m.kams.configure(m.inRate);
    m.kams.clear();
    m.kasa.configure(m.inRate);
    m.kasa.clear();
    m.lite.configure(m.inRate);
    m.liteHf.configure(m.inRate);
    m.lite.clear();
    m.liteHf.clear();
    m.kacw.configure(m.inRate);
    m.kacw.clear();
    m.kaps.configure(m.inRate);
    m.kaps.clear();
    m.kasi.configure(m.inRate);
    m.kvoice.configure(m.inRate);
    m.kaanam.configure(m.inRate);
    m.kasi.clear();
    m.kavl.configure(m.inRate);
    m.kavl.clear();
#ifdef KAAL_HAVE_KAHY
    m.kahy.configure(m.inRate);
    m.kahy.clear();
#endif
    for (size_t i = 0; i < m.music.size(); i++) {
        if (m.music[i].variant) m.release(i); else if (m.music[i].rx) m.music[i].rx->reset();
    }
    m.det.reset();
    m.newerSeen = false; m.rateSeen = 0;
    m.shiftHz = 0; m.lastCentre = 1e12; m.searchedSec = 0;
    m.active = -1; m.lostFor = 0; m.betterFor = 0; m.betterIdx = -1; m.searchFor = 0; m.heldFor = 0;
    for (double& d : m.lockedFor) d = 0;
}

void AutoReceiver::feed(const dect2::cf32* iq, size_t n) {
    Impl& m = *p_;
    {   // the receivers released since the last block stop here, on the feeding thread, with no lock held
        std::vector<std::unique_ptr<KaalmRx>> bury;
        { std::lock_guard<std::mutex> lk(m.mu); bury.swap(m.dead); }
    }
    // Steady state: the picked receiver is locked and the stream carries one signal, so the others (an OFDM acquisition search each) only burn CPU.
    // They are fed again in a short probe window every kProbePeriod, and at once when the lock is lost or the radio retunes.
    bool steady, held, amOn = false, fmOn = false, knOn = false, kwOn = false, tvOn = false, fmSideLocked = false, amBlockLocked = false;
    int act, mode;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        mode = m.mode;
        if (mode == 0 || mode == 1) m.ensureMusic(); else m.dropMusic();
        if (m.fmRetuned) { m.fmRetuned = false; m.am.configure(m.inRate); m.setAmBlock(false); m.setFm(false); m.fm.configure(m.inRate); }   // KAAL-AM too: another station
        act = m.active;
        held = (act >= 0 && m.lostFor == 0 && m.lockedFor[(size_t)act] >= kSteadyFor) || m.am.active || m.fm.active || m.kn.active || m.kw.active || m.tv.active;
        if (act > 0 && m.music[(size_t)act - 1].rx)
            if (const uint64_t t = m.music[(size_t)act - 1].rx->troubles(); t != m.troublesSeen) { m.troublesSeen = t; m.troubledAt = m.streamSec; }
        // KAAN stereo locked: it fills the channel, no other station can be there. Lost for a moment: everything is looked for again.
        const bool ask = m.tv.active ? m.tv.lostFor > 0.5 : m.kw.active ? m.kw.lostFor > 0.5 : act <= 0 || m.heldFor < kProbeAlways || m.streamSec - m.troubledAt < kProbeTroubled;
        const bool probe = ask && std::fmod(m.streamSec, m.heldFor >= kLongHold ? kProbePeriodLong : kProbePeriod) < kProbeLen;
        steady = held && !probe && !(m.kw.active && m.kw.lostFor > 0.5) && !(m.tv.active && m.tv.lostFor > 0.5);
        amOn = m.am.active;
        fmOn = m.fm.active;
        knOn = m.kn.active;
        kwOn = m.kw.active;
        tvOn = m.tv.active;
        float s;
        for (auto& k : m.fmSide) fmSideLocked = fmSideLocked || (k && k->lockInfo(s));
        amBlockLocked = m.amBlock && m.amBlock->lockInfo(s);
    }
    if (steady && !m.wasSteady)   // the others now wait for the next probe: what they hold is stale by then, and they give its memory back
        for (size_t i = 0; i < m.music.size(); i++)
            if (m.music[i].rx && act != (int)i + 1) m.music[i].rx->retuned(1e9);
    m.wasSteady = steady;
    if (!steady) { dect2::kaalm::rxprof::RxStage st(dect2::kaalm::rxprof::Detect); m.det.feed(iq, n); }   // locked: the width is known, the probe windows keep it fresh
    double shift;
    {
        std::lock_guard<std::mutex> lk(m.mu);
        shift = m.shiftHz;
    }
    const dect2::cf32* mine = iq;
    if (shift != 0) {
        m.shifted.resize(n);
        const double step = -6.283185307179586 * shift / m.inRate;
        std::complex<double> osc = std::polar(1.0, m.shiftPhase), turn = std::polar(1.0, step);
        for (size_t i = 0; i < n; i++) { m.shifted[i] = iq[i] * dect2::cf32((float)osc.real(), (float)osc.imag()); osc *= turn; }
        m.shiftPhase = std::fmod(m.shiftPhase + step * (double)n, 6.283185307179586);
        mine = m.shifted.data();
    }
    m.hub.begin(mine, n, m.inRate);
    for (size_t i = 0; i < m.music.size(); i++)
        if (m.music[i].rx && (mode == 0 || mode == 1) && (!steady || act == (int)i + 1)) m.music[i].rx->feed(mine, n);
    const double dt = (double)n / m.inRate;
    const auto allow = [mode](int k) { return mode == 0 || mode == k; };
    if (allow(2) && (!steady || amOn)) {   // the KAAL-AM lane hears the input as it is (its carrier is where the radio is tuned)
        m.am.feed(iq, n, dt, amBlockLocked);
        if (m.amBlock) {   // amBlock is replaced only on this thread (and by configure / reset, as fmSide)
            std::vector<dect2::cf32> b;
            { std::lock_guard<std::mutex> l(m.am.mx); b.swap(m.am.blockBb); }
            for (size_t o = 0; o < b.size(); o += 4096) m.amBlock->feed(b.data() + o, std::min<size_t>(4096, b.size() - o));
        }
        float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
        if (amOn && !amBlockLocked) m.am.play(vol, mu, si, tp);   // the block decodes: its receiver plays the digital stereo instead
    }
    if (allow(3) && (!steady || fmOn)) {   // the KAAL-FM lane too: its carrier is where the radio is tuned, the blocks -+125 kHz from it
        m.fm.feed(iq, n, dt, fmSideLocked);
        float vol; bool mu, si; int svc; std::function<void(const int16_t*, size_t)> tp;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; svc = m.fmService; }
        if (fmOn) {
            if (svc == 0) m.fm.play(vol, mu, si, tp);
            for (int i = 0; i < 2; i++) {   // fmSide is replaced only on this thread: no lock needed to feed it
                std::vector<dect2::cf32>& b = m.fm.sideBb[i];
                if (m.fmSide[i]) for (size_t o = 0; o < b.size(); o += 4096) m.fmSide[i]->feed(b.data() + o, std::min<size_t>(4096, b.size() - o));   // one large call never locks
                b.clear();
            }
        }
    }
    if (mode == 8) m.kams.feed(iq, n);          // KAMS: only when asked for
    if (!held && allow(11)) {   // KAAL-Lite: the input as it is, tuned as for USB
        float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
        // both receivers hear the same samples; only the one that is inside an over plays (the other is set silent, so a false lock cannot talk over it)
        const LiteView lv = m.lite.view(), hv = m.liteHf.view();
        const bool hfOn = hv.receiving && hv.lastOk > lv.lastOk, liteOn = lv.receiving && lv.lastOk > hv.lastOk;   // the one with the newer good frame
        m.lite.setPlay(vol, mu, si || hfOn, hfOn ? nullptr : tp);
        m.liteHf.setPlay(vol, mu, si || liteOn, liteOn ? nullptr : tp);
        m.lite.feed(iq, n);
        m.liteHf.feed(iq, n);
    }
    if (mode == 16) {   // KAAN-Voice: only when chosen, the radio tuned as for USB
        float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
        m.kvoice.setPlay(vol, mu, si, tp);
        m.kvoice.feed(iq, n);
    }
    if (mode == 17) {   // KAAN-AM stereo: only when chosen, the radio tuned to the carrier
        float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
        m.kaanam.setPlay(vol, mu, si, tp);
        m.kaanam.feed(iq, n);
    }
    if (mode == 13) m.kasi.feed(iq, n);   // KASI: only when chosen, no other lane runs then
    if (mode == 12) m.kacw.feed(iq, n);   // KACW: only when chosen, no other lane runs then
    if (mode == 14) {   // KAVL: only when chosen (a wide signal, nothing else looks for it)
        float vol; bool mu, si;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; }
        m.kavl.setPlay(vol, mu, si);
        m.kavl.feed(iq, n);
    }
#ifdef KAAL_HAVE_KAHY
    if (mode == 15) {   // KAHY-TV: only when chosen (470 kHz wide, nothing else looks for it)
        float vol; bool mu, si;
        { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; }
        m.kahy.setPlay(vol, mu, si);
        m.kahy.feed(iq, n);
    }
#endif
    if (!held && allow(7)) m.hf.feed(iq, n);   // KAAL-HF: the input as it is; not while something plays here
    if (!held && allow(10)) m.kasa.feed(iq, n); // KASA: the same (it follows the tone of each burst itself)
    if (mode == 9) m.kaps.feed(iq, n);          // KAPS: only when asked for
    if (allow(4) && (!steady || knOn)) {   // the KAAN lane: the input as it is (the channel where the radio is tuned)
        m.kn.feed(iq, n, dt);
        if (knOn) {
            float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
            { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
            m.kn.play(vol, mu, si, tp);
        }
    }
    if (allow(5) && (!steady || kwOn)) {   // KAAN stereo: the same, but it finds the signal anywhere in the middle 48 kHz
        m.kw.feed(iq, n, dt);
        if (kwOn) {
            float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
            { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
            m.kw.play(vol, mu, si, tp);
        }
    }
    if (allow(6) && (!steady || tvOn)) {   // KAAN-TV: the input at 512 kHz, as tuned
        m.tv.feed(iq, n, dt);
        if (tvOn) {
            float vol; bool mu, si; std::function<void(const int16_t*, size_t)> tp;
            { std::lock_guard<std::mutex> lk(m.mu); vol = m.volume; mu = m.muted; si = m.silent; tp = m.tap; }
            m.tv.play(vol, mu, si, tp);
        }
    }
    std::lock_guard<std::mutex> lk(m.mu);
    m.streamSec += dt;
    m.heldFor = held ? m.heldFor + dt : 0;
    {   // KAAL-AM takes the speaker when no KAAL-M station plays, and gives it back when it is gone or one does
        const bool take = allow(2) && !m.am.active && !m.fm.active && m.am.heardFor >= kAmTakeAfter && m.active <= 0;
        const bool drop = m.am.active && (m.am.lostFor >= kAmLoseAfter || m.active > 0 || !allow(2));
        if (take || drop) { m.am.active = take; if (take) m.active = -1; m.applyAudio(); }
        // KAAL-AM 1.8: a block receiver while a carrier is held
        const bool want = m.am.carrierFor >= kAmBlockAfter || (m.amBlock && m.am.carrierLostFor < kAmBlockGone);
        if (want != (bool)m.amBlock) m.setAmBlock(want);
        float s = 0;
        const bool live = m.am.active && m.amBlock && m.amBlock->lockInfo(s);
        if (live != m.amBlockLive) { m.amBlockLive = live; m.applyAudio(); }
    }
    {   // KAAL-FM the same way
        const bool take = allow(3) && !m.fm.active && !m.am.active && m.fm.heardFor >= kFmTakeAfter && m.active <= 0;
        const bool drop = m.fm.active && (m.fm.lostFor >= kFmLoseAfter || m.active > 0 || !allow(3));
        if (take || drop) m.setFm(take);
    }
    {   // KAAN: only with nothing else playing; any other lane or station taking over sends it away
        const bool take = allow(4) && !m.kn.active && !m.am.active && !m.fm.active && m.kn.heardFor >= kKaanTakeAfter && m.active <= 0;
        const bool drop = m.kn.active && (m.kn.lostFor >= kKaanLoseAfter || !allow(4) || m.am.active || m.fm.active || m.active > 0);
        if (take || drop) { m.kn.setActive(take); if (take) m.active = -1; m.applyAudio(); }
    }
    {   // KAAN stereo the same way
        const bool take = allow(5) && !m.kw.active && !m.am.active && !m.fm.active && !m.kn.active && m.kw.heardFor >= kKaanWideTakeAfter && m.active <= 0;
        const bool drop = m.kw.active && (m.kw.lostFor >= kKaanWideLoseAfter || !allow(5) || m.am.active || m.fm.active || m.kn.active || m.active > 0);
        if (take || drop) { m.kw.setActive(take); if (take) m.active = -1; m.applyAudio(); }
    }
    {   // KAAN-TV the same way
        const bool take = allow(6) && !m.tv.active && !m.am.active && !m.fm.active && !m.kn.active && !m.kw.active && m.tv.heardFor >= kTvTakeAfter && m.active <= 0;
        const bool drop = m.tv.active && (m.tv.lostFor >= kTvLoseAfter || !allow(6) || m.am.active || m.fm.active || m.kn.active || m.kw.active || m.active > 0);
        if (take || drop) { m.tv.setActive(take); if (take) m.active = -1; m.applyAudio(); }
    }
    if (steady && act >= 0) {   // only the picked receiver ran: its lock time and the view still advance, the switching rule has nothing new to compare
        float s = 0;
        const bool locked = act > 0 && m.music[(size_t)act - 1].rx && m.music[(size_t)act - 1].rx->lockInfo(s);
        m.lockedFor[(size_t)act] = locked ? m.lockedFor[(size_t)act] + dt : 0;
        m.lostFor = locked ? 0 : m.lostFor + dt;
    }
    if (!allow(1) && m.active > 0) { m.active = -1; m.lostFor = 0; m.applyAudio(); }   // another kind was chosen: the KAAL-M station stops
    if (!steady && allow(1)) {
        std::vector<Cand> c(m.music.size() + 1);   // c[0] stays unlocked: the voice decoder's place, gone
        for (size_t i = 0; i < m.music.size(); i++) { float s = 0; c[i + 1].locked = m.music[i].rx && m.music[i].rx->lockInfo(s); c[i + 1].snr = s; }
        for (size_t i = 0; i < c.size(); i++) { m.lockedFor[i] = c[i].locked ? m.lockedFor[i] + dt : 0; c[i].lockedFor = m.lockedFor[i]; }
        m.lostFor = m.active >= 0 && !c[(size_t)m.active].locked ? m.lostFor + dt : 0;
        const int pick = choose(m.active, c, m.lostFor, m.betterFor, m.betterIdx, dt);
        if (pick != m.active) { m.active = pick; m.lostFor = 0; m.applyAudio(); }
    }
    if (m.active > 0 || m.am.active || m.fm.active || m.kn.active || m.kw.active || m.tv.active) { m.newerSeen = false; m.rateSeen = 0; }
    else if (!steady)
        for (auto& k : m.music) {
            bool nw = false; int rate = 0;
            if (!k.rx || !k.rx->cannotRead(nw, rate)) continue;
            m.newerSeen = m.newerSeen || nw; m.rateSeen = std::max(m.rateSeen, rate);
        }
    if (allow(1)) m.updateVariants(dt);
    m.autoCentre();
    {   // feed() runs hundreds of times a second: build the view (a deep copy of pictures, file, lyrics, guide) at most 5 times a second
        // of signal, at once when the playing lane or receiver changes
        const int key = m.fm.active ? -3 : m.am.active ? (m.amBlockLive ? -4 : -2) : m.kn.active ? -5 : m.kw.active ? -6 : m.tv.active ? -7 : m.active * 2 + (m.lostFor <= kHoldLost ? 1 : 0);
        if (key == m.pubKey && m.streamSec - m.pubAt < kViewEverySec && m.snap) return;
        m.pubKey = key;
        m.pubAt = m.streamSec;
    }
    AutoView v;
    std::string locked = "Locked, buffering...";   // or what this build needs to play the station being heard (lockedStatus)
    if (m.fm.active) m.fmView(v);
    else if (m.am.active && m.amBlockLive) {   // KAAL-AM 1.8 with its block decoding: the block's station, in digital stereo
        const KaalmRxView k = m.amBlock->view();
        v.kind = AutoKind::Music;
        v.stationName = !k.stationName.empty() ? k.stationName : !k.broadcastName.empty() ? k.broadcastName : std::string("KAAL-AM");
        v.broadcastName = !k.broadcastName.empty() ? k.broadcastName : v.stationName;
        v.callsign = k.callsign; v.nowPlaying = k.nowPlaying; v.bio = k.bio; v.serviceBio = k.serviceBio; v.theme = k.theme; v.country = k.country; v.language = k.language;
        v.guide = k.guide; v.info = k.info; v.file = k.file; v.alert = k.alert;
        for (int i = 0; i < 8; i++) { v.lyrics[i] = k.lyrics[i]; v.thumbs[i] = k.thumbs[i]; }
        v.pictures = k.pictures; v.pictureSeq = k.pictureSeq + 999000000ull;
        m.amName = v.stationName; m.amCall = v.callsign;   // kept for the AM fallback
        v.quality = k.audioChannels == 1 ? "Digital mono" : "Digital stereo";
        v.format = "AM + digital stereo";
        if (k.selected >= 0 && k.selected < (int)k.slotInfo.size()) v.sentWith = k.slotInfo[(size_t)k.selected].sentWith;
        v.profileText = "KAAL-AM";
        v.bandwidthHz = kKaalAmDigitalWidthHz;
        v.points = k.points; v.snrDb = k.snrDb; v.concealed = k.groupsConcealed; v.soundGaps = k.soundGaps; v.needDb = k.needDb; v.level = k.level;
        v.recording = k.recording; v.recordPath = k.recordPath;
    } else if (m.am.active) {
        v.kind = AutoKind::Music;
        bool st, seen;
        KaalAmText tx;
        { std::lock_guard<std::mutex> l(m.am.mx); st = m.am.dem.stereo(); tx = m.am.dem.text(); seen = m.am.blockSeen; }
        if (seen && tx.stationName.empty()) { tx.stationName = m.amName; tx.callsign = m.amCall; }   // a 1.8 station whose block faded: still its name
        v.stationName = tx.stationName.empty() ? std::string("KAAL-AM") : tx.stationName;
        v.broadcastName = v.stationName;
        v.callsign = tx.callsign;
        v.nowPlaying = tx.nowPlaying;
        v.quality = st ? "Stereo" : "Mono";
        v.format = "AM, sound to 7.3 kHz";
        v.profileText = "KAAL-AM";
        v.bandwidthHz = seen ? kKaalAmDigitalWidthHz : kKaalAmPlainWidthHz;
        v.level = m.am.level;
        v.snrDb = 20.f;
    } else if (m.kn.active) {   // KAAN carries no station text
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = "KAAN";
        v.quality = "Mono";
        v.format = "KAAN analog, sound to 5 kHz";
        v.profileText = "KAAN";
        v.bandwidthHz = kaan::kChannelHz;
        { std::lock_guard<std::mutex> l(m.kn.mx); v.snrDb = m.kn.snrDb; v.level = m.kn.level; }
    } else if (m.tv.active) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = "KAAN-TV";
        v.profileText = "KAAN-TV";
        v.tv = true;
        std::lock_guard<std::mutex> l(m.tv.mx);
        v.bandwidthHz = kaan::tvChannelHz(m.tv.st.profile);
        v.tvPortrait = m.tv.st.shape == kaan::TvShape::Portrait;
        v.tvColour = m.tv.st.colour;
        v.quality = v.tvColour ? "Colour" : "Black and white";
        v.format = std::string("KAAN-TV, ") + (v.tvPortrait ? "portrait" : "landscape") + (v.tvColour ? ", colour" : ", black and white") + ", " + (kaan::tvSoundChannels(m.tv.st.profile) == 2 ? "stereo" : "mono") + " sound";
        v.snrDb = m.tv.snrDb; v.level = m.tv.level;
        v.concealed = m.tv.st.lostGroups;
        const KaanDataReceiver& d = m.tv.data;
        if (!d.name.empty()) v.stationName = v.broadcastName = d.name;
        v.callsign = d.callsign; v.nowPlaying = d.song; v.alert = d.alert;
        if (!d.picture.empty()) {
            KaalmPicture p; p.id = d.pictureId; p.jpeg = d.picture;
            v.pictures = {p}; v.pictureSeq = d.pictureSeq + 997000000ull;
        }
    } else if (m.kw.active) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = "KAAN";
        v.quality = "Stereo";
        v.format = "KAAN analog stereo, sound to 15 kHz";
        v.profileText = "KAAN";
        v.bandwidthHz = kaan::kStereoChannelHz;
        {
            std::lock_guard<std::mutex> l(m.kw.mx);
            v.snrDb = m.kw.snrDb; v.level = m.kw.level;
            const KaanDataReceiver& d = m.kw.data;
            if (!d.name.empty()) v.stationName = v.broadcastName = d.name;
            v.callsign = d.callsign; v.nowPlaying = d.song; v.alert = d.alert;
            if (!d.picture.empty()) {
                KaalmPicture p; p.id = d.pictureId; p.jpeg = d.picture;
                v.pictures = {p}; v.pictureSeq = d.pictureSeq + 998000000ull;
            }
        }
    } else if (m.active > 0 && m.lostFor <= kHoldLost) {
        const KaalmRxView k = m.music[(size_t)m.active - 1].rx->view();
        locked = lockedStatus(k);
        v.kind = AutoKind::Music; v.broadcastName = k.broadcastName; v.profileText = k.profileText; v.stationName = k.stationName; v.callsign = k.callsign;
        v.nowPlaying = k.nowPlaying; v.bio = k.bio; v.serviceBio = k.serviceBio; v.theme = k.theme; v.country = k.country; v.language = k.language;
        v.quality = qualityText(k);
        v.points = k.points; v.snrDb = k.snrDb; v.concealed = k.groupsConcealed; v.soundGaps = k.soundGaps; v.bandwidthHz = k.bandwidthHz; v.levelName = k.levelName; v.needDb = k.needDb; v.level = k.level;
        v.selected = k.selected;
        if (k.selected >= 0 && k.selected < (int)k.slotInfo.size()) { v.format = k.slotInfo[(size_t)k.selected].format; v.sentWith = k.slotInfo[(size_t)k.selected].sentWith; }
        // The station's name rides in every control block, so it is known from the first superframe; the metadata rotation brings the full
        // station name much later (18 to 28 s on one-station signals). Until it does, show the control block's.
        if (!k.slotInfo.empty()) {
            const KaalmSlotView& cs = k.slotInfo[(size_t)std::clamp(k.selected, 0, (int)k.slotInfo.size() - 1)];
            if (v.stationName.empty()) v.stationName = cs.name;
            if (v.broadcastName.empty()) v.broadcastName = cs.name;
            if (v.callsign.empty()) v.callsign = cs.callsign;
        }
        if (k.slots > 1) for (int i = 0; i < k.slots; i++) {
            const KaalmSlotView& sv = k.slotInfo[(size_t)i];
            AutoStationTab t;
            t.name = sv.name; t.live = sv.controlOk;
            t.callsign = sv.callsign; t.nowPlaying = sv.nowPlaying; t.bio = sv.bio; t.serviceBio = sv.serviceBio; t.theme = sv.theme; t.guide = sv.guide; t.format = sv.format;
            if (!sv.stationName.empty()) t.name = sv.stationName;
            v.stations.push_back(std::move(t));
        }
        v.guide = k.guide;
        v.skip = k.skip;
        v.info = k.info; v.alert = k.alert;
        v.file = k.file;
        for (int i = 0; i < 8; i++) { v.lyrics[i] = k.lyrics[i]; v.thumbs[i] = k.thumbs[i]; }
        v.pictures = k.pictures; v.pictureSeq = k.pictureSeq + (uint64_t)m.active * 1000000ull;
        v.recording = k.recording; v.recordPath = k.recordPath;
    }
    v.hf = m.hf.view();
    v.kams = m.kams.view();
    v.kasa = m.kasa.view();
    v.kacw = m.kacw.view();
    v.kaps = m.kaps.view();
    v.kasi = m.kasi.view();
    v.kvoice = m.kvoice.view();
    v.kaanam = m.kaanam.view();
    v.kavl = m.kavl.view();
#ifdef KAAL_HAVE_KAHY
    if (m.mode == 15) v.kavl = m.kahy.view();   // the same picture screen draws both
#endif
    if (v.kind == AutoKind::Searching && v.hf.on) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = !v.hf.station.empty() ? v.hf.station : !v.hf.callsign.empty() ? v.hf.callsign : std::string("KAAL-HF");
        v.callsign = v.hf.callsign;
        v.format = "KAAL-HF, " + v.hf.speed;
        v.profileText = "KAAL-HF";
        v.bandwidthHz = kKaalHfHiHz - kKaalHfLoHz;
        v.snrDb = v.hf.snrDb;
        v.file = v.hf.file;
    }
    v.lite = m.lite.view();
    {   // both receivers hear the same samples: the view is the one with the newer good frame (one that locked on the other speed's signal has none), else the one that heard last
        const LiteView hf = m.liteHf.view();
        if (hf.on && (!v.lite.on || hf.lastOk > v.lite.lastOk || (hf.lastOk == v.lite.lastOk && hf.lastHeard > v.lite.lastHeard))) v.lite = hf;
    }
    if (v.kind == AutoKind::Searching && v.kasa.on) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = !v.kasa.v.callsign.empty() ? v.kasa.v.callsign : std::string("KASA");
        v.callsign = v.kasa.v.callsign;
        v.format = std::string("KASA, ") + (v.kasa.v.profile == dect2::narrow::Profile::Fast ? "Fast" : "Balanced");
        v.profileText = "KASA";
        v.bandwidthHz = 12000;
        v.snrDb = v.kasa.v.snrDb;

    }
    if (v.kind == AutoKind::Searching && v.kavl.on) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = !v.kavl.station.empty() ? v.kavl.station : !v.kavl.callsign.empty() ? v.kavl.callsign : std::string(m.mode == 15 ? "KAHY-TV" : "KAVL");
        v.callsign = v.kavl.callsign;
        v.format = (m.mode == 15 ? "KAHY-TV, " : "KAVL, ") + v.kavl.profile;
        v.profileText = m.mode == 15 ? "KAHY-TV" : "KAVL";
        v.snrDb = (float)v.kavl.snrDb;
    }
    if (v.kind == AutoKind::Searching && v.lite.on) {
        v.kind = AutoKind::Music;
        v.stationName = v.broadcastName = !v.lite.callsign.empty() ? v.lite.callsign : std::string("KAAL-Lite");
        v.callsign = v.lite.callsign;
        v.nowPlaying = v.lite.text;
        v.format = "KAAL-Lite, " + v.lite.speed;
        v.profileText = "KAAL-Lite";
        v.bandwidthHz = 2400;
        v.snrDb = v.lite.snrDb;
    }
    if (v.kind == AutoKind::Searching) {
        int cand = 0;
        float best = 0;
        for (size_t i = 0; i < m.music.size(); i++) {
            if (!m.music[i].rx) continue;
            float snr = 0;   // while searching this runs after every block for every receiver: no full view copies (pictures, guide) for two numbers
            if (m.music[i].rx->syncInfo(snr)) { cand++; best = std::max(best, snr); }
        }
        char t[96];
        std::snprintf(t, sizeof t, "Sync candidates: %d, best SNR seen: %.0f dB", cand, (double)best);
        v.searchNote = t;
        bool sync = false;
        for (size_t i = 0; i < m.music.size(); i++) sync = sync || (m.music[i].rx && m.music[i].rx->streamLocked());
        static const char* const kModeNames[] = {"", "KAAL-M", "KAAL-AM", "KAAL-FM", "KAAN", "KAAN stereo", "KAAN-TV", "KAAL-HF", "KAMS", "KAPS", "KASA", "KAAL-Lite", "KACW", "KASI", "KAVL", "KAHY-TV", "KAAN-Voice", "KAAN-AM stereo"};
        v.status = sync ? "Found signal, syncing..." : m.mode > 0 && m.mode <= 17 ? std::string("Searching for ") + kModeNames[m.mode] + " only..." : std::string("Searching...");
        if (m.mode == 17 && v.kaanam.on) { v.status = v.kaanam.stereo ? "Playing KAAN-AM stereo" : "Playing AM in mono"; v.searchNote.clear(); }
        if (m.mode == 9) { v.status = v.kaps.count() ? "Hearing KAPS beacons" : "Listening for KAPS beacons..."; v.searchNote.clear(); }   // not a search: the beacons come when their stations send
        const std::string cannot = cannotReadText(m.newerSeen, m.rateSeen);
        if (!cannot.empty()) v.status = cannot;
        else if (!sync && m.det.result().fillsSpan && m.det.result().candidates.empty()) {
            char w[128];
            std::snprintf(w, sizeof w, "This signal is wider than this radio can show (%.0f kHz). Use a wider radio to receive all of it.", m.inRate / 1000.0);
            v.status = w;
        }
    } else if (v.kind == AutoKind::Music && m.active > 0 && m.music[(size_t)m.active - 1].rx->lastAudibleSec() < 0) {   // (KAAL-AM has no KAAL-M receiver)
        // the control data of a signal cut off by a narrow radio can still decode while its audio never does: say why, not "buffering"
        if (m.det.result().fillsSpan && m.det.result().candidates.empty()) {
            char w[128];
            std::snprintf(w, sizeof w, "This signal is wider than this radio can show (%.0f kHz). Use a wider radio to receive all of it.", m.inRate / 1000.0);
            v.status = w;
            v.kind = AutoKind::Searching;
        } else v.status = locked;
    }
    v.detectedWidthHz = m.det.result().widthHz;
    v.signal = v.kind == AutoKind::Searching ? 0.f : std::max(0.f, std::min(1.f, v.snrDb / 30.f));
    auto sp = std::make_shared<const AutoView>(std::move(v));
    std::lock_guard<std::mutex> vl(m.vmu);
    m.snap = std::move(sp);
}

bool AutoReceiver::status(dect2::KaalDecoderStatus& o) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> lk(m.mu);
    o = dect2::KaalDecoderStatus();
    if (m.active > 0) { m.music[(size_t)m.active - 1].rx->status(o); o.cfoHz += (float)m.shiftHz; return true; }
    o.state = 1;
    if (m.fm.active || m.kn.active || m.kw.active || m.tv.active) { const auto v = viewShared(); o.state = 2; o.snrDb = v->snrDb; o.text = v->nowPlaying; o.summary = v->profileText; }
    return true;
}
std::shared_ptr<TvFrames> AutoReceiver::tvFrames() const { return p_->tv.frames; }
bool AutoReceiver::skip() { std::lock_guard<std::mutex> lk(p_->mu); return p_->active > 0 && p_->music[(size_t)p_->active - 1].rx->skip(); }
bool AutoReceiver::backToLive() { std::lock_guard<std::mutex> lk(p_->mu); return p_->active > 0 && p_->music[(size_t)p_->active - 1].rx->backToLive(); }
std::vector<dect2::KaalSlotInfo> AutoReceiver::slots() const {
    Impl& m = *p_;
    std::lock_guard<std::mutex> lk(m.mu);
    if (m.active > 0) return m.music[(size_t)m.active - 1].rx->slots();
    std::vector<dect2::KaalSlotInfo> r;
    if (m.fm.active) {   // the three services of KAAL-FM, as the last view named them
        const auto v = viewShared();
        for (size_t i = 0; i < v->stations.size(); i++) {
            dect2::KaalSlotInfo k;
            k.index = (int)i; k.profile = "music"; k.talker = v->stations[i].name; k.voice = false; k.playing = (int)i == v->selected;
            r.push_back(k);
        }
    }
    return r;
}
int AutoReceiver::slotCount() const { return (int)slots().size(); }
void AutoReceiver::setPlaySlot(int s) { std::lock_guard<std::mutex> lk(p_->mu); p_->slot = std::max(0, s); p_->applyAudio(); }
void AutoReceiver::setVolume(float v) { std::lock_guard<std::mutex> lk(p_->mu); p_->volume = v; p_->applyAudio(); }
void AutoReceiver::setMuted(bool mu) { std::lock_guard<std::mutex> lk(p_->mu); p_->muted = mu; p_->applyAudio(); }
void AutoReceiver::setMode(int mode) {
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->mode = std::max(0, std::min(17, mode));
    if (p_->mode != 0 && p_->mode != 1) p_->dropMusic();
}
int AutoReceiver::musicReceivers() const {
    std::lock_guard<std::mutex> lk(p_->mu);
    int n = 0;
    for (const auto& k : p_->music) if (k.rx) n++;
    return n;
}
int AutoReceiver::mode() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->mode; }
void AutoReceiver::setKaanAmWidth(int kHz) { p_->kaanam.setWidth(kHz); }
void AutoReceiver::setKamsCentre(double hz) { p_->kams.setCentre(hz); }
void AutoReceiver::setSilent(bool s) { std::lock_guard<std::mutex> lk(p_->mu); p_->silent = s; p_->applyAudio(); }
void AutoReceiver::setAudioTap(std::function<void(const int16_t*, size_t)> cb) {
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->tap = cb;
    for (auto& k : p_->music) if (k.rx) k.rx->setAudioTap(cb);
    for (auto& k : p_->fmSide) if (k) k->setAudioTap(cb);
    if (p_->amBlock) p_->amBlock->setAudioTap(cb);
}
void AutoReceiver::setRatedTap(std::function<void(const int16_t*, size_t, int)> cb) {
    Impl* m = p_.get();
    std::lock_guard<std::mutex> lk(m->mu);
    m->ratedTap = cb;
    for (auto& k : m->music) if (k.rx) k.rx->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); });
    for (auto& k : m->fmSide) if (k) k->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); });
    if (m->amBlock) m->amBlock->setAudioTap([cb](const int16_t* p, size_t n) { cb(p, n, 48000); });
}
void AutoReceiver::setDataSink(KaalmRx::DataSink cb) {
    std::lock_guard<std::mutex> lk(p_->mu);
    p_->dataSink = cb;
    for (auto& k : p_->music) if (k.rx) k.rx->setDataSink(cb);
    for (auto& k : p_->fmSide) if (k) k->setDataSink(cb);
    if (p_->amBlock) p_->amBlock->setDataSink(cb);
}
void AutoReceiver::setRecordDir(const std::string& d) { std::lock_guard<std::mutex> lk(p_->mu); p_->recDir = d; p_->applyAudio(); }
void AutoReceiver::setRecording(bool on) { std::lock_guard<std::mutex> lk(p_->mu); p_->rec = on; p_->applyAudio(); }
double AutoReceiver::firstAudioSec() const {
    double r = -1;
    for (auto& k : p_->music) if (k.rx) { const double t = k.rx->firstAudioSec(); if (t >= 0 && (r < 0 || t < r)) r = t; }
    return r;
}
double AutoReceiver::lastAudibleSec() const {
    double r = -1;
    for (auto& k : p_->music) if (k.rx) r = std::max(r, k.rx->lastAudibleSec());
    return r;
}
void AutoReceiver::retuned(double d) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> lk(m.mu);   // feed() starts and releases receivers on its own thread: walking the list without the lock crashed
    if (std::fabs(d) >= 20.0) { m.hf.configure(m.inRate); m.kams.configure(m.inRate); m.kasa.configure(m.inRate); m.kaps.configure(m.inRate); m.lite.configure(m.inRate); m.kasi.configure(m.inRate); m.kacw.configure(m.inRate); m.kavl.configure(m.inRate);
#ifdef KAAL_HAVE_KAHY
    m.kahy.configure(m.inRate);
#endif
    m.liteHf.configure(m.inRate); }   // the burst being heard is at another place now; the pieces so far are kept
    m.kw.retuned(d);
    m.tv.retuned(d);
    if (std::fabs(d) >= kKaanRetuneHz) {   // KAAN hears the input as tuned (no auto-centre): looked for again at the new place
        if (m.kn.active) { m.kn.setActive(false); m.applyAudio(); }
        m.kn.configure(m.inRate);
    }
    if (m.shiftHz != 0 && std::fabs(d) < 20000.0) { m.shiftHz -= d; return; }   // auto-centred: the shift follows the dial, the receivers hear no change
    m.shiftHz = 0; m.lastCentre = 1e12; m.searchedSec = 0;
    if (std::fabs(d) >= ChannelPlan::kGuardHz) { m.newerSeen = false; m.rateSeen = 0; }   // out of the receivers' reach
    if (std::fabs(d) >= 20000.0) m.fmRetuned = true;   // another station: KAAL-FM is looked for again (by feed(): it owns the block receivers)
    for (auto& k : m.music) if (k.rx) k.rx->retuned(d);
    if (std::fabs(d) < 20000.0) return;   // within the widest box: the shown receiver keeps its lock
    // another station: pick again on its first good superframe
    m.active = -1; m.lostFor = 0; m.betterFor = 0; m.betterIdx = -1; m.searchFor = 0; m.heldFor = 0;
    for (double& l : m.lockedFor) l = 0;
    m.applyAudio();
}
double AutoReceiver::firstAudibleSec() const {
    double r = -1;
    for (auto& k : p_->music) if (k.rx) { const double t = k.rx->firstAudibleSec(); if (t >= 0 && (r < 0 || t < r)) r = t; }
    return r;
}
int AutoReceiver::variantReceivers() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->variantReceivers(); }
std::vector<dect2::kaalm::ProfileId> AutoReceiver::detectorCandidates() const { std::lock_guard<std::mutex> lk(p_->mu); return p_->det.result().candidates; }
void AutoReceiver::setAsync(bool on) {
    Impl& m = *p_;
    m.asyncWanted = on;
    for (auto& k : m.music) if (k.rx) k.rx->setAsync(on);
    for (auto& k : m.fmSide) if (k) k->setAsync(on);
    if (m.amBlock) m.amBlock->setAsync(on);
    m.hf.setAsync(on);
    m.kams.setAsync(on);
    m.kasa.setAsync(on);
    m.lite.setAsync(on);
    m.kaps.setAsync(on);
    m.liteHf.setAsync(on);
}
void AutoReceiver::flush() {
    for (auto& k : p_->music) if (k.rx) k.rx->flush();
    for (auto& k : p_->fmSide) if (k) k->flush();
    if (p_->amBlock) p_->amBlock->flush();
    p_->hf.flush();
    p_->kams.flush();
    p_->kasa.flush();
    p_->lite.flush();
    p_->liteHf.flush();
    p_->kacw.flush();
    p_->kaps.flush();
    p_->kasi.flush();
    p_->kavl.flush();
#ifdef KAAL_HAVE_KAHY
    p_->kahy.flush();
#endif
}
std::shared_ptr<const AutoView> AutoReceiver::viewShared() const { std::lock_guard<std::mutex> lk(p_->vmu); return p_->snap; }
std::string lockedStatus(const KaalmRxView& k) {
    if (k.selected >= 0 && k.selected < (int)k.slotInfo.size() && !k.slotInfo[(size_t)k.selected].needVersion.empty()) return k.slotInfo[(size_t)k.selected].needVersion;
    return "Locked, buffering...";
}

SkipButtons skipButtons(const dect2::kaalm::SkipState& s) {
    SkipButtons b;
    if (!s.offered) return b;
    b.skip = true;
    b.enabled = s.possible;
    b.back = s.ahead;
    b.tip = !s.possible ? "The next song is still on its way." : s.title.empty() ? "Plays the next song from the start." : "Plays " + s.title + " from the start.";
    return b;
}

std::string signalText(const AutoView& v) {
    if (v.bandwidthHz <= 0) return std::string();
    char b[64];
    std::snprintf(b, sizeof b, "%.1f kHz", v.bandwidthHz / 1000.0);
    std::string t = b;
    if (v.needDb > 0) { std::snprintf(b, sizeof b, ", %.0f dB SNR", v.needDb); t += b; }
    if (v.levelName.empty()) return t;
    std::string l = v.levelName;
    l[0] = (char)std::toupper((unsigned char)l[0]);
    return l + ": " + t;
}
std::string cannotReadText(bool newerFormat, int needsRate) {
    if (newerFormat) return "This station uses a newer KAAL signal. Please update KAAL.";
    if (needsRate > 0) return "This station is too wide for this radio. Set the sample rate to " + std::to_string((needsRate + 999) / 1000) + " kHz or more.";
    return std::string();
}

std::vector<AutoStationTab> channelTabs(const AutoView& v) {
    if (v.stations.size() > 1) return v.stations;
    AutoStationTab t;
    t.name = !v.stationName.empty() ? v.stationName : v.callsign;
    t.live = v.kind != AutoKind::Searching;
    t.callsign = v.callsign; t.nowPlaying = v.nowPlaying; t.bio = v.bio; t.serviceBio = v.serviceBio; t.theme = v.theme; t.guide = v.guide; t.format = v.format;
    return {t};
}

AutoView AutoReceiver::view() const { return *viewShared(); }

}  // namespace kaalapp
