// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M2 from the Generator to the sound of the KaalmReceiver (docs/KAALM-M2.md). The backup audio is a stand-in: its packets are numbered and its decoder gives
// the original sound of their time, 40 ms late, so every sample says where it comes from.
//  G1 clean: every packet, picture and text, in order, as real sound and as baseband
//  G2 tuned in somewhere: the backup is heard first, then the full sound, the same sample of the song at the change
//  G3 a broadcast made in segments by new Generators is the one made at once
//  G4 in noise: 12 dB is enough for the backup, 20 dB for the full sound
//     and where the full part comes only now and then, the sound goes back and forth without a jump
//  G5 three superframes gone, with their time or without: the counts, the length and the way back
//  restart: another programme right after the end of one is full from its first piece on; a change to a signal without a backup and back
//  G7 (only by name) processor time of the receiver against real time, beside the signal without a backup
//  (a name of a gate as argument runs that one only)
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include "music4_signal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

using namespace dect2::kaalm;
using kaalmtest::music;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
constexpr long kPiece = (long)kMusic4Frames;      // stereo frames of one piece, and samples of one superframe
constexpr size_t kPk = 2 * kMusic4Frames;         // floats of one piece
constexpr int kLate = 5;                          // piece p ends in superframe p + kLate
using Bytes = std::vector<uint8_t>;
using Sound = std::vector<float>;

// What goes out: N pieces of music with both packets of each.
struct Programme {
    int N = 0;
    Sound pcm, direct;            // the original; what the decoder of the full packets makes of it
    std::vector<Bytes> full, backup;
};
Bytes backupPacket(int n) {
    Bytes b(kM2BackupAudioBytes);
    b[0] = 0xB2; b[1] = (uint8_t)n; b[2] = (uint8_t)(n >> 8);
    uint32_t x = 0x12345u + (uint32_t)n * 2654435761u;
    for (size_t i = 3; i < b.size(); i++) { x = x * 1664525u + 1013904223u; b[i] = (uint8_t)(x >> 24); }
    return b;
}
Programme makeProgramme(int N) {
    Programme p;
    p.N = N;
    p.pcm = music(N * 1.36);
    p.pcm.resize((size_t)N * kPk);
    p.full = kaalmtest::packets(16, p.pcm);
    p.full.resize((size_t)N);
    for (int i = 0; i < N; i++) p.backup.push_back(backupPacket(i));
    Music4Decoder d(16);
    for (const Bytes& b : p.full) d.packet(b.data(), b.size());
    d.finish();
    d.read(p.direct);
    return p;
}
Sound decoded(const Programme& p, int from) {   // by a receiver whose first full packet is this one
    Music4Decoder d(16);
    for (size_t i = (size_t)from; i < p.full.size(); i++) d.packet(p.full[i].data(), p.full[i].size());
    d.finish();
    Sound o;
    d.read(o);
    return o;
}

struct StandIn {
    const Programme* p;
    std::vector<int> got;         // the numbers of the packets it was given, -1 for none
    int bad = 0;                  // packets that are not what was sent
    M2BackupCodec codec() {
        M2BackupCodec c;
        c.decoder = [this]() -> M2BackupCodec::Decode {
            return [this, held = Sound(), last = false](const uint8_t* b, Sound& out) mutable {
                out.insert(out.end(), held.begin(), held.end());
                held.clear();
                if (!b) {
                    got.push_back(-1);
                    if (!last) out.insert(out.end(), kPk, 0.f);
                    return;
                }
                const int n = b[1] | b[2] << 8;
                got.push_back(n);
                if (n >= p->N || std::memcmp(b, p->backup[(size_t)n].data(), kM2BackupAudioBytes)) { bad++; return; }
                const float* x = &p->pcm[(size_t)n * kPk];
                out.insert(out.end(), x, x + kPk - 2 * 1920);
                held.assign(x + kPk - 2 * 1920, x + kPk);
            };
        };
        return c;
    }
};

