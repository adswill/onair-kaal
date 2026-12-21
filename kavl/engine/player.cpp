// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app player (player.h).
#include "player.h"
#include "kava_sound.h"
#include "live_preset.h"

#include <dav1d/dav1d.h>
#include <opus.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr double kTargetSlackMs = 150.0;   // what catch-up leaves to spare for the earliest packet of a window
constexpr double kTrimAboveMs = 120.0;     // trim only when that much more is spare all through the window
constexpr double kTrimStepMs = 150.0;      // ... and then by this much at most per window
constexpr double kMaxExtraMs = 800.0;      // the most the back-off adds to the start buffer (plus two frame times)
constexpr size_t kMaxQueued = 6000;
constexpr size_t kRingMax = 48000 * 2;   // 1 s of stereo
}  // namespace

size_t Player::readAudio(float* out, size_t frames) {
    const float vol = volume_.load();
    size_t real = 0;
    std::lock_guard<std::mutex> lk(ringMtx_);
    for (size_t i = 0; i < frames * 2; i++) {
        if (!ring_.empty()) {
            out[i] = ring_.front() * vol;
            ring_.pop_front();
            if ((i & 1) == 1) real++;
        } else {
            out[i] = 0.f;
        }
    }
    return real;
}

Player::Player() = default;

Player::~Player() { stop(); }

void Player::start() {
    stop();
    quit_ = false;
    playing_ = false;
    vth_ = std::thread([this] { videoLoop(); });
    ath_ = std::thread([this] { audioLoop(); });
}

void Player::stop() {
    quit_ = true;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        pushSeq_++;
    }
    cv_.notify_all();
    if (vth_.joinable()) vth_.join();
    if (ath_.joinable()) ath_.join();
    {
        std::lock_guard<std::mutex> lk(mtx_);
        vq_.clear();
        aq_.clear();
        haveLast_ = false;
        rateWin_.clear();
        playing_ = false;
        haveClock_ = false;
        epoch_++;
    }
    {
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.delaySec = -1;
    }
    std::lock_guard<std::mutex> rl(ringMtx_);
    ring_.clear();
}

void Player::restart() {
    std::lock_guard<std::mutex> lk(mtx_);
    vq_.clear();
    aq_.clear();
    rateWin_.clear();
    haveLast_ = false;
    playing_ = false;
    haveClock_ = false;
    epoch_++;
    pushSeq_++;
    cv_.notify_all();
    std::lock_guard<std::mutex> sl(stMtx_);
    st_.delaySec = -1;
}

void Player::push(std::vector<kavl::av::Packet>&& packets) {
    std::lock_guard<std::mutex> lk(mtx_);
    pushSeq_++;
    cv_.notify_all();
    for (auto& p : packets) {
        if (p.type == kavl::av::kAudioConfig) {
            opusHead_ = p.data;
            kavaSound_ = kavasound::configKbit(p.data) > 0;   // KAVA: a packet's sound comes two packets later: the picture waits for it (picLagMs_)
            continue;
        }
        int64_t wall = 0;
        if (kavl::av::readClock(p, wall)) {
            clockOffMs_ = wall - static_cast<int64_t>(p.ptsMs);
            haveClock_ = true;
            continue;
        }
        if (p.type == kavl::av::kVideo) {
            if (haveLast_ && (p.ptsMs + 1000 < lastPts_ || p.ptsMs > lastPts_ + 10000)) {   // a jump: a new time line
                vq_.clear();
                aq_.clear();
                rateWin_.clear();
                playing_ = false;
                haveClock_ = false;
                epoch_++;
            }
            lastPts_ = p.ptsMs;
            haveLast_ = true;
            if (playing_) trackSlack(p.ptsMs - nowPts());
            rateWin_.emplace_back(p.ptsMs, p.data.size());
            while (!rateWin_.empty() && rateWin_.front().first + 3000 < p.ptsMs) rateWin_.pop_front();
            vq_.push_back(std::move(p));
            if (vq_.size() > kMaxQueued) vq_.pop_front();
        } else if (p.type == kavl::av::kAudio) {
            aq_.push_back(std::move(p));
            if (aq_.size() > kMaxQueued) aq_.pop_front();
        }
    }
}

