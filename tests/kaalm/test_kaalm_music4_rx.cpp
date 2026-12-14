// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Receiving KAVA music version 4: the sound is that of Music4Decoder, sample for sample, at every bitrate, for one service and for several, from the middle of a
// song, across lost superframes and changes of service, bitrate, level and codec; what belongs to the sound waits for it. A sound this build does not know is silent
// (so is this one when the KAVA library lacks it).
#include "dect2/kaalm/receiver.h"
#include "music4_signal.h"
#include <chrono>
#include <cstdio>

using namespace dect2::kaalm;
using namespace kaalmtest;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
constexpr uint8_t kM4 = kMusic4Flag | 2;
constexpr size_t kPk = 2 * kMusic4Frames;   // floats of one packet
using Packets = std::vector<std::vector<uint8_t>>;

BroadcastProfile one(int kbps) { return profileWithFamily(widthProfileId(1, shareRateIndex(kbps), SignalVariant::Strong), CodeFamily::Strong); }
double rms(const std::vector<float>& a, size_t from, size_t to) {
    double e = 0;
    to = std::min(to, a.size());
    for (size_t i = from; i < to; i++) e += (double)a[i] * a[i];
    return to > from ? std::sqrt(e / (double)(to - from)) : 0;
}
std::vector<uint8_t> join(const Packets& p, size_t from, int n) {
    std::vector<uint8_t> a;
    for (int i = 0; i < n; i++) a.insert(a.end(), p.at(from + (size_t)i).begin(), p.at(from + (size_t)i).end());
    return a;
}

// A receiver with what it did: for every superframe the number the control block gave it, or -1 for a lost one.
struct Listener {
    KaalmReceiver rx;
    std::vector<long> seen;
    std::vector<size_t> soundAt;      // samples there were after each of them
    std::vector<std::string> cannot;  // what each of them said of the version it needs
    std::vector<float> sound;
    uint64_t frames = 0, lost = 0;
    explicit Listener(ProfileId id) : rx(id) {}
    void feed(const std::vector<float>& x) {
        for (size_t i = 0; i < x.size(); i += 4800) {
            rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i));
            const KaalmStatus& st = rx.status();
            if (st.superframes != frames) {
                const bool good = st.slots[(size_t)rx.selectedSlot()].controlOk;
                for (uint64_t k = lost + (good ? 0 : 1); k < st.lostSuperframes; k++) seen.push_back(-1);
                ControlBlock cb;
                seen.push_back(good && rx.lastControl(cb) ? (long)cb.superframe : -1);
                frames = st.superframes; lost = st.lostSuperframes;
            }
            const std::vector<float> a = rx.takeAudio();
            sound.insert(sound.end(), a.begin(), a.end());
            soundAt.resize(seen.size(), sound.size());
            cannot.resize(seen.size(), versionNeededText(st.slots[(size_t)rx.selectedSlot()]));
        }
    }
    void silence(double sec) { feed(std::vector<float>((size_t)(sec * rx.profile().sampleRate), 0.f)); }
};
// The decoder's own output for what the listener got, from its superframe `from` on.
std::vector<float> direct(int kbps, const Packets& p, int perFrame, const std::vector<long>& seen, long first = 0) {
    Music4Decoder d(kbps);
    std::vector<float> o;
    for (long sf : seen)
        for (int k = 0; k < perFrame; k++) {
            const size_t i = (size_t)((sf - first) * perFrame + k);
            if (sf < 0 || i >= p.size()) d.lost(); else d.packet(p[i].data(), p[i].size());
        }
    d.read(o);
    return o;
}
long count(const std::vector<long>& v, bool good) { return (long)std::count_if(v.begin(), v.end(), [&](long x) { return (x >= 0) == good; }); }

