// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/skip_store.h"
#include <algorithm>

namespace dect2::kaalm {

namespace {
constexpr size_t kLivePackets = 8;   // enough to make the sound of the last seconds again
constexpr size_t kMaxSongs = 128;
bool whole(const std::vector<uint8_t>& good, size_t at, size_t n) {
    return at + n <= good.size() && std::find(good.begin() + (long)at, good.begin() + (long)(at + n), 0) == good.begin() + (long)(at + n);
}
}  // namespace

void SkipStore::early(const ControlBlock& cb, int kbps, const std::vector<uint8_t>& aud, const std::vector<uint8_t>& good, int packets) {
    seen(cb.superframe);
    kbps_ = kbps;
    const size_t bytes = music4PacketBytes(kbps);
    const int64_t at = (int64_t)cb.superframe * packets;
    if (first_ < 0) first_ = at;
    for (int k = 0; k < packets; k++) {
        const size_t o = (size_t)k * bytes;
        if (whole(good, o, bytes)) packets_[at + k].assign(aud.begin() + (long)o, aud.begin() + (long)(o + bytes));
    }
    newest_ = at + packets - 1;
    const int64_t oldest = newest_ - (int64_t)(kKeepSeconds * 48000) / kPacket;
    packets_.erase(packets_.begin(), packets_.lower_bound(oldest));
    first_ = std::max(first_, oldest);
    const auto place = [&](uint32_t sf, uint8_t group) { return (int64_t)sf * packets * kPacket + (int64_t)group * 1920; };
    const EarlyMark& m = cb.early;
    if (m.number) {
        const int64_t start = place(m.startSf, m.startGroup);
        if (songs_.empty() || songs_.back().number != m.number || songs_.back().start != start) { songs_.emplace_back(); songs_.back().number = m.number; songs_.back().start = start; }
        songs_.back().seconds = m.seconds;
        songs_.back().ended = m.ended;
        toCome_.current(m.number, cb.superframe);
        if (cb.meta.len > 0) { songs_.back().text.add(cb.meta); toCome_.add(cb.meta, cb.superframe); }   // each takes its own items
        if (songs_.size() > kMaxSongs) songs_.pop_front();
    }
    if (m.liveNumber) {
        const Start s{m.liveNumber, place(m.liveStartSf, m.liveStartGroup)};
        if (liveSongs_.empty() || liveSongs_.back().number != s.number || liveSongs_.back().start != s.start) liveSongs_.push_back(s);
        if (liveSongs_.size() > 8) liveSongs_.pop_front();
    }
}

void SkipStore::live(uint32_t sf, int kbps, const std::vector<uint8_t>& aud, const std::vector<uint8_t>& good, int packets) {
    seen(sf);
    liveKbps_ = kbps;
    const size_t bytes = music4PacketBytes(kbps);
    const int64_t at = (int64_t)sf * packets;
    for (int k = 0; k < packets; k++) {
        const size_t o = (size_t)k * bytes;
        std::vector<uint8_t>& p = live_[at + k];   // a lost one stays empty
        if (whole(good, o, bytes)) p.assign(aud.begin() + (long)o, aud.begin() + (long)(o + bytes));
    }
    while (live_.size() > kLivePackets) live_.erase(live_.begin());
    liveAt_ = (at - 1) * kPacket;   // the sound of a packet comes with the next one
}

const SkipStore::Song* SkipStore::heard() const {
    const Song* s = nullptr;
    for (const Song& x : songs_) if (x.start <= heardAt_ && !x.ended) s = &x;
    return s;
}

int64_t SkipStore::pastEnd() const {
    const Song* s = heard();
    if (!ahead_ || !s) return 0;
    const size_t after = (size_t)(std::find_if(songs_.begin(), songs_.end(), [&](const Song& x) { return &x == s; }) - songs_.begin()) + 1;
    return after < songs_.size() && songs_[after].ended ? std::max<int64_t>(0, pos_ - songs_[after].start) : 0;
}

int SkipStore::heardNumber() const {
    if (ahead_) { const Song* s = heard(); return s ? s->number : -1; }
    if (liveSongs_.empty()) return -1;
    int n = liveSongs_.front().number;
    for (const Start& s : liveSongs_) if (s.start <= liveAt_) n = s.number;
    return n;
}

// The song that follows the heard one. A number the early copy left out (the sender's Next button) is known only when the songs around it were seen.
const SkipStore::Song* SkipStore::next() const {
    const int h = heardNumber();
    if (h < 0) return nullptr;
    for (size_t i = 0; i < songs_.size(); i++) {
        if (!newer(songs_[i].number, h)) continue;
        if (songs_[i].number != (uint16_t)(h + 1) && (i == 0 || newer(songs_[i - 1].number, h))) return nullptr;
        while (i + 1 < songs_.size() && songs_[i + 1].number == songs_[i].number) i++;   // the list was edited: another song took its place
        return songs_[i].ended ? nullptr : &songs_[i];
    }
    return nullptr;
}

bool SkipStore::possible(int64_t frames) const {
    const Song* s = next();
    return s && s->start >= first_ * kPacket && s->start + frames <= newest_ * kPacket - 64;   // a new decoder gives its last few frames a packet later
}

std::string SkipStore::nextTitle() const { const Song* s = next(); return s ? s->text.metadata().nowPlaying : std::string(); }
std::string SkipStore::heardTitle() const { const Song* s = heard(); return s ? s->text.metadata().nowPlaying : std::string(); }

GuideView SkipStore::guide(const GuideView& live) const {
    const Song* s = heard();
    if (!s) return live;
    GuideView v;
    v.valid = true;
    v.superframe = sf_;
    v.counter = s->number;
    v.trackCount = live.trackCount;
    v.trackIndex = v.trackCount > 0 ? (int)((s->number - 1u) % (unsigned)v.trackCount) + 1 : 0;
    v.durationSec = s->seconds;
    v.advance((double)(heardAt_ - s->start) / 48000);
    for (const GuideEntry& e : live.upcoming) if (newer(e.counter, s->number)) v.upcoming.push_back(e);
    const auto add = [&](const GuideEntry& n) {
        if (newer(n.counter, s->number) && std::none_of(v.upcoming.begin(), v.upcoming.end(), [&](const GuideEntry& e) { return e.counter == n.counter; })) v.upcoming.push_back(n);
    };
    // what the live guide does not reach, or has not said yet
    for (const Song& x : songs_) if (!x.ended) add({x.number, x.text.metadata().nowPlaying, x.seconds});
    for (const GuideEntry& e : toCome_.view(sf_).upcoming) add(e);
    std::sort(v.upcoming.begin(), v.upcoming.end(), [](const GuideEntry& a, const GuideEntry& b) { return newer(b.counter, a.counter); });
    if (v.upcoming.size() > (size_t)kGuideRing) v.upcoming.resize((size_t)kGuideRing);
    return v;
}

void SkipStore::keepOld(const std::vector<float>& old, const std::vector<float>& after) {
    fade_ = old;
    fade_.insert(fade_.end(), after.begin(), after.end());
    fade_.resize((size_t)kFade * 2, 0.f);
}

void SkipStore::blend(std::vector<float>& a, size_t at) {
    if (fade_.empty() || at >= a.size()) return;
    const size_t n = std::min(fade_.size(), a.size() - at), done = (size_t)kFade * 2 - fade_.size();
    for (size_t i = 0; i < n; i++) {
        const float w = ((float)((done + i) / 2) + 0.5f) / (float)kFade;
        a[at + i] = w * a[at + i] + (1 - w) * fade_[i];
    }
    fade_.erase(fade_.begin(), fade_.begin() + (long)n);
}

void SkipStore::begin(int64_t start) {
    dec_ = std::make_unique<Music4Decoder>(kbps_);
    started_ = false;
    missing_ = 0;
    const int64_t own = start / kPacket;
    feed_ = packets_.count(own - 1) ? own - 1 : own;   // the packet before it gives the decoder its run-up
    sound_.clear();
    pos_ = feed_ * kPacket;
    ahead_ = true;
    std::vector<float> runUp;
    fade_.swap(runUp);   // not under the run-up
    std::vector<float> dropped;
    produce(start - pos_, dropped);
    fade_.swap(runUp);
    heardAt_ = start;
}

void SkipStore::produce(int64_t frames, std::vector<float>& out) {
    heardAt_ = pos_;
    while ((int64_t)sound_.size() / 2 < frames) {
        const auto it = packets_.find(feed_);
        const bool good = it != packets_.end() && dec_->packet(it->second.data(), it->second.size());
        if (it == packets_.end()) dec_->lost();   // a packet that cannot be read counts as lost by itself
        missing_ = good ? 0 : missing_ + 1;
        const bool wasStarted = started_;
        started_ = started_ || good;
        dec_->read(sound_);
        // nothing comes before the first good packet, whose sound comes with the one after it
        if (!wasStarted) sound_.resize((size_t)(feed_ * kPacket - pos_) * 2, 0.f);
        feed_++;
    }
    const size_t at = out.size();
    out.insert(out.end(), sound_.begin(), sound_.begin() + (long)(frames * 2));
    sound_.erase(sound_.begin(), sound_.begin() + (long)(frames * 2));
    pos_ += frames;
    blend(out, at);
}

void SkipStore::skip(std::vector<float>& old, const std::vector<float>& after) {
    const int64_t start = next()->start, frames = (int64_t)old.size() / 2;
    keepOld(old, after);
    begin(start);
    old.clear();
    produce(frames, old);
}

void SkipStore::play(int packets, std::vector<float>& out) { produce(packets * kPacket, out); }

std::vector<float> SkipStore::following() {
    std::vector<float> f(sound_.begin(), sound_.begin() + (long)std::min(sound_.size(), (size_t)kFade * 2));
    return f;
}

std::unique_ptr<Music4Decoder> SkipStore::goLive(std::vector<float>& old, const std::vector<float>& after) {
    auto d = std::make_unique<Music4Decoder>(liveKbps_ ? liveKbps_ : kbps_);
    std::vector<float> s;
    for (const auto& [n, p] : live_) if (p.empty() || !d->packet(p.data(), p.size())) d->lost();
    d->read(s);
    keepOld(old, after);
    if (s.size() < old.size()) s.insert(s.begin(), old.size() - s.size(), 0.f);
    old.assign(s.end() - (long)old.size(), s.end());
    blend(old, 0);
    ahead_ = false;
    dec_.reset();
    sound_.clear();
    missing_ = 0;
    return d;
}

}  // namespace dect2::kaalm