// The play-out delay follows what the arrivals need, in both directions: a picture can only be shown after the whole air frame it came in has arrived (the
// pictures of a frame come together), so the earliest picture of each burst is the late one. Over a window the least time to spare (pts - now at arrival)
// is held at kTargetSlackMs: a late burst steps the wait up (once a second at most, at most kMaxExtraMs above the start buffer in all), and a window with
// more than kTrimAboveMs to spare steps it down again, kTrimStepMs at a time (no big jump in the picture).
void Player::trackSlack(double slackMs) {
    const auto now = Clock::now();
    const double frameMs = frameMs_.load();
    const double lateMs = -(60.0 + 0.4 * frameMs);   // a burst this far behind its time is late (the jitter inside a frame's own air time is not)
    if (slackMs < lateMs && now - lastBackoff_ > std::chrono::seconds(1)) {
        const double room = kMaxExtraMs + 2.0 * frameMs - extraMs_;
        const double step = std::min(kTargetSlackMs - slackMs, std::max(0.0, room));
        if (step > 0) {
            basePts_ = basePts_.load() - step;
            extraMs_ += step;
        }
        lastBackoff_ = now;
        minSlack_ = 1e9;
        slackT0_ = now;
        return;
    }
    minSlack_ = std::min(minSlack_, slackMs);
    const double windowMs = std::max(2000.0, 1.5 * (startBufMs_.load() - 400.0) + 500.0);   // one group arrival at least
    if (std::chrono::duration<double, std::milli>(now - slackT0_).count() < windowMs) return;
    if (minSlack_ > kTargetSlackMs + kTrimAboveMs) {   // catch up: skip ahead
        const double step = std::min(minSlack_ - kTargetSlackMs, kTrimStepMs);
        basePts_ = basePts_.load() + step;
        extraMs_ -= step;
        trimUntilNs_ = std::chrono::duration_cast<std::chrono::nanoseconds>((now + std::chrono::milliseconds(400)).time_since_epoch()).count();
    }
    minSlack_ = 1e9;
    slackT0_ = now;
}

// The wait before play starts: the start buffer, and with KAVA sound one air frame more (the sound of a packet comes out once the next packet is in).
double Player::startWaitMs() const { return startBufMs_.load(); }

double Player::nowPts() const {
    return basePts_.load() + (std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count() - t0ns_.load()) / 1e6;
}

Player::Status Player::status() {
    Status s;
    {
        std::lock_guard<std::mutex> lk(stMtx_);
        s = st_;
    }
    s.playing = playing_;
    if (soundLagMs_.load() > 0) s.soundLagMs = soundLagMs_.load() - picShownLagMs_.load();   // the sound's wait behind the picture (0 = in step)
    std::lock_guard<std::mutex> lk(mtx_);
    if (rateWin_.size() > 1) {
        size_t b = 0;
        for (const auto& r : rateWin_) b += r.second;
        const double span = (rateWin_.back().first - rateWin_.front().first) / 1000.0;
        if (span > 0.5) s.videoKbps = b * 8.0 / span / 1000.0;
    }
    if (s.playing && haveLast_) s.bufferSec = std::max(0.0, (lastPts_ - nowPts()) / 1000.0);
    return s;
}