ProfileId id16() { return widthProfileId(1, shareRateIndex(16), SignalVariant::Strong); }
std::vector<Picture> twoPictures() {
    std::vector<Picture> v(2);
    for (int k = 0; k < 2; k++) {
        v[(size_t)k].id = (uint16_t)(5 + k);
        v[(size_t)k].title = k ? "Second" : "Cover";
        for (int i = 0; i < 500 + 300 * k; i++) v[(size_t)k].data.push_back((uint8_t)(i * 7 + k * 31 + i / 256));
    }
    return v;
}
SlotInput input(const Programme& p, int from, int n) {
    SlotInput in;
    in.name = "Radio M2";
    in.callsign = "LY0KA";
    in.pcm.assign((size_t)n * kPk, 0.f);
    for (int i = from; i < from + n; i++) {
        in.music4.insert(in.music4.end(), p.full[(size_t)i].begin(), p.full[(size_t)i].end());
        in.backup.insert(in.backup.end(), p.backup[(size_t)i].begin(), p.backup[(size_t)i].end());
    }
    return in;
}
void setUp(Generator& g, const Programme& p, int from, int n) {
    g.setProfile(id16(), ProtectionLevel::StrongBackup);
    g.setSlot(0, input(p, from, n));
    StationMetadata md;
    md.nowPlaying = "Every piece of it";
    g.setMetadata(md);
    g.setPictures(twoPictures());
}
template <class T> void append(std::vector<T>& a, const std::vector<T>& b) { a.insert(a.end(), b.begin(), b.end()); }
Sound onAir(const Programme& p) {
    Generator g;
    setUp(g, p, 0, p.N);
    Sound x = g.render();
    append(x, g.flush());
    return x;
}

struct Listener {
    StandIn standIn;
    KaalmReceiver rx;
    Sound sound;
    struct Step { uint64_t superframes; M2Sound playing; uint64_t full, backup, lost; size_t sound; };
    std::vector<Step> steps;      // after every superframe
    size_t fed = 0, firstSound = 0;   // samples given until now, until the first sound
    explicit Listener(const Programme& p) : standIn{&p}, rx(id16()) { rx.setBackupCodec(standIn.codec()); }
    Listener(const Listener&) = delete;
    void after() {
        append(sound, rx.takeAudio());
        if (!firstSound && !sound.empty()) firstSound = fed;
        const KaalmStatus& st = rx.status();
        const KaalmSlotStatus& s = st.slots[0];
        if (steps.empty() ? st.superframes > 0 : st.superframes != steps.back().superframes) steps.push_back({st.superframes, s.playing, s.piecesFull, s.piecesBackup, s.piecesLost, sound.size()});
    }
    void feed(const Sound& x) {
        for (size_t i = 0; i < x.size(); i += 4800) { rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i)); fed += std::min<size_t>(4800, x.size() - i); after(); }
    }
    void feed(const std::vector<std::complex<float>>& x) {
        for (size_t i = 0; i < x.size(); i += 4800) { rx.feedBaseband(x.data() + i, std::min<size_t>(4800, x.size() - i)); fed += std::min<size_t>(4800, x.size() - i); after(); }
    }
    const KaalmSlotStatus& slot() const { return rx.status().slots[0]; }
    void print(const char* what) const {
        printf("%s: %llu superframes, %llu full, %llu backup, %llu lost, %.2f pieces of sound; backup packets", what, (unsigned long long)rx.status().superframes, (unsigned long long)slot().piecesFull,
               (unsigned long long)slot().piecesBackup, (unsigned long long)slot().piecesLost, (double)sound.size() / kPk);
        for (int n : standIn.got) printf(" %d", n);
        printf("\n");
    }
};

long firstDifference(const Sound& a, const float* b, size_t n) {
    for (size_t i = 0; i < n; i++) if (i >= a.size() || a[i] != b[i]) return (long)i;
    return -1;
}

