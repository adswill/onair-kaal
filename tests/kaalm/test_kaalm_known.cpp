// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Known bits (known.h): at a C/N where no piece decodes by itself the real receiver gets nearly all of them once it has heard a round of everything; and no guess,
// right, wrong or on noise, lets wrong content through. test_kaalm_known <tries> [first] runs that many of the second kind (20000 took five minutes).
// The code of the M2 backup has words only 14 coded bits apart: near its limit it takes such a neighbour for what was sent in about 0.5 % of the pieces, and the
// checksum over the whole piece has to notice. test_kaalm_known undetected <tries> [kind]: how many wrong pieces the codes alone let through near their limits.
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

static void noWrongContent(int tries, int first) {
    const BroadcastProfile p = profileWithLevel(widthProfileId(1, 3, SignalVariant::Strong), ProtectionLevel::Strong);
    const MultilevelMapper strong(p, 0);
    const M2Format f;
    KnownBits::Places ws, wf, wb;
    ws.control = wb.control = true;
    ws.sealAt = wb.sealAt = kControlBytes - 2;
    wf.sealAt = kM2FullUsedBytes;
    ws.pictures = slotPayloadLayout(p, computeBudget(p).slots[0]).pictureRecOff;
    wf.pictures = {kM2FullUsedBytes - kPictureRecordBytes};
    wf.zerosFrom = kM2FullUsedBytes + 2; wf.zerosTo = f.fullBytes();
    const Kind kinds[3] = {{"strong", &strong, ws, 0.56f, 0.8f}, {"M2 full", &f.full(), wf, 0.56f, 0.8f}, {"M2 backup", &f.backup(), wb, 0.9f, 1.4f}};
    std::atomic<int> next{first}, saved{0}, wrong{0}, guessed{0}, noise{0}, neighbours{0};   // neighbours: noticed by the checksum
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
        sealPiece(info.data(), info.size(), k.w.sealAt);
        Bytes right = info;   // as the receiver hands it on
        if (!KnownBits::open(k.w, right)) check(false, "a sealed piece opens");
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
        if (d.allOk()) {
            Bytes head = d.infoBytes;
            if (d.infoBytes == info) return;
            if (!KnownBits::open(k.w, head)) { neighbours++; return; }
            wrong++;
            printf("WRONG: try %d, %s, decoded by itself, noise %.3f\n", t, k.name, sd);
            return;
        }
        const auto before = d.infoBytes;
        const auto g = known.guess(*k.m, llr, k.w, 0, 42.0, d, true);
        guessed += std::count(g.mask.begin(), g.mask.end(), 0xFF) >= 32;
        const bool ok = known.decode(*k.m, llr, k.w, 0, 42.0, d);
        ok ? saved++ : noise += how == 4;
        if (ok ? d.infoBytes == right && how != 4 : d.infoBytes == before) return;
        int apart = 0;
        for (size_t i = 0; i < bits.size(); i++) apart += d.hardBits[i] != bits[i];
        wrong++;
        printf("WRONG: try %d, %s, memory %d, %s, %d coded bits off, noise %.3f\n", t, k.name, how, ok ? "taken" : "refused but changed", apart, sd);
    };
    for (int i = 0; i < 3; i++) pool.emplace_back([&] { for (int t; (t = next++) < first + tries;) one(t); });
    for (auto& t : pool) t.join();
    printf("%d tries: %d failed pieces guessed, %d saved, %d on noise refused, %d wrong; %d wrong pieces noticed by their checksum\n", tries, guessed.load(), saved.load(), noise.load(), wrong.load(), neighbours.load());
    check(wrong == 0, "no wrong content");
    check(guessed > tries / 2 && saved > tries / 20 && noise > tries / 10, "the tries try something");
}