void everyRate(int kbps, const Packets& p) {
    Signal s(one(kbps));
    const int n = s.packetsPerFrame(), SF = (int)p.size() / n;
    CHECK(s.areaBytes() == (size_t)n * music4PacketBytes(kbps), "%d kbit/s: an area of %zu bytes for %d packets", kbps, s.areaBytes(), n);
    std::vector<std::vector<float>> x;
    for (int f = 0; f < SF; f++) x.push_back(s.frame((uint64_t)f, {{kM4, join(p, (size_t)(f * n), n)}}));
    // from the start, the middle of a superframe (tune-in), and with a superframe gone
    for (int how = 0; how < 3; how++) {
        Listener l(s.profile().id);
        for (int f = 0; f < SF; f++) {
            if (how == 1 && f == 0) continue;
            std::vector<float> y = x[(size_t)f];
            if (how == 1 && f == 1) y.erase(y.begin(), y.begin() + (long)(y.size() / 3));
            if (how == 2 && f == SF / 2) y.assign(y.size(), 0.f);
            l.feed(y);
        }
        l.silence(0.5);
        const std::vector<float> want = direct(kbps, p, n, l.seen);
        const long good = count(l.seen, true), bad = count(l.seen, false);
        printf("%d kbit/s, %s: %ld superframes, %ld lost, %.2f s of sound, rms %.3f\n", kbps, how == 0 ? "from the start" : how == 1 ? "tuned in" : "one lost", good, bad, (double)l.sound.size() / 96000, rms(l.sound, 0, l.sound.size()));
        CHECK(l.sound == want, "%d kbit/s, case %d: not the decoder's own sound (%zu, %zu samples)", kbps, how, l.sound.size(), want.size());
        CHECK(good >= SF - (how ? 2 : 1) && rms(l.sound, 0, l.sound.size()) > 0.02, "%d kbit/s, case %d: %ld of %d superframes", kbps, how, good, SF);
        CHECK(l.rx.audioChannels() == 2 && !l.rx.status().slots[0].unsupported, "%d kbit/s: channels", kbps);
        if (how == 2) {
            CHECK(bad >= 1, "nothing was lost");
            CHECK(l.sound.size() >= (size_t)((SF - 1) * n - 1) * kPk, "the gap is not covered: %.2f s", (double)l.sound.size() / 96000);
            Music4Decoder d(kbps);
            std::vector<float> clean;
            for (const auto& q : p) d.packet(q.data(), q.size());
            d.read(clean);
            const size_t skip = (size_t)(l.seen[0] * n) * kPk;   // superframes before the lock
            const size_t gap = (size_t)((SF / 2) * n) * kPk - skip;
            for (size_t h = gap; h + kPk / 4 <= l.sound.size(); h += kPk / 4) {
                double e = 0, w = 0;
                for (size_t i = h; i < h + kPk / 4; i++) { const double d2 = l.sound[i] - clean[i + skip]; e += d2 * d2; w += (double)clean[i + skip] * clean[i + skip]; }
                printf(" %.0f", 10 * std::log10((e + 1e-12) / (w + 1e-12)));
            }
            printf("\n");
        }
    }
}