// ---- the profile, and what the player takes for granted of the decoder ----
void assumptions(const Programme& p) {
    const OfdmConfig a = ofdmConfigFor(profileWithLevel(id16(), ProtectionLevel::StrongBackup)), b = m2OfdmConfig(M2Profile{});
#define SAME(f) CHECK(a.f == b.f, "the profile's " #f " is not the signal layer's: %g, %g", (double)a.f, (double)b.f)
    SAME(fs); SAME(fftSize); SAME(numCarriers); SAME(cpLen); SAME(centerHz); SAME(bitsPerCell); SAME(shaped64); SAME(robustCells); SAME(nSymbols); SAME(pilotDx); SAME(pilotDy);
    SAME(contSpacing); SAME(pilotBoost); SAME(seed); SAME(preambleWord); SAME(coreCarriers); SAME(coreSeed); SAME(clipRatioDb); SAME(clipIterations); SAME(taperHead); SAME(taperTail);
    SAME(wolaLen); SAME(wolaHead); SAME(aceIterations); SAME(aceDb); SAME(aceCap); SAME(preambleAbsClip); SAME(outRms); SAME(maxCfoHz); SAME(rxShiftBins); SAME(preambleBoost); SAME(stripes);
#undef SAME
    // after packet n the decoder has given all sound up to 40 ms before its start, also around lost ones and when it starts late
    size_t most = 0;
    for (int from : {0, 3})
        for (int lost : {-1, 5, 6}) {
            Music4Decoder d(16);
            Sound o;
            for (int n = from; n < p.N; n++) {
                if (n == lost || (lost == 6 && n == 7)) d.lost(); else d.packet(p.full[(size_t)n].data(), p.full[(size_t)n].size());
                d.read(o);
                const size_t due = (size_t)(n - from) * kPk;
                CHECK(o.size() <= due + kPk, "sound before its packet");
                most = std::max(most, due > o.size() ? due - o.size() : 0);
            }
        }
    printf("the decoder holds back %zu frames at most\n", most / 2);
    CHECK(most / 2 <= 1920, "more than the player waits for");
}

void clean(const Programme& p) {
    Generator g;
    setUp(g, p, 0, p.N);
    std::vector<std::complex<float>> z = g.renderBaseband();
    append(z, g.flushBaseband());
    const Sound x = onAir(p);
    CHECK(x.size() == (size_t)((p.N + kLate) * kPiece) && z.size() == x.size(), "%zu samples sent", x.size());
    for (int bb = 0; bb < 2; bb++) {
        Listener l(p);
        if (bb) { l.feed(z); l.feed(std::vector<std::complex<float>>(120000)); }
        else { l.feed(x); l.feed(Sound(120000, 0.f)); }
        l.print(bb ? "G1 baseband" : "G1 real");
        const KaalmSlotStatus& s = l.slot();
        CHECK(s.piecesFull == (uint64_t)p.N && s.piecesBackup == 0 && s.piecesLost == 0, "pieces");
        const long d = firstDifference(l.sound, p.direct.data(), p.direct.size());
        CHECK(d < 0, "not the decoder's own sound from piece %.3f on", (double)d / kPk);
        CHECK(l.sound.size() == p.direct.size(), "%.3f pieces of sound", (double)l.sound.size() / kPk);
        std::vector<int> got = l.standIn.got;
        while (!got.empty() && got.back() < 0) got.pop_back();
        std::vector<int> want;
        for (int i = 0; i < p.N; i++) want.push_back(i);
        CHECK(got == want && l.standIn.bad == 0, "backup packets");
        CHECK(s.playing == M2Sound::None && std::all_of(l.steps.begin() + 7, l.steps.begin() + 18, [](const Listener::Step& t) { return t.playing == M2Sound::Full; }), "what it says is playing");
        CHECK(s.hasBackup && s.levels == 2 && s.name == "Radio M2" && s.callsign == "LY0KA" && l.rx.metadata().nowPlaying == "Every piece of it", "names: '%s' '%s' '%s'", s.name.c_str(), s.callsign.c_str(), l.rx.metadata().nowPlaying.c_str());
        CHECK(l.rx.profile().level == ProtectionLevel::StrongBackup && l.rx.audioChannels() == 2, "signal");
        const std::vector<Picture> sent = twoPictures(), pics = l.rx.pictures();
        CHECK(pics.size() == 2, "%zu pictures", pics.size());
        for (const Picture& q : pics) CHECK((q.id == 5 || q.id == 6) && q.title == sent[q.id - 5u].title && q.data == sent[q.id - 5u].data, "picture %d", q.id);
    }
}

