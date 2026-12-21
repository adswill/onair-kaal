// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: plays the audio/video packets (kavl_av.h). AV1 video with dav1d into a YUV 4:2:0 picture (the GUI turns it into RGB on the GPU,
// video_gl.h); Opus sound with libopus into a ring that the owner of the sound output pulls from with readAudio (silence when it is empty; nothing here
// ever waits for the sound card; KAAL plays it through its own output). Video and sound run on one clock that starts 1 s after the first key frame and restarts when the
// time stamps jump (a looping file, a new transmission).
#pragma once
#include <cstdint>
#include "kavl/kavl_av.h"

#include <atomic>
#include <condition_variable>
#include <chrono>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// The latest picture: 8-bit NV12 (Y plane, then U and V interleaved at half size), tightly packed.
struct Picture {
    std::mutex m;
    std::vector<uint8_t> nv12;   // w*h luma, then w/2 * h/2 interleaved U,V pairs
    int w = 0, h = 0;
    bool fresh = false;
};

class Player {
public:
    Player();
    ~Player();
    void start();
    void stop();
    void push(std::vector<kavl::av::Packet>&& packets);
    // A new transmission: drop what is queued and start the time line again at its next key frame.
    void restart();
    void setVolume(float v) { volume_ = v; }
    // How long the first key frame waits before playing starts (default 0.4 s). With erasure protection the packets come a whole group at a
    // time: 0.4 s plus one group. Afterwards the delay is trimmed to what the arrivals need (catch-up) and grows only when packets come late.
    void setStartBufferMs(double ms) { startBufMs_ = ms; }
    // The air time of one PHY frame (the pictures come in bursts of this length): sets what counts as a late burst.
    void setFrameMs(double ms) { frameMs_ = ms; }
    Picture& picture() { return pic_; }
    // Pull style sound: frames of 48 kHz stereo (interleaved floats) into out, with the volume applied; what the ring cannot give is filled with
    // silence. Returns the frames that were real sound.
    size_t readAudio(float* out, size_t frames);

    struct Status {
        bool playing = false;
        long shown = 0, late = 0, audioPackets = 0;   // late: pictures skipped because the next was due too
        int srcW = 0, srcH = 0;
        double fps = 0, bufferSec = 0, videoKbps = 0;
        double soundMs = 0, soundGapMs = 0, soundLagMs = 0;   // KAVA sound put out / the silence in it while playing (the output would have run dry)
        double delaySec = -1;   // from the encoder of the transmitter to the screen (clock packets, kavl_av.h); -1 = not known
    };
    Status status();

private:
    using Clock = std::chrono::steady_clock;
    void videoLoop();
    void audioLoop();
    double nowPts() const;
    double startWaitMs() const;

    Picture pic_;
    std::thread vth_, ath_;
    std::atomic<bool> quit_{false};
    std::mutex mtx_;
    std::condition_variable cv_;   // the loops sleep on it until the next deadline; push, restart and stop wake them
    unsigned pushSeq_ = 0;         // counts the wake-ups (under mtx_)
    std::deque<kavl::av::Packet> vq_, aq_;
    std::vector<uint8_t> opusHead_;
    uint32_t lastPts_ = 0;
    bool haveLast_ = false;
    std::deque<std::pair<uint32_t, size_t>> rateWin_;
    std::atomic<int> epoch_{0};
    std::atomic<bool> playing_{false};
    std::atomic<long long> t0ns_{0};
    std::atomic<double> basePts_{0};
    std::atomic<bool> haveClock_{false};
    std::atomic<double> startBufMs_{400.0};
    std::atomic<double> frameMs_{0.0};
    std::atomic<bool> kavaSound_{false};
    // KAVA sound is ready later than the picture (a packet's sound comes out two packets after its first sample): the picture is shown that much later
    // too, so that sound and picture stay in step (lip sync). soundLagMs_: how far the sound plays behind the video clock; picLagMs_: the picture's wait.
    std::atomic<double> soundLagMs_{0.0}, picLagMs_{0.0}, picShownLagMs_{0.0};   // picShownLagMs_: the wait the picture loop applied last
    std::atomic<long long> trimUntilNs_{0};   // pictures skipped on purpose by catch-up until then are not counted as late
    double extraMs_ = 0;   // what the back-off has added to the wait, less what catch-up took off again
    // catch-up: the least time to spare (pts - now at arrival) over a window; the window covers one protection group's arrival at least
    double minSlack_ = 1e9;
    Clock::time_point slackT0_ = Clock::now(), lastBackoff_ = Clock::now();
    void trackSlack(double slackMs);
    std::atomic<long long> clockOffMs_{0};   // the transmitter's wall clock minus the pts
    std::mutex stMtx_;
    Status st_;
    Clock::time_point fpsT0_ = Clock::now();
    long fpsN_ = 0;

    std::mutex ringMtx_;
    std::deque<float> ring_;   // 48 kHz stereo, interleaved
    std::atomic<float> volume_{1.f};
};