// One service goes to another codec and back, and to a sound nobody knows.
void codecChange(const Packets& p16) {
    const BroadcastProfile p = one(16);
    Signal s(p);
    const double T = p.superframeSeconds();
    Generator old;
    old.setProfile(p.id, CodeFamily::Strong);
    SlotInput in;
    in.pcm = music(4 * T, 1);
    old.setSlot(0, in);
    uint8_t oldByte = 0;
    old.setControlHook([&](ControlBlock& cb) { oldByte = cb.audioChannels; });
    std::vector<Service> plan;
    for (int f = 0; f < 4; f++) plan.push_back({kM4, p16[(size_t)f]});
    for (int f = 0; f < 4; f++) { std::vector<uint8_t> a = s.areaOf(old, 0, f); plan.push_back({oldByte, a}); }
    for (int f = 4; f < 7; f++) plan.push_back({kM4, p16[(size_t)f]});
    Listener l(p.id);
    for (size_t f = 0; f < plan.size(); f++) l.feed(s.frame(f, {plan[f]}));
    l.silence(0.5);
    CHECK(l.seen.size() == 11 && l.seen[0] == 0 && l.seen[10] == 10, "codec change: superframes lost");
    Music4Decoder a(16), b(16);
    std::vector<float> first, third;
    for (int f = 0; f < 4; f++) a.packet(p16[(size_t)f].data(), p16[(size_t)f].size());
    a.finish(); a.read(first);
    for (int f = 4; f < 7; f++) b.packet(p16[(size_t)f].data(), p16[(size_t)f].size());
    b.read(third);
    CHECK(first.size() == 4 * kPk && l.sound.size() >= 9 * kPk, "codec change: %.2f s", (double)l.sound.size() / 96000);
    if (l.sound.size() < 9 * kPk) return;
    CHECK(std::equal(first.begin(), first.end(), l.sound.begin()), "the end of the new sound is missing");
    CHECK(std::equal(third.begin(), third.end(), l.sound.end() - (long)third.size()), "the new sound after the old one");
    CHECK(rms(l.sound, 5 * kPk, 8 * kPk) > 0.02, "the old sound in between");
}

// Nothing is played for a sound this build does not know, and the next one it knows is played again.
void unknown(uint8_t byte, const BroadcastProfile& p, const char* what) {
    Signal s(p);
    Generator old;
    old.setProfile(p.id, CodeFamily::Strong);
    SlotInput in;
    in.pcm = music(5 * p.superframeSeconds());
    old.setSlot(0, in);
    uint8_t oldByte = 0;
    old.setControlHook([&](ControlBlock& cb) { oldByte = cb.audioChannels; });
    Listener l(p.id);
    for (int f = 0; f < 5; f++) {
        std::vector<uint8_t> a = s.areaOf(old, 0, f);
        l.feed(s.frame((uint64_t)f, {f == 2 || f == 3 ? Service{byte, a} : Service{oldByte, a}}));
    }
    l.silence(0.5);
    CHECK(l.seen == std::vector<long>({0, 1, 2, 3, 4}), "%s: superframes lost", what);
    if (l.seen.size() != 5) return;
    printf("%s: %.2f s of sound before, %.2f s in it, %.2f s after it\n", what, (double)l.soundAt[1] / 96000, (double)(l.soundAt[3] - l.soundAt[1]) / 96000, (double)(l.soundAt[4] - l.soundAt[3]) / 96000);
    for (size_t f = 0; f < 5; f++) CHECK(l.cannot[f].empty() != (f == 2 || f == 3), "%s: superframe %zu says '%s'", what, f, l.cannot[f].c_str());
    CHECK(l.soundAt[1] > 0 && l.soundAt[3] == l.soundAt[1] && l.soundAt[4] > l.soundAt[3], "%s: played", what);
}