// How well n frames of a sound from frame `at` on follow the song from its frame `song` on, in dB.
double snr(const Sound& y, long at, const Programme& p, long song, long n) {
    double e = 0, w = 0;
    for (long i = 0; i < 2 * n; i++) { const double x = p.pcm[(size_t)(2 * song + i)], d = y[(size_t)(2 * at + i)] - x; e += d * d; w += x * x; }
    return 10 * std::log10(w / (e + 1e-12));
}
// The sound from sample `at` of the song on is the backup's up to `from`, the full one's from `to` on, and a mix in between. All in stereo frames of the song.
void change(const char* what, const Sound& got, long at, const Programme& p, const Sound& full, long fullAt, long from, long to, long end) {
    const float* back = p.pcm.data();
    const auto cmp = [&](long a, long b, const float* want, long wantAt, const char* part) {
        const long n = 2 * (b - a), d = firstDifference(Sound(got.begin() + std::min<long>((long)got.size(), 2 * (a - at)), got.begin() + std::min<long>((long)got.size(), 2 * (b - at))), want + 2 * (a - wantAt), (size_t)n);
        CHECK(d < 0, "%s: not the %s sound at piece %.4f (from %.4f to %.4f)", what, part, (double)(a + d / 2) / kPiece, (double)a / kPiece, (double)b / kPiece);
    };
    cmp(at, from, back, 0, "backup");
    cmp(to, end, full.data(), fullAt, "full");
    double off = 0;
    for (long i = 2 * from; i < 2 * to; i++) {
        const float v = got.at((size_t)(i - 2 * at)), a = back[i], b = full[(size_t)(i - 2 * fullAt)];
        off = std::max(off, (double)std::max(std::min(a, b) - v, v - std::max(a, b)));
    }
    CHECK(off < 1e-5, "%s: the change is no mix of the two (%.4f)", what, off);
}

void tuneIn(const Programme& p) {
    // the stand-in is only as good as its place in time: the full sound must lie on the original too
    double best = 0;
    int lag = 99;
    for (int k = -60; k <= 60; k++) {
        double e = 0;
        for (long i = 4 * kPiece; i < 5 * kPiece; i++) e += (double)p.direct[(size_t)(2 * i)] * p.pcm[(size_t)(2 * (i + k))];
        if (e > best) { best = e; lag = k; }
    }
    CHECK(lag == 0, "the full sound is %d samples off the original", lag);
    const Sound x = onAir(p);
    for (double at : {6.05, 6.5, 6.95}) {
        Listener l(p);
        l.feed(Sound(x.begin() + (long)(at * kPiece), x.end()));
        l.feed(Sound(120000, 0.f));
        l.print("G2");
        CHECK(!l.standIn.got.empty(), "no backup");
        if (l.standIn.got.empty()) return;
        const int first = l.standIn.got[0];
        const double wait = (double)l.firstSound / kPiece - (7 - at);   // superframes since the first whole one began
        const int full = p.N - (int)l.slot().piecesFull;                // the first full piece
        printf("G2 tuned in at %.2f: sound after %.2f superframes, from piece %d, full from piece %d\n", at, wait, first, full);
        CHECK(wait <= 3.1, "the first sound came %.2f superframes after the first whole one began", wait);
        CHECK(first == 2 || first == 3, "the first piece is %d", first);
        CHECK(full <= 8 && l.slot().piecesLost == 0 && l.slot().piecesBackup == (uint64_t)(full - first), "full from piece %d", full);
        CHECK(l.sound.size() == (size_t)(p.N - first) * kPk, "%.3f pieces of sound", (double)l.sound.size() / kPk);
        if (l.sound.size() != (size_t)(p.N - first) * kPk) return;
        change("G2", l.sound, first * kPiece, p, decoded(p, full), full * kPiece, full * kPiece + 1920, full * kPiece + 3840, p.N * kPiece);
    }
}