// The codes alone, nothing known: pieces taken for right that are wrong, at noise where 1 % to 99 % of them fail.
static void undetected(int tries, int only) {
    const ProfileId id = widthProfileId(1, 3, SignalVariant::Strong);
    const M2Format f;
    const MultilevelMapper s(profileWithLevel(id, ProtectionLevel::Strong), 0), m(profileWithLevel(id, ProtectionLevel::Medium), 0), w(profileWithLevel(id, ProtectionLevel::Weak), 0), e(profileWithLevel(id, ProtectionLevel::ExtraWeak), 0), x(profileWithLevel(id, ProtectionLevel::ExtraStrong), 0);
    const struct { const char* name; const MultilevelMapper* m; size_t sealAt; } kinds[] = {{"strong", &s, kControlBytes - 2}, {"medium", &m, kControlBytes - 2}, {"weak", &w, kControlBytes - 2}, {"M2 full", &f.full(), kM2FullUsedBytes}, {"M2 backup", &f.backup(), kControlBytes - 2}, {"extra weak", &e, kControlBytes - 2}, {"extra strong", &x, kControlBytes - 2}};
    for (const auto& k : kinds) {
        if (only >= 0 && &k != &kinds[only]) continue;
        const auto run = [&](float sd, int n, uint64_t seed, int count[4]) {   // count: decoded, wrong, wrong that the checksum takes, coded bits off at the least
            std::atomic<int> next{0}, ok{0}, wrong{0}, taken{0}, least{1 << 30};
            std::vector<std::thread> pool;
            for (int i = 0; i < 3; i++) pool.emplace_back([&] {
                for (int t; (t = next++) < n;) {
                    kaalmtest::Rng r(seed + (uint64_t)t);
                    Bytes info = randomBytes(r, k.m->levels()[0].infoBytes);
                    sealPiece(info.data(), info.size(), k.sealAt);
                    const std::vector<uint8_t> bits = k.m->levelBits(0, info);
                    std::vector<float> llr(bits.size());
                    for (size_t i = 0; i < llr.size(); i++) llr[i] = ((bits[i] ? -1.f : 1.f) + sd * (float)r.gauss()) * 2 / (sd * sd);
                    auto d = k.m->decodeLevel(0, llr);
                    if (!d.allOk()) continue;
                    ok++;
                    if (d.infoBytes == info) continue;
                    wrong++;
                    int apart = 0;
                    for (size_t i = 0; i < bits.size(); i++) apart += d.hardBits[i] != bits[i];
                    for (int was = least; apart < was && !least.compare_exchange_weak(was, apart);) {}
                    taken += openPiece(d.infoBytes.data(), d.infoBytes.size(), k.sealAt);
                }
            });
            for (auto& t : pool) t.join();
            count[0] = ok; count[1] = wrong; count[2] = taken; count[3] = wrong ? least.load() : 0;
        };
        float lo = 0.3f, hi = 2.5f;
        for (int i = 0; i < 9; i++) { const float mid = (lo + hi) / 2; int c[4]; run(mid, 60, 1000, c); (c[0] > 30 ? lo : hi) = mid; }
        for (const float scale : {0.97f, 1.f, 1.03f}) {
            int c[4];
            run(lo * scale, tries / 3, 5000000, c);
            printf("%-9s noise %.3f: %d of %d decoded, %d of them wrong (%d coded bits off at the least), %d not noticed\n", k.name, lo * scale, c[0], tries / 3, c[1], c[3], c[2]);
            fflush(stdout);
        }
    }
}

int main(int ac, char** av) {
    if (ac > 2 && std::string(av[1]) == "undetected") { undetected(atoi(av[2]), ac > 3 ? atoi(av[3]) : -1); return 0; }
    if (ac < 2) {
        receiver(ProtectionLevel::Strong, true, 15.3, "strong with pictures");
        receiver(ProtectionLevel::Medium, false, 10.5, "medium without pictures");
        receiver(ProtectionLevel::StrongBackup, true, 6.15, "backup");
    }
    noWrongContent(ac > 1 ? atoi(av[1]) : 600, ac > 2 ? atoi(av[2]) : 0);
    return failures ? 1 : 0;
}
