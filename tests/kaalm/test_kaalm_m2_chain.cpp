// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M2 from the Generator to the sound of the KaalmReceiver (docs/KAALM-M2.md). The backup audio is a stand-in: its packets are numbered and its decoder gives
// the original sound of their time, 40 ms late, so every sample says where it comes from.
//  G1 clean: every packet, picture and text, in order, as real sound and as baseband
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
    explicit Listener(const Programme& p) : standIn{&p}, rx(id16()) { rx.setBackupCodec(standIn.codec()); }
    Listener(const Listener&) = delete;
    void after() {
        append(sound, rx.takeAudio());
        const KaalmStatus& st = rx.status();
        const KaalmSlotStatus& s = st.slots[0];
        if (steps.empty() ? st.superframes > 0 : st.superframes != steps.back().superframes) steps.push_back({st.superframes, s.playing, s.piecesFull, s.piecesBackup, s.piecesLost, sound.size()});
    }
    void feed(const Sound& x) {
        for (size_t i = 0; i < x.size(); i += 4800) { rx.feed(x.data() + i, std::min<size_t>(4800, x.size() - i)); after(); }
    }
    void feed(const std::vector<std::complex<float>>& x) {
        for (size_t i = 0; i < x.size(); i += 4800) { rx.feedBaseband(x.data() + i, std::min<size_t>(4800, x.size() - i)); after(); }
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
        CHECK(s.hasBackup && s.levels == 2 && s.name == "Radio M2" && s.callsign == "LY0KA" && l.rx.metadata().nowPlaying == "Every piece of it", "names: '%s' '%s' '%s'", s.name.c_str(), s.callsign.c_str(), l.rx.metadata().nowPlaying.c_str());
        CHECK(l.rx.profile().level == ProtectionLevel::StrongBackup && l.rx.audioChannels() == 2, "signal");
        const std::vector<Picture> sent = twoPictures(), pics = l.rx.pictures();
        CHECK(pics.size() == 2, "%zu pictures", pics.size());
        for (const Picture& q : pics) CHECK((q.id == 5 || q.id == 6) && q.title == sent[q.id - 5u].title && q.data == sent[q.id - 5u].data, "picture %d", q.id);
    }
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
    if (g_fail) { printf("FAILED (%d)\n", g_fail); return 1; }
    printf("OK\n");
    return 0;
}