void segments(const Programme& p) {
    const int cut[6] = {0, 1, 4, 6, 11, 14};
    for (int bb = 0; bb < 2; bb++) {
        Generator whole;
        setUp(whole, p, 0, p.N);
        Sound x, y;
        std::vector<std::complex<float>> z, w;
        if (bb) { z = whole.renderBaseband(); append(z, whole.flushBaseband()); } else { x = whole.render(); append(x, whole.flush()); }
        M2Sender::State state;
        uint64_t sent = 0;
        for (int i = 0; i < 5; i++) {
            Generator g;
            setUp(g, p, cut[i], cut[i + 1] - cut[i]);
            g.setCarouselPosition(sent);
            g.setM2State(state);
            if (bb) append(w, g.renderBaseband()); else append(y, g.render());
            sent += (uint64_t)(cut[i + 1] - cut[i]);
            state = g.m2State();
            if (i == 4) { if (bb) append(w, g.flushBaseband()); else append(y, g.flush()); }
        }
        if (!bb) { CHECK(x == y, "G3: the segments are not the long render: sample %ld", firstDifference(y, x.data(), x.size())); continue; }
        CHECK(z.size() == w.size(), "G3 baseband: %zu and %zu samples", z.size(), w.size());
        if (z.size() != w.size()) continue;
        for (int i = 1; i < 7; i++) {
            const long at = i < 6 ? cut[i] * kPiece : 0;
            std::complex<double> c = 0;
            double worst = 0, e = 0, n = 0;
            for (long k = at; k < at + kPiece; k++) { const std::complex<double> a = z[(size_t)k], b = w[(size_t)k]; c += b * std::conj(a); n += std::norm(a); e += std::norm(a - b); worst = std::max(worst, std::abs(a - b)); }
            printf("G3 baseband, superframe %ld: turned by %.5f, differs by %.1f dB, at most %.4f\n", at / kPiece, std::arg(c), 10 * std::log10(e / n + 1e-20), worst);
            CHECK(std::fabs(std::arg(c)) < 1e-3, "G3: phase step of %.4f at superframe %ld", std::arg(c), at / kPiece);
            CHECK(10 * std::log10(e / n + 1e-20) < -40, "G3: the baseband differs at superframe %ld", at / kPiece);
        }
        Listener l(p);
        l.feed(w);
        l.feed(std::vector<std::complex<float>>(120000));
        l.print("G3 baseband in segments");
        CHECK(l.sound == p.direct, "G3: the sound of the baseband in segments");
    }
}

Sound noisy(const Sound& x, double cnDb, uint64_t seed) {
    kaalmtest::Watterson w;
    kaalmtest::Rng r(seed);
    return kaalmtest::applyChannel(x, w, cnDb, 252 * 23.4375, r, 0.04);
}

void noise(const Programme& p) {
    Sound x(30000, 0.f);
    append(x, onAir(p));
    append(x, Sound(30000, 0.f));   // the receiver looks a little ahead
    for (double cn : {12.0, 20.0})
        for (uint64_t seed : {1, 2, 3}) {
            Listener l(p);
            l.feed(noisy(x, cn, seed));
            char t[40];
            snprintf(t, sizeof t, "G4 %.0f dB", cn);
            l.print(t);
            CHECK(l.slot().piecesLost == 0, "pieces lost at %.0f dB", cn);
            CHECK(l.sound.size() >= (size_t)(p.N - 1) * kPk - 2 * 1920, "%.3f pieces of sound", (double)l.sound.size() / kPk);   // the last one waits for the next superframe
            if (cn < 15) {
                CHECK(l.slot().piecesBackup == (uint64_t)p.N, "backups");
                CHECK(firstDifference(l.sound, p.pcm.data(), l.sound.size()) < 0, "not the backup's sound at piece %.3f", (double)firstDifference(l.sound, p.pcm.data(), l.sound.size()) / kPk);
            } else {
                CHECK(l.slot().piecesFull == (uint64_t)p.N, "full pieces");
                CHECK(firstDifference(l.sound, p.direct.data(), l.sound.size()) < 0, "not the full sound");
            }
        }
}