void Player::videoLoop() {
    struct Pic {
        double pts;
        int w, h;
        std::vector<uint8_t> nv12;
    };
    std::deque<Pic> pics;
    BufferPool<Pic> pool;   // pictures handed back by the display, reused for the next decoded one
    std::deque<kavl::av::Packet> local;
    Dav1dContext* dec = nullptr;
    int epoch = -1;
    bool keySeen = false, still = false, sent = false;
    unsigned seenSeq = 0;
    Clock::time_point firstKeyAt;
    auto openDecoder = [&]() {
        if (dec) dav1d_close(&dec);
        Dav1dSettings s;
        dav1d_default_settings(&s);
#if DAV1D_API_VERSION_MAJOR >= 6   // dav1d 1.0 and later
        s.n_threads = 1;         // one thread: the least CPU in all the profiles (measured), and far faster than real time (kavl_bench)
        s.max_frame_delay = 1;   // no frame pipelining: lower delay (the threads still share each frame), and dav1d 1.5's drain could hang on it
#else                              // dav1d 0.9 (Ubuntu 22.04): one frame at a time, its tiles on several threads
        s.n_frame_threads = 1;
        s.n_tile_threads = 4;
#endif
        if (dav1d_open(&dec, &s) != 0) dec = nullptr;
    };
    // a decoded picture -> 8-bit NV12 (the Y plane, then U and V interleaved: what the GPU takes), in one pass
    auto take = [&](const Dav1dPicture& p) {
        Pic pic = pool.get();
        pic.pts = static_cast<double>(p.m.timestamp);
        pic.w = p.p.w;
        pic.h = p.p.h;
        const size_t w = static_cast<size_t>(pic.w), h = static_cast<size_t>(pic.h), ys = w * h, cw = w / 2;
        pic.nv12.resize(ys + ys / 2);
        uint8_t* const dstY = pic.nv12.data();
        const int shift = p.p.bpc - 8;
        auto pix = [&](uint8_t* dst, const void* src, ptrdiff_t stride, size_t rows, size_t n, size_t dstStride) {
            for (size_t r = 0; r < rows; r++) {
                if (shift <= 0) {
                    std::memcpy(dst + r * dstStride, static_cast<const uint8_t*>(src) + static_cast<ptrdiff_t>(r) * stride, n);
                } else {
                    const auto* s16 = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(src) + static_cast<ptrdiff_t>(r) * stride);
                    for (size_t c = 0; c < n; c++) dst[r * dstStride + c] = static_cast<uint8_t>(s16[c] >> shift);
                }
            }
        };
        pix(dstY, p.data[0], p.stride[0], h, w, w);
        uint8_t* const uv = dstY + ys;
        if (p.p.layout == DAV1D_PIXEL_LAYOUT_I420) {
            for (size_t r = 0; r < h / 2; r++) {
                uint8_t* o = uv + r * w;
                if (shift <= 0) {
                    const uint8_t* ur = static_cast<const uint8_t*>(p.data[1]) + static_cast<ptrdiff_t>(r) * p.stride[1];
                    const uint8_t* vr = static_cast<const uint8_t*>(p.data[2]) + static_cast<ptrdiff_t>(r) * p.stride[1];
                    for (size_t c = 0; c < cw; c++) { o[2 * c] = ur[c]; o[2 * c + 1] = vr[c]; }
                } else {
                    const auto* ur = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(p.data[1]) + static_cast<ptrdiff_t>(r) * p.stride[1]);
                    const auto* vr = reinterpret_cast<const uint16_t*>(static_cast<const uint8_t*>(p.data[2]) + static_cast<ptrdiff_t>(r) * p.stride[1]);
                    for (size_t c = 0; c < cw; c++) { o[2 * c] = static_cast<uint8_t>(ur[c] >> shift); o[2 * c + 1] = static_cast<uint8_t>(vr[c] >> shift); }
                }
            }
        } else {   // monochrome or other layouts: grey colour planes
            std::memset(uv, 128, ys / 2);
        }
        {
            std::lock_guard<std::mutex> sl(stMtx_);
            st_.srcW = pic.w;
            st_.srcH = pic.h;
        }
        pics.push_back(std::move(pic));
    };
    while (!quit_) {
        sent = false;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (epoch != epoch_) {
                epoch = epoch_;
                local.clear();
                pics.clear();
                picLagMs_ = 0.0;
                picShownLagMs_ = 0.0;
                keySeen = false;
                still = false;
                openDecoder();
            }
            while (!vq_.empty() && local.size() < 1200) {
                local.push_back(std::move(vq_.front()));
                vq_.pop_front();
            }
        }
        if (!keySeen) {
            while (!local.empty() && !local.front().key) local.pop_front();
            if (!local.empty()) {
                keySeen = true;
                firstKeyAt = Clock::now();
            }
        }
        if (keySeen && !playing_ && !local.empty() && Clock::now() - firstKeyAt > std::chrono::milliseconds(static_cast<int>(startWaitMs()))) {
            picLagMs_ = kavaSound_ ? 3.0 * frameMs_.load() : 0.0;   // KAVA sound (its config came with the first packets): the picture waits for it; three air frames as a first guess, the measured lag replaces it. No config (a silent video): no wait.
            basePts_ = static_cast<double>(local.front().ptsMs);
            t0ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
            {
                std::lock_guard<std::mutex> lk(mtx_);
                minSlack_ = 1e9;
                extraMs_ = 0;
                slackT0_ = lastBackoff_ = Clock::now();
            }
            playing_ = true;
        }
        while (dec && keySeen && pics.size() < 3 && !local.empty()) {
            const auto& pk = local.front();
            Dav1dData data{};
            uint8_t* buf = dav1d_data_create(&data, pk.data.size());
            if (buf) {
                std::memcpy(buf, pk.data.data(), pk.data.size());
                data.m.timestamp = pk.ptsMs;
                sent = true;
                int r;
                do {
                    r = dav1d_send_data(dec, &data);
                    Dav1dPicture p{};
                    while (dav1d_get_picture(dec, &p) == 0) {
                        take(p);
                        dav1d_picture_unref(&p);
                    }
                } while (r == DAV1D_ERR(EAGAIN) && data.sz > 0 && !quit_);
                if (data.sz > 0) dav1d_data_unref(&data);
            }
            local.pop_front();
        }
        if (dec && pics.empty()) {   // pictures that came out late
            Dav1dPicture p{};
            while (dav1d_get_picture(dec, &p) == 0) {
                take(p);
                dav1d_picture_unref(&p);
            }
        }
        if (!playing_ && !still && !pics.empty()) {   // the first picture at once, as a still, while the start buffer fills
            std::lock_guard<std::mutex> vl(pic_.m);
            pic_.nv12 = pics.front().nv12;
            pic_.w = pics.front().w;
            pic_.h = pics.front().h;
            pic_.fresh = true;
            still = true;
        }
        if (playing_ && !pics.empty()) {
            const double now = nowPts();
            const double lag = picLagMs_.load();
            picShownLagMs_ = lag;
            while (pics.size() > 1 && pics[1].pts + lag <= now) {
                pool.put(std::move(pics.front()));
                pics.pop_front();
                if (std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count() < trimUntilNs_.load()) continue;   // catch-up skipped it
                std::lock_guard<std::mutex> sl(stMtx_);
                st_.late++;
            }
            if (pics.front().pts + lag <= now) {
                {
                    std::lock_guard<std::mutex> vl(pic_.m);
                    pic_.nv12.swap(pics.front().nv12);
                    pic_.w = pics.front().w;
                    pic_.h = pics.front().h;
                    pic_.fresh = true;
                }
                const double shownPts = pics.front().pts;
                pool.put(std::move(pics.front()));   // holds the buffers of the picture shown before: reused
                pics.pop_front();
                std::lock_guard<std::mutex> sl(stMtx_);
                if (haveClock_) {
                    const long long wallNow = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                    const double d = (wallNow - (shownPts + static_cast<double>(clockOffMs_.load()))) / 1000.0;
                    st_.delaySec = st_.delaySec < 0 ? d : st_.delaySec * 0.9 + d * 0.1;
                }
                st_.shown++;
                fpsN_++;
                const double dt = std::chrono::duration<double>(Clock::now() - fpsT0_).count();
                if (dt >= 1.0) {
                    st_.fps = fpsN_ / dt;
                    fpsN_ = 0;
                    fpsT0_ = Clock::now();
                }
            }
        }
        // sleep to the next thing that can happen: the next picture's time, the end of the start wait, or a push
        double waitMs = 50.0;
        if (playing_) {
            if (!pics.empty()) waitMs = pics.front().pts + picLagMs_.load() - nowPts();
            else if (sent) waitMs = 4.0;   // a picture that may still come out of the decoder
        } else if (keySeen && !local.empty()) {
            waitMs = startWaitMs() - std::chrono::duration<double, std::milli>(Clock::now() - firstKeyAt).count() + 1.0;
        }
        waitMs = std::clamp(waitMs, 0.5, 50.0);
        std::unique_lock<std::mutex> wl(mtx_);
        cv_.wait_for(wl, std::chrono::duration<double, std::milli>(waitMs), [&] { return quit_ || epoch != epoch_ || pushSeq_ != seenSeq; });
        seenSeq = pushSeq_;
    }
    if (dec) dav1d_close(&dec);
}

