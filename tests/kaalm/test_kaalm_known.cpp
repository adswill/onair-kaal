// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Known bits (known.h): at a C/N where no piece decodes by itself the real receiver gets nearly all of them once it has heard a round of everything; and no guess,
// right, wrong or on noise, lets wrong content through. test_kaalm_known <tries> runs that many of the second kind (20000 took a minute).
// One thing is counted apart: the code of the M2 backup has words only 14 coded bits apart, and no checksum covers its sound. Near its limit about 0.5 % of the
// pieces it decodes are such a neighbour of what was sent, a few bits of sound off, with nothing known as well as with known bits.
#include "dect2/kaalm/known.h"
#include "known_signal.h"
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
using namespace knownsig;

static int failures = 0;
static void check(bool ok, const char* what) { printf("%s: %s\n", ok ? "ok  " : "FAIL", what); failures += !ok; }

static void receiver(ProtectionLevel level, bool pictures, double cn, const char* name) {
    const bool m2 = level == ProtectionLevel::StrongBackup;
    const int learn = 34, weak = 16, pad = 20000;
    Generator g;
    station(g, level, learn + weak, pictures, 9);
    std::vector<float> x((size_t)pad, 0.f);
    const auto y = g.render();
    x.insert(x.end(), y.begin(), y.end());
    x.insert(x.end(), (size_t)pad, 0.f);
    const OfdmConfig oc = m2 ? m2OfdmConfig(M2Profile()) : ofdmConfigFor(profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), level));
    const OfdmLayout L(oc);
    double power = 0;
    for (float v : y) power += (double)v * v / (double)y.size();
    kaalmtest::Rng r(3);
    const size_t learnt = (size_t)pad + (size_t)learn * (size_t)L.frameSamples();
    for (size_t i = 0; i < x.size(); i++) x[i] += (float)(std::sqrt(power * oc.fs / 2 / L.bandwidthHz() / std::pow(10, (i < learnt ? 35 : cn) / 10)) * r.gauss());
    KaalmReceiver rx(widthProfileId(1, 3, SignalVariant::Strong), (int)oc.fs);
    for (size_t i = 0; i < x.size(); i += 4800) { rx.feed(&x[i], std::min<size_t>(4800, x.size() - i)); rx.takeAudio(); }
    const auto& s = rx.status().slots[0];
    printf("%s at %.2f dB: %llu superframes decoded, %llu of %llu failed ones with known bits\n", name, cn, (unsigned long long)s.levelOkCount[0], (unsigned long long)s.knownSaved, (unsigned long long)s.knownTried);
    check(s.levelOkCount[0] + 4 >= (uint64_t)(learn + weak) && s.knownSaved + 6 >= (uint64_t)weak, "pieces that fail alone decode with known bits");
}

// One kind of piece with a memory that is right, a little wrong or of no use.
struct Kind { const char* name; const MultilevelMapper* m; KnownBits::Places w; float lo, hi; };

