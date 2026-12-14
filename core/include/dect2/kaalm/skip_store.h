// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M listener skip: a station can send its song list a second time, some songs ahead, as another service of the same signal (the early copy,
// EarlyMark in framing.h). The receiver keeps the packets of that service here, and Skip plays the next song out of them, in real time, while new
// ones arrive. Times are frames at 48 kHz counted by packets: packet n of a service (superframe x packets per superframe + its place) holds the
// sound from n * kMusic4Frames on. Used by KaalmReceiver only.
#pragma once
#include "dect2/kaalm/framing.h"
#include "dect2/kaalm/guide.h"
#include "dect2/kaalm/music4.h"
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace dect2::kaalm {

class SkipStore {
public:
    static constexpr int64_t kPacket = (int64_t)kMusic4Frames;
    static constexpr double kKeepSeconds = 20 * 60;
    static constexpr int64_t kFade = 1920;          // frames (40 ms) the old sound and the new one overlap
    static constexpr int64_t kNeed = 3 * 48000;     // of the next song that must have come before Skip is offered: the sound already on its way to the listener is replaced
    static constexpr uint32_t kMaxGap = 10;         // superframes: after a longer loss, or a step back, it is another broadcast
    static constexpr int kMaxMissing = 8;           // packets in a row (11 s) that did not come: back to live

    void clear() { *this = SkipStore(); }
    bool inTime(uint32_t sf) const { return !any_ || (sf >= sf_ && sf - sf_ <= kMaxGap); }
    // One superframe of the early copy, and of the service itself. aud: its packets; good: per byte, it was received.
    void early(const ControlBlock& cb, int kbps, const std::vector<uint8_t>& aud, const std::vector<uint8_t>& good, int packets);
    void live(uint32_t sf, int kbps, const std::vector<uint8_t>& aud, const std::vector<uint8_t>& good, int packets);

    bool ahead() const { return ahead_; }
    bool possible(int64_t frames = kNeed) const;    // Skip can replace this much sound
    std::string nextTitle() const;                  // of the song Skip goes to, "" when it is not known
    int heardNumber() const;                        // the song counter of what is heard, -1 unknown
    std::string heardTitle() const;                 // while ahead
    GuideView guide(const GuideView& live) const;   // while ahead: the live one moved to what is heard

    // Replaces `old` (stereo sound that nobody has heard yet, it may be empty) by as much of the next song. `after`: sound that would have followed, for the
    // overlap when `old` is shorter. Only when possible(frames of old).
    void skip(std::vector<float>& old, const std::vector<float>& after);
    // The same with the live sound; the decoder returned goes on with the next live packet.
    std::unique_ptr<Music4Decoder> goLive(std::vector<float>& old, const std::vector<float>& after);
    void play(int packets, std::vector<float>& out);   // while ahead: the time of so many packets has passed
    std::vector<float> following();                    // while ahead: the next kFade frames
    bool starved() const { return missing_ > kMaxMissing; }
    int64_t pastEnd() const;                           // while ahead: frames given out since the early copy's list ended, 0 when it has not
    void blend(std::vector<float>& a, size_t at);      // the overlap still to do, on sound that begins at value `at`
private:
    struct Song { uint16_t number = 0; int64_t start = 0; uint16_t seconds = 0; bool ended = false; MetadataAssembler text; };
    struct Start { uint16_t number = 0; int64_t start = 0; };
    static bool newer(int a, int b) { return (int16_t)(uint16_t)(a - b) > 0; }
    const Song* heard() const;
    const Song* next() const;
    void begin(int64_t start);
    void produce(int64_t frames, std::vector<float>& out);
    void seen(uint32_t sf) { sf_ = sf; any_ = true; }
    void keepOld(const std::vector<float>& old, const std::vector<float>& after);

    bool any_ = false;
    uint32_t sf_ = 0;                  // the newest superframe
    int kbps_ = 0, liveKbps_ = 0;
    std::map<int64_t, std::vector<uint8_t>> packets_;   // the early copy's, by number
    int64_t first_ = -1, newest_ = -1; // the packets that were sent since the store began, received or not
    std::deque<Song> songs_;           // in the order they were sent
    std::deque<Start> liveSongs_;
    GuideAssembler toCome_;            // the songs after the early copy's
    std::map<int64_t, std::vector<uint8_t>> live_;      // the newest few of the service itself
    int64_t liveAt_ = 0;               // where the live sound that came last begins

    bool ahead_ = false;
    std::unique_ptr<Music4Decoder> dec_;
    bool started_ = false;             // dec_ has had a good packet
    int64_t feed_ = 0;                 // its next packet
    std::vector<float> sound_;         // decoded, not played yet
    int64_t pos_ = 0;                  // where sound_ begins
    int64_t heardAt_ = 0;              // where the newest piece given out begins
    int missing_ = 0;
    std::vector<float> fade_;          // the old sound under the next frames
};

}  // namespace dect2::kaalm