// The services of one channel, with rates of their own; a listener who goes from one to the other, and a service that changes its rate.
void several(const Packets& p16, const Packets& p8, const Packets& p4) {
    const BroadcastProfile p = profileWithFamily(widthProfileId(2, shareRateIndex(16), SignalVariant::Strong), CodeFamily::Strong);
    Signal s(p);
    const int SF = 7;
    const auto svc = [](int kbps, const Packets& q, int f) { return Service{kM4, q[(size_t)f], kbps}; };
    // service 0: 8 kbit/s, from superframe 4 on 4 kbit/s; service 1: 16 kbit/s
    std::vector<std::vector<float>> x;
    for (int f = 0; f < SF; f++) x.push_back(s.frame((uint64_t)f, {f < 4 ? svc(8, p8, f) : svc(4, p4, f - 4), svc(16, p16, f)}));
    for (int sel = 0; sel < 2; sel++) {
        Listener l(p.id);
        l.rx.selectSlot(sel);
        for (const auto& y : x) l.feed(y);
        l.silence(0.5);
        CHECK(l.seen.size() >= (size_t)SF && l.seen[0] == 0 && l.seen[SF - 1] == SF - 1, "several: superframes lost");
        std::vector<float> want;
        if (sel) want = direct(16, p16, 1, {0, 1, 2, 3, 4, 5, 6});
        else {
            Music4Decoder a(8);
            for (int f = 0; f < 4; f++) a.packet(p8[(size_t)f].data(), p8[(size_t)f].size());
            a.finish(); a.read(want);
            const std::vector<float> b = direct(4, p4, 1, {0, 1, 2});
            want.insert(want.end(), b.begin(), b.end());
        }
        CHECK(l.sound.size() >= want.size() && std::equal(want.begin(), want.end(), l.sound.begin()), "service %d of two: not the decoder's own sound", sel);
    }
    Listener l(p.id);
    for (int f = 0; f < SF; f++) {
        if (f == 2) { l.silence(0); l.rx.selectSlot(1); l.sound.clear(); }
        if (f == 5) { l.rx.selectSlot(0); l.sound.clear(); }
        l.feed(x[(size_t)f]);
    }
    l.silence(0.1);
    const std::vector<float> want = direct(4, p4, 1, {5, 6}, 4);
    const bool late = l.seen.back() == 6;
    CHECK(late && !l.sound.empty() && l.sound.size() >= want.size(), "back on service 0: %zu samples", l.sound.size());
    // superframe 4 may come out after the change, then it is heard too; never anything older
    const std::vector<float> want4 = direct(4, p4, 1, {4, 5, 6}, 4);
    CHECK(l.sound == want || l.sound == want4, "back on service 0: old sound (%.2f s)", (double)l.sound.size() / 96000);
}

// The level of the signal changes in the middle of a song (finding the new one takes the receiver two superframes): the sound goes on.
void levelChange(const Packets& p16) {
    const ProfileId id = one(16).id;
    Signal a(profileWithLevel(id, ProtectionLevel::Strong)), b(profileWithLevel(id, ProtectionLevel::Medium));
    Listener l(id);
    for (int f = 0; f < 8; f++) l.feed((f < 4 ? a : b).frame((uint64_t)f, {{kM4, p16[(size_t)f]}}));
    l.silence(0.5);
    CHECK(l.sound == direct(16, p16, 1, l.seen) && l.rx.profile().level == ProtectionLevel::Medium, "level change: not the decoder's own sound");
    CHECK(count(l.seen, true) >= 6, "level change: %ld of 8 superframes", count(l.seen, true));
}

void retune(const Packets& p16) {
    Signal s(one(16));
    Listener l(s.profile().id);
    for (int f = 0; f < 4; f++) l.feed(s.frame((uint64_t)f, {{kM4, p16[(size_t)f]}}));
    l.silence(0.05);
    l.rx.retuned(1e6);
    l.sound.clear(); l.seen.clear();
    for (int f = 4; f < 8; f++) l.feed(s.frame((uint64_t)f, {{kM4, p16[(size_t)f]}}));
    l.silence(0.5);
    std::vector<long> seen = l.seen;
    while (!seen.empty() && seen[0] < 0) seen.erase(seen.begin());
    CHECK(count(seen, true) >= 3 && l.sound == direct(16, p16, 1, seen), "hard retune: the sound of before");
}