static void noWrongContent(int tries) {
    const BroadcastProfile p = profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), ProtectionLevel::Strong);
    const MultilevelMapper strong(p, 0);
    const M2Format f;
    KnownBits::Places ws, wf, wb;
    ws.control = wb.control = true;
    ws.pictures = slotPayloadLayout(p, computeBudget(p).slots[0]).pictureRecOff;
    wf.pictures = {kM2FullUsedBytes - kPictureRecordBytes};
    wf.zerosFrom = kM2FullUsedBytes; wf.zerosTo = f.fullBytes();
    const Kind kinds[3] = {{"strong", &strong, ws, 0.56f, 0.8f}, {"M2 full", &f.full(), wf, 0.56f, 0.8f}, {"M2 backup", &f.backup(), wb, 0.9f, 1.4f}};
    std::atomic<int> next{0}, saved{0}, wrong{0}, guessed{0}, noise{0}, neighbours{0};
    std::vector<std::thread> pool;
    const auto one = [&](int t) {
        kaalmtest::Rng r(4000000 + (uint64_t)t);
        const Kind& k = kinds[t % 3];
        const int how = t / 3 % 5;   // 0 the memory is right, 1 another name, 2 another picture record, 3 another clock, 4 the bytes the memory knows arrive, all others are noise
        const LevelPlan& lp = k.m->levels()[0];
        ControlBlock cb;
        cb.profile = 3; cb.audioLayers = 1; cb.audioChannels = 2; cb.slotName = "Known One"; cb.callsign = "KN1"; cb.pictureBytes = 264; cb.senderMajor = 4;
        cb.superframe = 100 + (uint32_t)(r.next() % 100000); cb.utcSeconds = 1765700000u + (uint32_t)(cb.superframe * 1.36);
        cb.meta.total = cb.meta.len = 30;
        for (int i = 0; i < 30; i++) cb.meta.data[i] = (uint8_t)(r.next() >> 20);
        Picture pic;
        pic.id = 5; pic.data = randomBytes(r, 256);
        const auto record = pictureRecords({pic}).back();
        Bytes info = randomBytes(r, lp.infoBytes);
        if (k.w.control) { const auto c = cb.pack(); std::copy(c.begin(), c.end(), info.begin()); }
        for (size_t o : k.w.pictures) std::copy(record.begin(), record.end(), info.begin() + (long)o);
        std::fill(info.begin() + (long)k.w.zerosFrom, info.begin() + (long)k.w.zerosTo, (uint8_t)0);
        // the memory
        KnownBits known(1.36, 0);
        ControlBlock old = cb;
        if (how == 1) old.slotName = "Known Two";
        old.superframe -= 1;
        old.utcSeconds = 1765700000u + (uint32_t)(old.superframe * 1.36) + (how == 3);
        known.control(0, old.pack().data(), 41.1);
        if (how == 2) pic.data[r.next() % 256] ^= (uint8_t)(1 + r.next() % 255);
        known.picture(pictureRecords({pic}).back().data());
        const float sd = k.lo + (k.hi - k.lo) * (float)r.uni();
        const std::vector<uint8_t> bits = k.m->levelBits(0, info);
        std::vector<float> llr(bits.size());
        for (size_t i = 0; i < llr.size(); i++) llr[i] = ((how == 4 ? 0.f : bits[i] ? -1.f : 1.f) + sd * (float)r.gauss()) * 2 / (sd * sd);
        if (how == 4) {
            std::vector<ByteRange> there;
            if (k.w.control) there.push_back({0, kControlBytes});
            for (size_t o : k.w.pictures) there.push_back({o, o + kPictureRecordBytes});
            for (const ByteRange& b : there) for (size_t i = b.from * 8; i < b.to * 8; i++) { const size_t at = k.m->codedPosition(0, i); llr[at] = (bits[at] ? -1.f : 1.f) * 2 / (sd * sd); }
        }
        auto d = k.m->decodeLevel(0, llr);
        if (d.allOk()) return;
        const auto before = d.infoBytes;
        const auto g = known.guess(*k.m, llr, k.w, 0, 42.0, d, true);
        guessed += std::count(g.mask.begin(), g.mask.end(), 0xFF) >= 32;
        const bool ok = known.decode(*k.m, llr, k.w, 0, 42.0, d);
        ok ? saved++ : noise += how == 4;
        if (ok ? d.infoBytes == info && how != 4 : d.infoBytes == before) return;
        int apart = 0;
        for (size_t i = 0; i < bits.size(); i++) apart += d.hardBits[i] != bits[i];
        if (ok && how != 4 && k.m == &f.backup() && apart <= 16 && std::equal(info.begin(), info.begin() + kControlBytes, d.infoBytes.begin())) { neighbours++; return; }
        wrong++;
        printf("WRONG: try %d, %s, memory %d, %s, %d coded bits off, noise %.3f\n", t, k.name, how, ok ? "taken" : "refused but changed", apart, sd);
    };
    for (int i = 0; i < 3; i++) pool.emplace_back([&] { for (int t; (t = next++) < tries;) one(t); });
    for (auto& t : pool) t.join();
    printf("%d tries: %d failed pieces guessed, %d saved, %d on noise refused, %d wrong; %d neighbours in the backup's code\n", tries, guessed.load(), saved.load(), noise.load(), wrong.load(), neighbours.load());
    check(wrong == 0, "no wrong content");
    check(neighbours <= 2 + saved / 50, "no more neighbours than the code has by itself");
    check(guessed > tries / 2 && saved > tries / 20 && noise > tries / 10, "the tries try something");
}

int main(int ac, char** av) {
    if (ac < 2) {
        receiver(ProtectionLevel::Strong, true, 15.3, "strong with pictures");
        receiver(ProtectionLevel::Medium, false, 10.5, "medium without pictures");
        receiver(ProtectionLevel::StrongBackup, true, 6.15, "backup");
    }
    noWrongContent(ac > 1 ? atoi(av[1]) : 600);
    return failures ? 1 : 0;
}
