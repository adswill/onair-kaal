// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// KAAL-M2 at every bitrate and level it exists for (m2Profiles, docs/KAALM-M2.md), from the Generator to the sound of a KaalmReceiver that is told the bitrate only.
//  plan     the carriers of every signal are the fewest that carry its bytes
//  clean    every packet, picture and text, as real sound and as baseband; the end of the broadcast
//  search   found in noise with a carrier offset, and no other signal of the bitrate is taken for it
//  join     tuned in somewhere: the backup first, then the full sound
//  lost     one superframe gone: the backup of one piece, no full one
//  noise    between the two needs only the backup plays, above both the full sound
//  change   one signal right after another
//  (a name of these as argument runs that one only)
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include "music4_signal.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace dect2::kaalm;
using Bytes = std::vector<uint8_t>;
using Sound = std::vector<float>;
using Baseband = std::vector<std::complex<float>>;
static int g_fail = 0;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); g_fail++; } } while (0)

namespace {
constexpr int N = 14;                            // pieces of the programme
constexpr long kPiece = (long)kMusic4Frames;     // samples of a superframe, stereo frames of a piece
constexpr size_t kPk = 2 * kMusic4Frames;
constexpr int kLate = 5;                         // superframes a piece ends after it began

ProfileId idOf(const M2Profile& m) { return widthProfileId(1, shareRateIndex(m.kbps), SignalVariant::Strong); }
template <class T> void append(std::vector<T>& a, const std::vector<T>& b) { a.insert(a.end(), b.begin(), b.end()); }

struct Programme {
    Sound pcm;
    std::vector<Bytes> full, backup;
    Sound direct(int from) const {               // by a receiver whose first full packet is this one
        Music4Decoder d((int)(full[0].size() / 170));
        for (size_t i = (size_t)from; i < full.size(); i++) d.packet(full[i].data(), full[i].size());
        d.finish();
        Sound o;
        d.read(o);
        return o;
    }
};
const Programme& programme(int kbps) {
    static std::map<int, Programme> all;
    Programme& p = all[kbps];
    if (!p.full.empty()) return p;
    p.pcm = kaalmtest::music(N * 1.36);
    p.pcm.resize(N * kPk);
    p.full = kaalmtest::packets(kbps, p.pcm);
    p.full.resize(N);
    for (int i = 0; i < N; i++) {
        Bytes b(kM2BackupAudioBytes);
        uint32_t x = 0x12345u + (uint32_t)i * 2654435761u;
        for (auto& v : b) { x = x * 1664525u + 1013904223u; v = (uint8_t)(x >> 24); }
        b[0] = 0xB2; b[1] = (uint8_t)i;
        p.backup.push_back(b);
    }
    return p;
}
std::vector<Picture> twoPictures() {
    std::vector<Picture> v(2);
    for (int k = 0; k < 2; k++) {
        v[(size_t)k].id = (uint16_t)(5 + k);
        v[(size_t)k].title = k ? "Second" : "Cover";
        for (int i = 0; i < 500 + 300 * k; i++) v[(size_t)k].data.push_back((uint8_t)(i * 7 + k * 31 + i / 256));
    }
    return v;
}
void setUp(Generator& g, const M2Profile& m) {
    const Programme& p = programme(m.kbps);
    g.setProfile(idOf(m), m.level);
    SlotInput in;
    in.name = "Radio M2";
    in.callsign = "LY0KA";
    in.pcm.assign(N * kPk, 0.f);
    for (int i = 0; i < N; i++) { append(in.music4, p.full[(size_t)i]); append(in.backup, p.backup[(size_t)i]); }
    g.setSlot(0, in);
    StationMetadata md;
    md.nowPlaying = "Every piece of it";
    g.setMetadata(md);
    g.setPictures(twoPictures());
}
Sound onAir(const M2Profile& m) {
    Generator g;
    setUp(g, m);
    Sound x = g.render();
    append(x, g.flush());
    return x;
}
Sound noisy(const M2Profile& m, const Sound& x, double cnDb, uint64_t seed, double cfoHz = 0) {
    kaalmtest::Watterson w;
    w.cfoHz = cfoHz;
    kaalmtest::Rng r(seed);
    return kaalmtest::applyChannel(x, w, cnDb, m.numCarriers * 23.4375, r, 0.04);
}

// Its backup decoder gives the original sound of a packet's time, 40 ms late, so every sample says where it comes from.
struct Listener {
    const Programme& p;
    std::vector<int> got;        // numbers of the backup packets, -1 for none
    int bad = 0;
    KaalmReceiver rx;
    Sound sound;
    std::vector<ProtectionLevel> seen;   // the signals it took the superframes for, changes only
    uint64_t superframes = 0;
    explicit Listener(const M2Profile& m) : p(programme(m.kbps)), rx(idOf(m)) {
        M2BackupCodec c;
        c.decoder = [this]() -> M2BackupCodec::Decode {
            return [this, held = Sound()](const uint8_t* b, Sound& out) mutable {
                append(out, held);
                held.clear();
                got.push_back(b ? b[1] : -1);
                if (!b) { out.insert(out.end(), kPk, 0.f); return; }
                if (b[1] >= N || std::memcmp(b, p.backup[b[1]].data(), kM2BackupAudioBytes)) { bad++; return; }
                const float* x = &p.pcm[b[1] * kPk];
                out.insert(out.end(), x, x + kPk - 2 * 1920);
                held.assign(x + kPk - 2 * 1920, x + kPk);
            };
        };
        rx.setBackupCodec(c);
    }
    Listener(const Listener&) = delete;
    template <class T> void feed(const std::vector<T>& x) {
        for (size_t i = 0; i < x.size(); i += 4800) {
            const size_t n = std::min<size_t>(4800, x.size() - i);
            if constexpr (std::is_same_v<T, float>) rx.feed(&x[i], n); else rx.feedBaseband(&x[i], n);
            append(sound, rx.takeAudio());
            if (rx.status().superframes == superframes) continue;
            superframes = rx.status().superframes;
            if (seen.empty() || seen.back() != rx.profile().level) seen.push_back(rx.profile().level);
        }
    }
    const KaalmSlotStatus& slot() const { return rx.status().slots[0]; }
    bool counts(int full, int backup, int lost) const { return slot().piecesFull == (uint64_t)full && slot().piecesBackup == (uint64_t)backup && slot().piecesLost == (uint64_t)lost; }
    void print(const char* what, const M2Profile& m) const {
        printf("%s, %s: %llu superframes, %llu full, %llu backup, %llu lost, %.2f pieces of sound\n", what, m.name, (unsigned long long)rx.status().superframes, (unsigned long long)slot().piecesFull,
               (unsigned long long)slot().piecesBackup, (unsigned long long)slot().piecesLost, (double)sound.size() / kPk);
    }
};
// The part of got from stereo frame a to b, which begins with frame `at` of the song, is that of want, which begins with frame wantAt.
bool same(const Sound& got, long at, const Sound& want, long wantAt, long a, long b) {
    if (2 * (b - at) > (long)got.size() || 2 * (b - wantAt) > (long)want.size()) return false;
    return std::equal(got.begin() + 2 * (a - at), got.begin() + 2 * (b - at), want.begin() + 2 * (a - wantAt));
}

void plan(const M2Profile& m) {
    const size_t backupBits = 8 * kM2BackupBytes;
    const int z = (int)((backupBits + (size_t)m.backup.kb - 1) / (size_t)m.backup.kb);   // of its one code block
    CHECK(m.backupCells == 24 * z / (2 * m.backup.axisBits), "%s: %d backup cells, one code block of %d bytes takes %d", m.name, m.backupCells, (int)kM2BackupBytes, 24 * z / (2 * m.backup.axisBits));
    int fewest = 0;
    for (int k = 177; !fewest && k < 1000; k++) {
        M2Profile q = m;
        q.numCarriers = k;
        OfdmConfig c = m2OfdmConfig(q);
        const size_t cells = OfdmLayout::countDataCells(c);
        if (cells <= (size_t)m.backupCells) continue;
        BroadcastProfile part = m2BroadcastProfile(q);
        if (levelPlans(part, cells - (size_t)m.backupCells)[0].infoBytes < m.fullUsedBytes() + 2) continue;   // and the checksum
        try { OfdmLayout l(c); fewest = k; } catch (const std::invalid_argument&) {}   // the backup cells do not come out even
    }
    const M2Format f(m);
    const LevelPlan &a = f.full().levels()[0], &b = f.backup().levels()[0];
    printf("plan, %s: %d carriers, %.2f kHz; full %d x Z %d, %zu of %zu bytes; backup %d x Z %d, %zu bytes in %zu cells\n", m.name, m.numCarriers, f.layout().bandwidthHz() / 1e3, a.codewords, a.Z,
           m.fullUsedBytes(), f.fullBytes(), b.codewords, b.Z, f.backupBytes(), f.backup().cells());
    CHECK(fewest == m.numCarriers, "%s: %d carriers are enough", m.name, fewest);
    CHECK(m.audioBytes() == music4PacketBytes(m.kbps) && m.pictureRecords() == m2BroadcastProfile(m).pictureRecordsPerSlot() && f.backupBytes() == kM2BackupBytes, "%s: the bytes", m.name);
    // every carrier and symbol has its share of the backup, and the frame bits are the layout's
    std::vector<int> sym(29, 0);
    size_t bits = 0;
    for (size_t j = 0; j < f.layout().dataCellsPerFrame(); j++) { bits += (size_t)f.layout().cellBits(j); sym[f.layout().cells()[j].sym] += f.layout().isRobust(j); }
    const auto [lo, hi] = std::minmax_element(sym.begin(), sym.end());
    CHECK(*hi - *lo <= 1 && bits == f.layout().bitsPerFrame(), "%s: %d to %d backup cells in a symbol, %zu bits", m.name, *lo, *hi, bits);
    for (const M2Profile& o : m2Profiles()) if (&o != &m) CHECK(o.seed() != m.seed(), "%s and %s have one seed", m.name, o.name);
    // the profile a receiver gets by its id and level is this signal
    const BroadcastProfile p = profileWithLevel(idOf(m), m.level);
    const OfdmConfig x = ofdmConfigFor(p), y = m2OfdmConfig(m);
    CHECK(x.numCarriers == y.numCarriers && x.seed == y.seed && x.robustCells == y.robustCells && x.robustBits == y.robustBits && x.bitsPerCell == y.bitsPerCell && x.shaped64 == y.shaped64 && x.pilotDx == y.pilotDx
          && x.coreSeed == y.coreSeed && x.preambleWord == y.preambleWord && x.centerHz == y.centerHz && x.fs == y.fs && x.clipRatioDb == y.clipRatioDb, "%s: two descriptions of the signal", m.name);
    int listed = 0;
    for (const LevelInfo& i : backupLevels(idOf(m))) listed += i.level == m.level && i.widthHz == p.widthHz();
    CHECK(listed == 1, "%s is not in backupLevels", m.name);
}

void clean(const M2Profile& m) {
    const Programme& p = programme(m.kbps);
    Generator g;
    setUp(g, m);
    Baseband z = g.renderBaseband();
    append(z, g.flushBaseband());
    const Sound x = onAir(m);
    CHECK(x.size() == (size_t)((N + kLate) * kPiece) && z.size() == x.size(), "%s: %zu samples sent", m.name, x.size());
    for (int bb = 0; bb < 2; bb++) {
        Listener l(m);
        if (bb) { l.feed(z); l.feed(Baseband(120000)); } else { l.feed(x); l.feed(Sound(120000, 0.f)); }
        l.print(bb ? "clean baseband" : "clean", m);
        CHECK(l.counts(N, 0, 0) && l.bad == 0 && l.slot().playing == M2Sound::None, "%s: pieces", m.name);
        CHECK(l.sound == p.direct(0), "%s: not the decoder's own sound", m.name);
        CHECK(l.rx.profile().level == m.level && l.seen.size() == 1, "%s: taken for another signal", m.name);
        CHECK(l.slot().name == "Radio M2" && l.slot().callsign == "LY0KA" && l.rx.metadata().nowPlaying == "Every piece of it" && l.slot().hasBackup && l.slot().levels == 2, "%s: names", m.name);
        const std::vector<Picture> sent = twoPictures(), pics = l.rx.pictures();
        CHECK(pics.size() == 2, "%s: %zu pictures", m.name, pics.size());
        for (const Picture& q : pics) CHECK((q.id == 5 || q.id == 6) && q.data == sent[q.id - 5u].data, "%s: picture %d", m.name, q.id);
    }
}

Sound padded(const Sound& x) {
    Sound y(30000, 0.f);
    append(y, x);
    append(y, Sound(30000, 0.f));
    return y;
}

void search(const M2Profile& m) {
    const Sound x = padded(onAir(m));
    for (double cfo : {-900.0, 37.0, 1200.0}) {
        if (cfo < -200 && m.firstCarrier * 23.4375 + cfo < 0) cfo = -200;   // it would leave the sound band
        Listener l(m);
        l.feed(noisy(m, x, m.backupNeedDb + 4, 7, cfo));
        l.print("search", m);
        CHECK(l.seen.size() == 1 && l.seen[0] == m.level, "%s at %.0f Hz: taken for level %d", m.name, cfo, l.seen.empty() ? -1 : (int)l.seen[0]);
        CHECK(l.slot().piecesLost == 0 && l.slot().piecesFull + l.slot().piecesBackup == (uint64_t)N && l.bad == 0, "%s at %.0f Hz: pieces", m.name, cfo);
    }
}

void join(const M2Profile& m) {
    const Programme& p = programme(m.kbps);
    const Sound x = onAir(m);
    for (double at : {6.05, 6.5}) {
        Listener l(m);
        l.feed(Sound(x.begin() + (long)(at * kPiece), x.end()));
        l.feed(Sound(120000, 0.f));
        l.print("join", m);
        const int first = l.got.empty() ? -1 : l.got[0], full = N - (int)l.slot().piecesFull;
        CHECK((first == 2 || first == 3) && l.slot().piecesLost == 0 && l.slot().piecesBackup == (uint64_t)(full - first) && full > first && full <= 8, "%s: from piece %d, full from %d", m.name, first, full);
        CHECK(l.sound.size() == (size_t)(N - first) * kPk, "%s: %.3f pieces of sound", m.name, (double)l.sound.size() / kPk);
        if (first < 0) continue;
        CHECK(same(l.sound, first * kPiece, p.pcm, 0, first * kPiece, full * kPiece + 1920), "%s: not the backup's sound", m.name);
        CHECK(same(l.sound, first * kPiece, p.direct(full), full * kPiece, full * kPiece + 3840, N * kPiece), "%s: not the full sound", m.name);
    }
}

void lost(const M2Profile& m) {
    const Programme& p = programme(m.kbps);
    for (bool silent : {true, false}) {
        Sound x = onAir(m);
        std::fill_n(x.begin() + 8 * kPiece, kPiece, 0.f);
        Listener l(m);
        x = padded(x);
        l.feed(silent ? x : noisy(m, x, m.fullNeedDb + 8, 3));
        l.feed(Sound(120000, 0.f));   // until its last piece has been played
        l.print("lost", m);
        CHECK(l.counts(N, 0, 0), "%s: one superframe cost a full piece", m.name);
        const int none = (int)std::count(l.got.begin(), l.got.begin() + std::min<long>((long)l.got.size(), N), -1);
        CHECK(none == 1 && l.got[8 - kLate] == -1 && l.bad == 0, "%s: %d backups lost", m.name, none);
        const Sound want = p.direct(0);
        CHECK(l.sound == want, "%s: not the full sound", m.name);
    }
}

void noise(const M2Profile& m) {
    const Programme& p = programme(m.kbps);
    const Sound x = padded(onAir(m));
    for (int above = 0; above < 2; above++) {
        Listener l(m);
        l.feed(noisy(m, x, above ? m.fullNeedDb + 3 : m.backupNeedDb + 2, 11));
        l.print(above ? "noise, above both needs" : "noise, between the needs", m);
        CHECK(above ? l.counts(N, 0, 0) : l.counts(0, N, 0), "%s: pieces", m.name);
        const Sound want = above ? p.direct(0) : p.pcm;
        CHECK(l.sound.size() >= (size_t)(N - 1) * kPk - 2 * 1920 && std::equal(l.sound.begin(), l.sound.end(), want.begin()), "%s: not the sound", m.name);
    }
}

// Each signal of a bitrate after each other one, without a pause.
void change(const M2Profile& m) {
    for (const M2Profile& o : m2Profiles()) {
        if (&o == &m || o.kbps != m.kbps) continue;
        Sound x = onAir(m);
        append(x, onAir(o));
        Listener l(m);
        l.feed(x);
        l.feed(Sound(120000, 0.f));
        l.print("change", o);
        CHECK(l.seen == (std::vector<ProtectionLevel>{m.level, o.level}) && l.bad == 0, "%s, then %s: %zu signals", m.name, o.name, l.seen.size());
        CHECK(l.slot().piecesFull >= (uint64_t)(2 * N - 4) && l.slot().piecesLost == 0, "%s, then %s: pieces", m.name, o.name);
    }
}
}  // namespace

int main(int ac, char** av) {
    const std::string only = ac > 1 ? av[1] : "";
    const struct { const char* name; void (*run)(const M2Profile&); } all[] = {{"plan", plan}, {"clean", clean}, {"search", search}, {"join", join}, {"lost", lost}, {"noise", noise}, {"change", change}};
    CHECK(m2Profiles().size() == 4, "%zu signals", m2Profiles().size());
    for (const auto& t : all) if (only.empty() || only == t.name) for (const M2Profile& m : m2Profiles()) t.run(m);
    printf(g_fail ? "FAILED (%d)\n" : "ok\n", g_fail);
    return g_fail ? 1 : 0;
}