// Now playing, the guide and pictures come with the sound they belong to.
void timing(const Packets& p16) {
    Signal s(one(16));
    const double T = s.profile().superframeSeconds();
    Picture pic;
    pic.id = 5; pic.title = "Cover"; pic.data.assign(200, 7);   // two records
    Listener l(s.profile().id);
    GuideView g;
    int textAt = -1, guideAt = -1, picAt = -1, rawText = -1, rawGuide = -1, rawPic = -1;
    MetadataAssembler raw;
    GuideAssembler rawG;
    PictureAssembler rawP;
    const int SF = (int)p16.size();
    const int change = 4;
    for (int f = 0; f < SF; f++) {
        StationMetadata md;
        md.nowPlaying = f < change ? "First" : "Other";
        s.gen.setMetadata(md);
        GuideSchedule gs;
        gs.trackCount = 2;
        gs.tracks = {{1, "First", (uint16_t)60, -f * T, ""}, {2, "Other", (uint16_t)60, (change - f) * T, ""}};
        s.gen.setSlotGuide(0, gs);
        s.gen.setPictures(f < change ? std::vector<Picture>() : std::vector<Picture>{pic});
        l.feed(s.frame((uint64_t)f, {{kM4, p16[(size_t)f]}}));
        l.silence(0);
        // what the signal itself says
        const auto y = joinLevels(s.gen.slotLevelBytes(0, 0));
        ControlBlock cb;
        CHECK(ControlBlock::unpack(y.data(), cb), "control block");
        raw.add(cb.meta); rawG.add(cb.meta, cb.superframe);
        const auto L = slotPayloadLayout(s.profile(), computeBudget(s.profile()).slots[0]);
        for (size_t o : L.pictureRecOff) rawP.addRecord(&y[o]);
        if (rawText < 0 && raw.metadata().nowPlaying == "Other") rawText = f;
        const GuideView rg = rawG.view((uint32_t)f, 0, T);
        if (rawGuide < 0 && rg.valid && rg.counter == 2) rawGuide = f;
        if (rawPic < 0 && rawP.completeCount()) rawPic = f;
        ControlBlock got;
        if (!l.rx.lastControl(got)) continue;
        const int at = (int)got.superframe;
        if (textAt < 0 && l.rx.metadata().nowPlaying == "Other") textAt = at;
        g = l.rx.guide();
        if (g.valid && g.counter == 1 && at >= 2) CHECK(std::fabs(g.elapsedSec - (at - 1) * T) < 1.1, "guide: %.2f s in superframe %d", g.elapsedSec, at);
        if (guideAt < 0 && g.valid && g.counter == 2) guideAt = at;
        CHECK(l.rx.pictures().size() == l.rx.pictureCount(), "pictures");
        if (picAt < 0 && l.rx.pictureCount()) picAt = at;
    }
    printf("sent and shown in superframe: text %d %d, guide %d %d, picture %d %d\n", rawText, textAt, rawGuide, guideAt, rawPic, picAt);
    CHECK(rawText >= change && textAt == rawText + 1, "now playing");
    CHECK(rawGuide >= change && guideAt == rawGuide + 1, "guide");
    CHECK(rawPic >= change && picAt == rawPic + 1, "picture");
}
}  // namespace

int main() {
    unknown(0x08 | 2, one(16), "an unknown flag");
    if (!kHasMusic4) {
        unknown(kM4, one(16), "music version 4 without the library");
        printf(g_fail ? "FAILED (%d)\n" : "OK (no music version 4 in this library)\n", g_fail);
        return g_fail != 0;
    }
    unknown(kM4 | kNewCodecFlag, one(16), "two codecs at once");
    unknown(kM4, one(24), "music version 4 at a bitrate it does not have");
    const std::vector<float> pcm = music(10 * 1.36 - 0.1);
    Packets p[6];
    const int rates[6] = {4, 8, 16, 32, 72, 128};
    for (int i = 0; i < 6; i++) {
        const auto t0 = std::chrono::steady_clock::now();
        p[i] = packets(rates[i], pcm);
        const auto t1 = std::chrono::steady_clock::now();
        direct(rates[i], p[i], 1, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9});
        const auto t2 = std::chrono::steady_clock::now();
        printf("%d kbit/s: %zu packets, encoding %.2f s, decoding %.1f %% of a core\n", rates[i], p[i].size(), std::chrono::duration<double>(t1 - t0).count(), 100 * std::chrono::duration<double>(t2 - t1).count() / 13.6);
        CHECK(p[i].size() >= 10, "%zu packets", p[i].size());
        everyRate(rates[i], p[i]);
    }
    codecChange(p[2]);
    several(p[2], p[1], p[0]);
    levelChange(p[2]);
    retune(p[2]);
    timing(p[2]);
    if (g_fail) { printf("FAILED (%d)\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
