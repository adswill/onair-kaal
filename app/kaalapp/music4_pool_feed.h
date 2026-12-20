// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis

// onair-kaal: the packets of a shared pool (dect2::kaalm::Music4Pool, ProtectionLevel::StrongPool) for all services of a broadcast, in a thread of
// its own, as Music4Feed does for one. Window n of every service gives set n: one packet per service, together within the pool. A set that is
// needed before it is ready is given up as a whole (a set of silence goes out in its place), so the packets of one 1.36 s always fit the pool.
#pragma once
#include <cstdint>
#include "dect2/kaalm/music4.h"
#include "dect2/kaalm/profile.h"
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

class Music4PoolFeed {
public:
    using Set = std::vector<std::vector<uint8_t>>;   // one packet per service
    Music4PoolFeed(int kbps, int services, size_t poolBytes, std::function<void()> onThread, std::function<void()> beforeWindow)
        : kbps_(kbps), n_(services), pool_(poolBytes), onThread_(std::move(onThread)), beforeWindow_(std::move(beforeWindow)), th_([this] { run(); }) {}
    ~Music4PoolFeed() {
        end();
        th_.join();
    }
    void end() {
        { std::lock_guard<std::mutex> l(mu_); stop_ = true; }
        cv_.notify_all();
    }
    Music4PoolFeed(const Music4PoolFeed&) = delete;
    Music4PoolFeed& operator=(const Music4PoolFeed&) = delete;
    int services() const { return n_; }

    // stereo[i]: service i's sound, interleaved, whole windows, the same length for all.
    void push(const std::vector<const std::vector<float>*>& stereo) {
        const size_t w = 2 * dect2::kaalm::kMusic4Frames;
        {
            std::lock_guard<std::mutex> l(mu_);
            for (size_t at = 0; at + w <= stereo[0]->size(); at += w) {
                Window win{pushed_++, {}};
                for (const auto* s : stereo) win.pcm.emplace_back(s->begin() + (long)at, s->begin() + (long)(at + w));
                in_.push_back(std::move(win));
            }
        }
        cv_.notify_all();
    }
    enum class Take { Packets, Silence, Stopped };
    // The next set, as Music4Feed::take.
    Take take(Set& out, const std::function<bool()>& giveUp, const std::function<bool()>& stopped) {
        std::unique_lock<std::mutex> l(mu_);
        for (;;) {
            if (failed_) std::rethrow_exception(failed_);
            const auto it = done_.find(next_);
            const bool have = it != done_.end();
            if (have || (!silence_.empty() && giveUp())) {
                out = have ? it->second : silence_;
                next_++;
                done_.erase(done_.begin(), done_.lower_bound(next_));
                while (!in_.empty() && in_.front().number < next_) in_.pop_front();
                return have ? Take::Packets : Take::Silence;
            }
            if (stopped()) return Take::Stopped;
            cv_.wait_for(l, std::chrono::milliseconds(20));
        }
    }

private:
    struct Window { uint64_t number; std::vector<std::vector<float>> pcm; };

    void lead(dect2::kaalm::Music4Pool& p) const {   // after this every window gives its set at once
        const std::vector<float> z(2 * (dect2::kaalm::music4DelayFrames(kbps_) - 2 * dect2::kaalm::kMusic4Frames), 0.f);
        p.push(std::vector<const float*>((size_t)n_, z.data()), z.size() / 2);
    }
    Set silenceSet() const {
        dect2::kaalm::Music4Pool p(kbps_, n_, pool_);
        lead(p);
        const std::vector<float> z(2 * dect2::kaalm::kMusic4Frames, 0.f);
        Set last;
        for (int i = 0; i < 3; i++) {
            p.push(std::vector<const float*>((size_t)n_, z.data()), dect2::kaalm::kMusic4Frames);
            p.pull(last);
        }
        return last;
    }
    void run() {
        try {
            if (onThread_) onThread_();
            const Set quiet = silenceSet();
            dect2::kaalm::Music4Pool p(kbps_, n_, pool_);
            lead(p);
            std::unique_lock<std::mutex> l(mu_);
            silence_ = quiet;
            for (;;) {
                cv_.wait(l, [&] { return stop_ || !in_.empty(); });
                if (stop_) return;
                const Window w = std::move(in_.front());
                in_.pop_front();
                l.unlock();
                if (beforeWindow_) beforeWindow_();
                std::vector<const float*> at;
                for (const auto& v : w.pcm) at.push_back(v.data());
                p.push(at, dect2::kaalm::kMusic4Frames);
                Set s;
                if (!p.pull(s)) throw std::runtime_error("KAVA: a set of packets is missing");
                l.lock();
                if (w.number >= next_) done_[w.number] = std::move(s);   // else it was given up meanwhile
                cv_.notify_all();
            }
        } catch (...) {
            std::lock_guard<std::mutex> l(mu_);
            failed_ = std::current_exception();
            cv_.notify_all();
        }
    }

    const int kbps_, n_;
    const size_t pool_;
    std::function<void()> onThread_, beforeWindow_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Window> in_;
    std::map<uint64_t, Set> done_;
    Set silence_;
    uint64_t pushed_ = 0, next_ = 0;
    bool stop_ = false;
    std::exception_ptr failed_;
    std::thread th_;   // last: it uses everything above
};

}  // namespace kaalapp