// Pieces go from full to backup and back, some of them alone among the others.
void nowAndThen(const Programme& p) {
    Sound x(30000, 0.f);
    append(x, onAir(p));
    append(x, Sound(30000, 0.f));
    int changes = 0;
    for (uint64_t seed : {1, 2, 3, 4}) {
        Listener l(p);
        l.feed(noisy(x, 15.2, seed));
        l.print("G4 15.2 dB");
        CHECK(l.slot().piecesLost == 0 && l.slot().piecesFull + l.slot().piecesBackup == (uint64_t)p.N && l.sound.size() >= (size_t)(p.N - 1) * kPk - 2 * 1920, "pieces");
        std::vector<bool> isFull;
        uint64_t f = 0, b = 0;
        for (const auto& s : l.steps) { if (s.full > f) isFull.push_back(true); else if (s.backup > b) isFull.push_back(false); f = s.full; b = s.backup; }
        if (isFull.size() != (size_t)p.N) { CHECK(false, "%zu pieces seen", isFull.size()); continue; }
        Sound full;
        Music4Decoder d(16);
        int first = -1;
        for (int n = 0; n < p.N; n++) {
            if (n) changes += isFull[(size_t)n] != isFull[(size_t)n - 1];
            if (isFull[(size_t)n]) { if (first < 0) first = n; d.packet(p.full[(size_t)n].data(), p.full[(size_t)n].size()); } else if (first >= 0) d.lost();
        }
        d.finish();
        d.read(full);
        if (first > 0) full.insert(full.begin(), (size_t)first * kPk, 0.f);
        full.resize((size_t)p.N * kPk, 0.f);
        for (long i = 0; i < (long)l.sound.size() / 2; i++) {
            const long n = i / kPiece, t = i % kPiece;
            const bool now = isFull[(size_t)n], in = n && isFull[(size_t)n - 1], out = n + 1 < p.N && isFull[(size_t)n + 1];
            const bool mix = now && ((!in && t < 3840) || (!out && t >= kPiece - 3840));
            const float v = l.sound[(size_t)(2 * i)], a = p.pcm[(size_t)(2 * i)], c = full[(size_t)(2 * i)];
            const bool ok = mix ? v > std::min(a, c) - 1e-5f && v < std::max(a, c) + 1e-5f : v == (now ? c : a);
            CHECK(ok, "the sound at piece %.4f (%s)", (double)i / kPiece, now ? "full" : "backup");
            if (!ok) break;
        }
    }
    CHECK(changes >= 4, "only %d changes: not the place to look", changes);
}

void cpu(const Programme& p) {
    for (int m2 = 0; m2 < 2; m2++) {
        Sound x;
        if (m2) x = onAir(p);
        else {
            SlotInput in = input(p, 0, p.N);
            in.backup.clear();
            Generator g;
            g.setProfile(id16(), ProtectionLevel::Strong);
            g.setSlot(0, in);
            x = g.render();
        }
        x.insert(x.begin(), 30000, 0.f);
        append(x, Sound(30000, 0.f));
        for (double cn : {25.0, 12.0}) {
            const Sound y = noisy(x, cn, 5);
            double best = 1e9;
            for (int t = 0; t < 3; t++) {
                Listener l(p);
                const std::clock_t c0 = std::clock();
                l.feed(y);
                best = std::min(best, (double)(std::clock() - c0) / CLOCKS_PER_SEC);
            }
            printf("G7 %s, %.0f dB: %.2f %% of a core\n", m2 ? "with backup" : "16 kbit/s strong", cn, 100 * best / ((double)y.size() / 48000));
        }
    }
}

void gap(const Programme& p) {
    const int c = 8;   // superframes 8, 9 and 10 are gone
    for (int how = 0; how < 4; how++) {
        const char* names[4] = {"silence", "noise", "cut out of the recording", "cut out, and 10000 samples more"};
        Sound x = onAir(p);
        x.insert(x.begin(), 30000, 0.f);
        const auto a = x.begin() + 30000 + c * kPiece;
        if (how < 2) std::fill(a, a + 3 * kPiece, 0.f);
        else x.erase(a, a + 3 * kPiece + (how == 3 ? 10000 : 0));
        append(x, Sound(120000, 0.f));
        if (how == 1) x = noisy(x, 25, 9);
        Listener l(p);
        l.feed(x);
        l.print(names[how]);
        // a piece needs 5 of its 6 superframes for the full sound and its last one for the backup. In the last case one more is cut, and finding the new place takes two.
        const int back = how == 3 ? c + 6 : c + 3;                          // the first superframe that comes again
        const int lostFrom = c - 4, backupFrom = back - kLate, fullFrom = back - 1;
        const KaalmSlotStatus& s = l.slot();
        CHECK(s.piecesLost == (uint64_t)(backupFrom - lostFrom) && s.piecesBackup == (uint64_t)(fullFrom - backupFrom) && s.piecesFull == (uint64_t)(p.N - fullFrom + lostFrom), "%s: the counts", names[how]);
        CHECK(l.sound.size() == (size_t)p.N * kPk, "%s: %.4f pieces of sound", names[how], (double)l.sound.size() / kPk);
        if (l.sound.size() != (size_t)p.N * kPk) continue;
        Music4Decoder d(16);
        for (int n = 0; n < p.N; n++) if (n < lostFrom || n >= fullFrom) d.packet(p.full[(size_t)n].data(), p.full[(size_t)n].size()); else d.lost();
        d.finish();
        Sound full;
        d.read(full);
        const long first = firstDifference(l.sound, full.data(), full.size());
        CHECK(first < 0 || first / 2 > backupFrom * kPiece - 3840, "%s: not the full sound at piece %.4f", names[how], (double)first / kPk);
        const long from = backupFrom * kPiece;
        change(names[how], Sound(l.sound.begin() + 2 * from, l.sound.end()), from, p, full, 0, fullFrom * kPiece + 1920, fullFrom * kPiece + 3840, p.N * kPiece);
        // after a gap the decoder makes up its noise anew, so the samples differ, but not how well they follow the original
        const long again = fullFrom * kPiece + 1920, n = p.N * kPiece - again;
        const double after = snr(full, again, p, again, n), whole = snr(p.direct, again, p, again, n);
        CHECK(after > whole - 0.5, "%s: the full sound follows the original by %.1f dB, %.1f dB without a gap", names[how], after, whole);
    }
}