void Player::audioLoop() {
    OpusDecoder* dec = nullptr;
    std::unique_ptr<kavasound::Decoder> kava;   // KAVA sound (kava_sound.h): decoded as packets come, played on the clock
    std::deque<kavasound::Decoder::Chunk> ready;
    size_t readyAt = 0;                         // frames of ready.front() already played
    Clock::time_point ringEnd;                  // when the sound put into the ring runs out
    bool haveRingEnd = false;
    double soundLagMs = 0;                      // how far the sound plays behind the video clock (it is ready that late)
    std::vector<uint8_t> head;
    int epoch = -1, skip = 0, kbit = 0;
    unsigned seenSeq = 0;
    Clock::time_point lastGot{};
    bool tailPending = false;   // KAVA sound: packets came since the last flush
    double waitMs = 50.0;
    std::vector<float> pcm(5760 * 2);
    auto waitFor = [&] {
        std::unique_lock<std::mutex> wl(mtx_);
        cv_.wait_for(wl, std::chrono::duration<double, std::milli>(std::clamp(waitMs, 1.0, 50.0)), [&] { return quit_ || epoch != epoch_ || pushSeq_ != seenSeq; });
        seenSeq = pushSeq_;
    };
    while (!quit_) {
        kavl::av::Packet p;
        bool have = false;
        std::vector<kavl::av::Packet> got;
        double now = 0;
        waitMs = 50.0;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            if (epoch != epoch_) {
                epoch = epoch_;
                tailPending = false;
                if (dec) opus_decoder_destroy(dec);
                dec = nullptr;
                kava.reset();
                ready.clear();
                readyAt = 0;
                haveRingEnd = false;
                soundLagMs = 0;
                soundLagMs_ = 0.0;
                head.clear();
                kbit = 0;
                std::lock_guard<std::mutex> rl(ringMtx_);
                ring_.clear();
            }
            if (head.empty() && !opusHead_.empty()) {
                head = opusHead_;
                kbit = kavasound::configKbit(head);
            }
            now = nowPts();
            if (kbit > 0) {   // every packet at once: its sound comes out one packet later
                while (!aq_.empty()) {
                    got.push_back(std::move(aq_.front()));
                    aq_.pop_front();
                }
            } else if (playing_ && !aq_.empty()) {
                while (!aq_.empty() && aq_.front().ptsMs + 300.0 < now) aq_.pop_front();
                if (!aq_.empty() && aq_.front().ptsMs <= now + 60.0) {
                    p = std::move(aq_.front());
                    aq_.pop_front();
                    have = true;
                } else if (!aq_.empty()) {
                    waitMs = aq_.front().ptsMs - now - 60.0;
                }
            }
        }
        if (kbit > 0) {
            if (!kava) kava = std::make_unique<kavasound::Decoder>(kbit);
            if (!got.empty()) {
                lastGot = Clock::now();
                tailPending = true;
            } else if (tailPending && Clock::now() - lastGot > std::chrono::seconds(4)) {   // the stream has ended: the sound of its last packets is still inside the decoder
                for (auto& c : kava->finish()) ready.push_back(std::move(c));
                tailPending = false;
                haveRingEnd = false;   // the sound before the tail ended with the stream: the wait for the tail is not a gap in it
            }
            for (const auto& k : got) {
                for (auto& c : kava->decode(k)) {
                    ready.push_back(std::move(c));   // (the clock does not wait for the sound beyond the start wait: a sound that is later still plays late, see soundLagMs)
                }
                std::lock_guard<std::mutex> sl(stMtx_);
                st_.audioPackets++;
            }
            // play what is due: the frames up to 60 ms ahead of the clock (the sound's own lag added); a sound that comes later than that plays when it is
            // ready and keeps that lag, so it is never dropped and has no gap (a KAVA packet's sound is ready two packets after its first sample: 2.7 s)
            size_t moved = 0;
            if (playing_) {
                std::lock_guard<std::mutex> rl(ringMtx_);
                while (!ready.empty()) {
                    auto& c = ready.front();
                    const size_t frames = c.pcm.size() / 2;
                    if (readyAt == 0 && c.ptsMs + soundLagMs < now - 100.0) {   // ready later than the lag so far: the lag grows (the next sound follows at once)
                        soundLagMs = now - c.ptsMs - 20.0 + frameMs_.load();   // plus one air frame: the packets come in bursts of that length
                        soundLagMs_ = soundLagMs;
                        picLagMs_ = soundLagMs;   // the picture follows its sound
                    }
                    const double t = c.ptsMs + soundLagMs + readyAt / 48.0;
                    const double dueMs = now + 60.0 - t;
                    if (dueMs <= 0) break;
                    size_t n = std::min(frames - readyAt, static_cast<size_t>(dueMs * 48.0) + 1);
                    {
                        const auto wall = Clock::now();
                        const double dryMs = haveRingEnd ? std::chrono::duration<double, std::milli>(wall - ringEnd).count() : 0.0;
                        ringEnd = (dryMs > 0 || !haveRingEnd ? wall : ringEnd) + std::chrono::microseconds(static_cast<long long>(n * 1e6 / 48000.0));
                        haveRingEnd = true;
                        {
                            std::lock_guard<std::mutex> sl(stMtx_);
                            st_.soundMs += n / 48.0;
                            if (dryMs > 0) st_.soundGapMs += dryMs;   // the output ran dry before this came
                        }
                        ring_.insert(ring_.end(), c.pcm.begin() + static_cast<long>(2 * readyAt), c.pcm.begin() + static_cast<long>(2 * (readyAt + n)));
                    }
                    readyAt += n;
                    moved += n;
                    if (readyAt >= frames) {
                        ready.pop_front();
                        readyAt = 0;
                    }
                }
                while (ring_.size() > kRingMax) ring_.pop_front();
            }
            waitMs = playing_ && !ready.empty() ? 15.0 : 50.0;   // the ring is kept 60 ms ahead of the clock
            if (tailPending) waitMs = std::min(waitMs, 500.0);   // look again whether the stream has ended
            waitFor();
            continue;
        }
        if (!dec && head.size() >= 19) {
            int err = 0;
            dec = opus_decoder_create(48000, 2, &err);
            if (err != OPUS_OK) dec = nullptr;
            skip = head[10] | (head[11] << 8);   // the pre-skip of the OpusHead
        }
        if (!have || !dec) {
            waitFor();
            continue;
        }
        const int n = opus_decode_float(dec, p.data.data(), static_cast<opus_int32>(p.data.size()), pcm.data(), 5760, 0);
        if (n <= 0) continue;
        {
            std::lock_guard<std::mutex> sl(stMtx_);
            st_.audioPackets++;
        }
        std::lock_guard<std::mutex> rl(ringMtx_);
        for (int i = 0; i < n; i++) {
            if (skip > 0) {
                skip--;
                continue;
            }
            ring_.push_back(pcm[static_cast<size_t>(2 * i)]);
            ring_.push_back(pcm[static_cast<size_t>(2 * i + 1)]);
        }
        while (ring_.size() > kRingMax) ring_.pop_front();
    }
    if (dec) opus_decoder_destroy(dec);
}
