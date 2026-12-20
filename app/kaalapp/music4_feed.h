// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: makes the packets of the new KAVA sound (dect2/kaalm/music4.h) for one service, in a thread of its own. One lasts as long as the
// service is on air, so the sound goes on over the segments. Sound goes in as numbered windows of kMusic4Frames frames, and window n gives
// packet n. A packet that is needed before it is ready is given up: silence goes out in its place, and its window is skipped if it was not begun.
#pragma once
#include <cstdint>
#include "dect2/kaalm/m2_kava.h"
#include <chrono>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace kaalapp {

class Music4Feed {
public:
    // onThread runs once on the new thread (its priority), beforeWindow before each window (tests: a slow computer).
    // backup: every window also gives a packet of the KAAL-M2 backup audio (m2_kava.h), given up together with the full one.
    Music4Feed(int kbps, std::function<void()> onThread, std::function<void()> beforeWindow, bool backup = false)
        : kbps_(kbps), withBackup_(backup), onThread_(std::move(onThread)), beforeWindow_(std::move(beforeWindow)), th_([this] { run(); }) {}
    ~Music4Feed() {   // waits for the window in hand, at most
        end();
        th_.join();
    }
    void end() {   // no further window is begun
        { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
        cv_.notify_all();
    }
    Music4Feed(const Music4Feed&) = delete;
    Music4Feed& operator=(const Music4Feed&) = delete;

    int kbps() const { return kbps_; }
    // Seconds the sound is heard later than sound that is sent in the same superframe without this codec.
    static double lagSeconds(int kbps) { return (double)(dect2::kaalm::music4DelayFrames(kbps) - dect2::kaalm::kMusic4Frames) / 48000; }

    // Interleaved stereo, whole windows.
    void push(const std::vector<float>& stereo) {
        const size_t n = 2 * dect2::kaalm::kMusic4Frames;
        {
            std::lock_guard<std::mutex> l(mu_);
            for (size_t at = 0; at + n <= stereo.size(); at += n) in_.push_back({pushed_++, std::vector<float>(stereo.begin() + (long)at, stereo.begin() + (long)(at + n))});
        }
        cv_.notify_all();
    }
    enum class Take { Packet, Silence, Stopped };
    // Appends the next packet in order. Waits for it until giveUp() says it is needed now (then silence) or stopped() is true (then nothing).
    // Throws when the encoder failed.
    Take take(std::vector<uint8_t>& out, std::vector<uint8_t>& backup, const std::function<bool()>& giveUp, const std::function<bool()>& stopped) {
        std::unique_lock<std::mutex> l(mu_);
        for (;;) {
            if (failed_) std::rethrow_exception(failed_);
            const auto it = done_.find(next_);
            const bool have = it != done_.end();
            if (have || (!silence_.full.empty() && giveUp())) {
                const Packets& p = have ? it->second : silence_;
                out.insert(out.end(), p.full.begin(), p.full.end());
                backup.insert(backup.end(), p.backup.begin(), p.backup.end());
                next_++;
                done_.erase(done_.begin(), done_.lower_bound(next_));
                while (!in_.empty() && in_.front().number < next_) in_.pop_front();
                return have ? Take::Packet : Take::Silence;
            }
            if (stopped()) return Take::Stopped;
            cv_.wait_for(l, std::chrono::milliseconds(20));
        }
    }

private:
    struct Packets { std::vector<uint8_t> full, backup; };
    struct Window { uint64_t number; std::vector<float> pcm; };

    static void lead(dect2::kaalm::Music4Encoder& e, int kbps) {   // after this every window gives its packet at once
        const std::vector<float> z(2 * (dect2::kaalm::music4DelayFrames(kbps) - 2 * dect2::kaalm::kMusic4Frames), 0.f);
        e.push(z.data(), z.size() / 2);
    }
    static std::vector<uint8_t> silencePacket(int kbps) {   // made once for each bitrate
        static std::mutex mu;
        static std::map<int, std::vector<uint8_t>> made;
        std::lock_guard<std::mutex> l(mu);
        std::vector<uint8_t>& p = made[kbps];
        if (!p.empty()) return p;
        dect2::kaalm::Music4Encoder e(kbps);
        lead(e, kbps);
        const std::vector<float> z(2 * dect2::kaalm::kMusic4Frames, 0.f);
        std::vector<uint8_t> last;
        for (int i = 0; i < 3; i++) {
            e.push(z.data(), dect2::kaalm::kMusic4Frames);
            last.clear();
            e.pull(last);
        }
        return p = last;
    }
    void run() {
        try {
            if (onThread_) onThread_();
            Packets quiet;
            quiet.full = silencePacket(kbps_);
            if (withBackup_) quiet.backup = silencePacket(KAVA_MUSIC4_BACKUP_KBIT);
            dect2::kaalm::Music4Encoder e(kbps_);
            lead(e, kbps_);
            std::unique_ptr<dect2::kaalm::Music4Encoder> b;
            if (withBackup_) { b = std::make_unique<dect2::kaalm::Music4Encoder>(KAVA_MUSIC4_BACKUP_KBIT); lead(*b, KAVA_MUSIC4_BACKUP_KBIT); }
            std::unique_lock<std::mutex> l(mu_);
            silence_ = quiet;
            for (;;) {
                cv_.wait(l, [&] { return stop_ || !in_.empty(); });
                if (stop_) return;
                const Window w = std::move(in_.front());
                in_.pop_front();
                l.unlock();
                if (beforeWindow_) beforeWindow_();
                e.push(w.pcm.data(), dect2::kaalm::kMusic4Frames);
                if (b) b->push(w.pcm.data(), dect2::kaalm::kMusic4Frames);
                Packets p;
                if (!e.pull(p.full) || (b && !b->pull(p.backup))) throw std::runtime_error("KAVA: a packet is missing");
                l.lock();
                if (w.number >= next_) done_[w.number] = std::move(p);   // else it was given up meanwhile
                cv_.notify_all();
            }
        } catch (...) {
            std::lock_guard<std::mutex> l(mu_);
            failed_ = std::current_exception();
            cv_.notify_all();
        }
    }

    const int kbps_;
    const bool withBackup_;
    std::function<void()> onThread_, beforeWindow_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Window> in_;                              // waiting for the encoder
    std::map<uint64_t, Packets> done_;      // ready packets by window number
    Packets silence_;
    uint64_t pushed_ = 0, next_ = 0;                     // the next window's number; the next packet to take
    bool stop_ = false;
    std::exception_ptr failed_;
    std::thread th_;   // last: it uses everything above
};

}  // namespace kaalapp