void restart(const Programme& p) {
    // without a pause, and after one longer than the receiver follows
    for (long pause : {0L, 12 * kPiece + 777}) {
        Sound x = onAir(p);
        append(x, Sound((size_t)pause, 0.f));
        append(x, onAir(p));
        append(x, Sound(120000, 0.f));
        Listener l(p);
        l.feed(x);
        l.print(pause ? "another programme after a pause" : "another programme at once");
        CHECK(l.slot().piecesFull == (uint64_t)(2 * p.N) && l.slot().piecesBackup == 0 && l.slot().piecesLost == 0, "pieces of two programmes");
        Sound want = p.direct;
        append(want, p.direct);
        CHECK(l.sound == want, "the sound of two programmes: %.3f pieces, differs at %.3f", (double)l.sound.size() / kPk, (double)firstDifference(l.sound, want.data(), want.size()) / kPk);
        CHECK(l.slot().playing == M2Sound::None, "still playing after the end");
    }
}

// The protection level changes in the middle, as the sender's setting does: with the backup, without, with it.
void levels(const Programme& p) {
    Sound x;
    for (int k = 0; k < 3; k++) {
        Generator g;
        if (k == 1) {
            SlotInput in = input(p, 0, p.N);
            in.backup.clear();
            g.setProfile(id16(), ProtectionLevel::Strong);
            g.setSlot(0, in);
            append(x, g.render());
        } else append(x, onAir(p));
    }
    append(x, Sound(120000, 0.f));
    Listener l(p);
    l.feed(x);
    l.print("with, without and with a backup");
    const double n = (double)l.sound.size() / kPk;
    CHECK(n > 3 * p.N - 4 && n <= 3 * p.N + 2, "%.2f pieces of sound", n);
    CHECK(std::equal(p.direct.begin(), p.direct.end(), l.sound.begin()), "the sound before the change");
    const long last = 5 * kPiece, from = p.N * kPiece - last;
    const double db = snr(l.sound, (long)l.sound.size() / 2 - last, p, from, last), whole = snr(p.direct, from, p, from, last);
    CHECK(db > whole - 0.5, "the sound after the changes follows the original by %.1f dB, %.1f dB without them", db, whole);
    CHECK(l.slot().hasBackup && l.standIn.bad == 0, "signal");
}
}  // namespace

int main(int argc, char** argv) {
    if (!kHasMusic4) { printf("OK (no music version 4 in this library)\n"); return 0; }
    const std::string only = argc > 1 ? argv[1] : "";
    const auto run = [&](const char* name) { return only.empty() || only == name; };
    const Programme p = makeProgramme(14);
    CHECK(p.direct.size() == (size_t)p.N * kPk, "%zu samples", p.direct.size());
    if (run("assumptions")) assumptions(p);
    if (run("G1")) clean(p);
    if (run("G2")) tuneIn(p);
    if (run("G3")) segments(p);
    if (run("G4")) { noise(p); nowAndThen(p); }
    if (only == "G7") cpu(p);
    if (run("G5")) gap(p);
    if (run("restart")) { restart(p); levels(p); }
    if (g_fail) { printf("FAILED (%d)\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
