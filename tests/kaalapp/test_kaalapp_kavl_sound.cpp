// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL's sound against the KAVA codec itself. The same music goes (1) straight through the KAVA 16 kbit/s encoder and decoder and (2) through
// KAVL: the encoder fed in the sizes the live feed uses, the pre-encoded file, and the whole chain (ffmpeg clip -> KavlTx -> IQ -> KavlRx -> the
// sound pulled as the app pulls it). What KAVL plays must be what the codec makes: the same samples, no gaps. Part "chain" needs ffmpeg with
// libsvtav1 (it skips and passes without), and runs on the clock (about 30 s).
#include "kava.h"
#include "kava_sound.h"
#include "kavl/kavl_phy.h"
#include "kavl_rx.h"
#include "kavl_tx.h"
#include "process.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

static const int kKbit = 16;

// 48 kHz stereo music-like sound (whole numbers, so the same on every computer): three triangle waves, a beat, noise and a slow upper tone
static std::vector<float> music(size_t frames) {
    std::vector<float> pcm(2 * frames);
    uint32_t r = 1;
    const auto tri = [](size_t i, int period) { const int x = (int)(i % (size_t)period); return (x < period / 2 ? x : period - x) * 16384 / period - 4096; };
    for (size_t i = 0; i < frames; i++) {
        r = r * 1664525u + 1013904223u;
        const int noise = (int)(r >> 21) - 1024, beat = i % 24000 < 6000 ? noise * 4 : noise / 8;
        const int hi = (int)(3000.0 * std::sin(2 * M_PI * (3000.0 + 2000.0 * std::sin(2 * M_PI * i / 96000.0)) * i / 48000.0));
        pcm[2 * i] = (float)(tri(i, 220) + tri(i, 146) / 2 + beat + hi) / 32768.f;
        pcm[2 * i + 1] = (float)(tri(i, 220) / 2 + tri(i, 92) + beat - hi) / 32768.f;
    }
    return pcm;
}

// the codec alone: the whole sound in, every packet decoded in turn
static std::vector<float> direct(const std::vector<float>& pcm, std::vector<kavl::av::Packet>* packets = nullptr) {
    kava_music4_encoder* e = kava_music4_encoder_create(kKbit);
    kava_music4_decoder* d = kava_music4_decoder_create(kKbit);
    kava_music4_encoder_push(e, pcm.data(), pcm.size() / 2);
    kava_music4_encoder_finish(e);
    std::vector<float> out;
    std::vector<uint8_t> pk(KAVA_MUSIC4_MAX_PACKET_BYTES);
    std::vector<float> blk(2 * KAVA_MUSIC4_PACKET_FRAMES);
    size_t len = 0, n;
    const auto drain = [&] { while ((n = kava_music4_decoder_read(d, blk.data(), KAVA_MUSIC4_PACKET_FRAMES)) > 0) out.insert(out.end(), blk.begin(), blk.begin() + (long)(2 * n)); };
    long long count = 0;
    while (kava_music4_encoder_pull(e, pk.data(), pk.size(), &len) == 1) {
        kava_music4_decode(d, pk.data(), len);
        drain();
        if (packets) { kavl::av::Packet p; p.type = kavl::av::kAudio; p.ptsMs = (uint32_t)std::llround((double)count * kavasound::kPacketMs); p.data.assign(pk.begin(), pk.begin() + (long)len); packets->push_back(p); }
        count++;
    }
    kava_music4_decoder_finish(d);
    drain();
    kava_music4_encoder_destroy(e);
    kava_music4_decoder_destroy(d);
    return out;
}

// KAVL's decoder wrapper over the packets: what the player gets
static std::vector<float> viaWrapper(const std::vector<kavl::av::Packet>& pk) {
    kavasound::Decoder d(kKbit);
    std::vector<float> out;
    for (const auto& p : pk) for (auto& c : d.decode(p)) out.insert(out.end(), c.pcm.begin(), c.pcm.end());
    return out;
}

struct Diff { size_t frames = 0, same = 0; double maxAbs = 0, snrDb = 0; long offset = 0; bool found = false; };

// a (what KAVL played) against b (the codec's own): a is found inside b by its samples, then compared sample by sample
static Diff compare(const std::vector<float>& a, const std::vector<float>& b) {
    Diff r;
    if (a.size() < 20000 || b.size() < 20000) return r;
    const size_t k = a.size() / 2 / 2 * 2;   // a sample pair from the middle of a
    for (size_t j = 0; j + 16 <= b.size() && !r.found; j += 2) {
        if (b[j] == a[k] && b[j + 1] == a[k + 1] && !std::memcmp(&b[j], &a[k], 16)) { r.offset = (long)j - (long)k; r.found = true; }
    }
    if (!r.found) return r;
    double es = 0, en = 0;
    for (size_t i = 0; i < a.size(); i++) {
        const long j = (long)i + r.offset;
        if (j < 0 || j >= (long)b.size()) continue;
        const double df = (double)a[i] - b[(size_t)j];
        r.frames++;
        if (df == 0) r.same++;
        r.maxAbs = std::max(r.maxAbs, std::fabs(df));
        es += (double)b[(size_t)j] * b[(size_t)j];
        en += df * df;
    }
    r.snrDb = en > 0 ? 10 * std::log10(es / en) : 200.0;
    return r;
}

// the codec's output against the music that went in: the best of the lags around the codec's delay
static double codecSnr(const std::vector<float>& in, const std::vector<float>& out, long& bestLag) {
    double best = -1e9;
    const long d0 = (long)kava_music4_delay_frames(kKbit);
    for (long lag = std::max(0L, d0 - 6000); lag <= d0 + 6000; lag += 1) {
        double es = 0, en = 0;
        for (size_t i = 20000; i < 20000 + 40000 && i + (size_t)lag < out.size() / 2; i++) {
            const double x = in[2 * i], y = out[2 * (i + (size_t)lag)];
            es += x * x;
            en += (x - y) * (x - y);
        }
        const double s = en > 0 ? 10 * std::log10(es / en) : 200.0;
        if (s > best) { best = s; bestLag = lag; }
    }
    return best;
}

static bool haveEncoders() {
    const std::string ff = findTool("ffmpeg");
    if (ff.empty()) return false;
    FILE* p = processOpen(shellQuote(ff) + " -hide_banner -encoders 2>&1");
    if (!p) return false;
    std::string all;
    char b[512];
    while (std::fgets(b, sizeof(b), p)) all += b;
    processClose(p);
    return all.find("libsvtav1") != std::string::npos;
}

int main() {
    if (!kavasound::available()) { std::printf("SKIP: this build has no KAVA music version 4\n"); return 0; }
    int bad = 0;
    const size_t frames = 12 * KAVA_MUSIC4_PACKET_FRAMES;   // 12 packets, 16 s
    const std::vector<float> in = music(frames);
    std::vector<kavl::av::Packet> packets;
    const std::vector<float> ref = direct(in, &packets);
    long lag = 0;
    const double snrIn = codecSnr(in, ref, lag);
    std::printf("codec alone: %zu packets, %zu frames out, SNR against the music %.1f dB at a delay of %ld frames\n", packets.size(), ref.size() / 2, snrIn, lag);

    // 1. the packets and the decoder wrapper
    {
        const std::vector<float> w = viaWrapper(packets);
        const Diff d = compare(w, ref);
        std::printf("decoder wrapper: %zu frames, %zu values the same as the codec's, max difference %g\n", w.size() / 2, d.same, d.maxAbs);
        if (!d.found || d.same != d.frames || d.frames / 2 + 2 * 65280 < ref.size() / 2) { std::printf("FAIL: the decoder wrapper does not play what the codec makes\n"); bad++; }
    }
    // 2. the encoder wrapper fed as the live feed feeds it (a pipe read of 16 KiB: 2048 frames, then ragged pieces), and as a file
    for (const size_t chunk : {(size_t)2048, (size_t)777, (size_t)65279, (size_t)48000}) {
        kavasound::Encoder e(kKbit);
        std::vector<kavl::av::Packet> got;
        for (size_t at = 0; at < frames; at += chunk) {
            e.push(in.data() + 2 * at, std::min(chunk, frames - at));
            for (auto& p : e.take()) got.push_back(std::move(p));
        }
        e.finish();
        for (auto& p : e.take()) got.push_back(std::move(p));
        size_t sameBytes = 0;
        for (size_t i = 0; i < got.size() && i < packets.size(); i++) sameBytes += got[i].data == packets[i].data;
        std::printf("encoder fed %zu frames at a time: %zu packets (codec %zu), %zu identical\n", chunk, got.size(), packets.size(), sameBytes);
        if (got.size() != packets.size() || sameBytes != got.size()) { std::printf("FAIL: the chunk size changes the packets\n"); bad++; }
    }
    // 3. the words for the sound codec: the default profile is KAVA 16, the first six profiles are Opus
    {
        const std::string a = kavl::soundName(kavl::videoProfile(7)), b = kavl::soundName(kavl::videoProfile(0));
        std::printf("sound of profile 7: %s; of profile 0: %s\n", a.c_str(), b.c_str());
        if (a != "KAVA 16 kbit/s stereo" || b != "Opus 32 kbit/s stereo") { std::printf("FAIL: the sound's name\n"); bad++; }
    }
    // 4. the whole chain, on the clock
    if (!haveEncoders()) { std::printf("SKIP chain: no ffmpeg with libsvtav1\n"); return bad ? 1 : 0; }
    const auto tmp = std::filesystem::temp_directory_path();
    const std::string f32 = (tmp / "kaal_kavl_sound.f32").string(), clip = (tmp / "kaal_kavl_sound.mkv").string();
    {
        FILE* f = std::fopen(f32.c_str(), "wb");
        if (!f) { std::printf("FAIL: no temp file\n"); return 1; }
        std::fwrite(in.data(), sizeof(float), in.size(), f);
        std::fclose(f);
    }
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc=duration=16:size=640x360:rate=30 -f f32le -ar 48000 -ac 2 -i " + shellQuote(f32) +
                           " -c:v ffv1 -c:a pcm_f32le " + shellQuote(clip);
    if (processRun(mk) != 0) { std::printf("FAIL: could not make the test clip\n"); return 1; }
    KavlTx::Settings s;
    s.profile = 7;
    s.file = clip;
    s.callsign = "TEST";
    s.station = "Test";
    s.loop = false;
    KavlTx tx(s);
    tx.prepare();
    while (tx.preparing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!tx.ready()) { std::printf("FAIL: encode: %s\n", tx.message().c_str()); return 1; }
    KavlRx rx(tx.sampleRate(), s.profile);
    if (!tx.start() || !rx.start()) { std::printf("FAIL: start: %s %s\n", tx.message().c_str(), rx.error().c_str()); return 1; }
    std::vector<kavl::cf> buf(65536);
    std::vector<float> played;   // the real sound, in the order it came out of the player
    float blk[2 * 960];
    int idle = 0;
    long short20 = 0;   // pulls that gave less than asked for once the sound had begun (the player hands sound over just in time, so this is normal)
    const auto pull = [&] {
        for (int i = 0; i < 20; i++) {
            const size_t got = rx.readAudio(blk, 960);
            if (!got) break;
            if (got < 960 && !played.empty()) short20++;
            played.insert(played.end(), blk, blk + 2 * got);
        }
    };
    while (!tx.finished() && idle < 3000) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (n) { rx.push(buf.data(), n); idle = 0; } else { std::this_thread::sleep_for(std::chrono::milliseconds(5)); idle++; }
        pull();
    }
    for (int i = 0; i < 1200; i++) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); pull(); }   // the rest of the sound
    const double gapMs = rx.soundGapMs(), soundMs = rx.soundMs();
    tx.stop();
    rx.stop();
    std::filesystem::remove(f32);
    std::filesystem::remove(clip);
    // The stream's last air frames may not come out of the receiver (the IQ stops with the clip), and the player flushes the decoder's tail 4 s after the last
    // packet: so what must come out is the codec's own decode of the first packets that came, then its finish.
    const long got = rx.audioPackets();
    std::vector<kavl::av::Packet> gotPk(packets.begin(), packets.begin() + std::min((size_t)std::max(got, 0L), packets.size()));
    kavasound::Decoder wd(kKbit);
    std::vector<float> expect;
    for (const auto& p : gotPk) for (auto& c : wd.decode(p)) expect.insert(expect.end(), c.pcm.begin(), c.pcm.end());
    for (auto& c : wd.finish()) expect.insert(expect.end(), c.pcm.begin(), c.pcm.end());
    const Diff d = compare(played, expect);
    std::printf("chain: %ld of %zu packets came, the codec's decode of those with its tail is %.2f s; played %.2f s of real sound (the player says %.2f s, gaps %.0f ms, %ld short pulls), %zu of %zu values the same as the codec's (offset %ld), max difference %g, SNR %.1f dB\n",
                got, packets.size(), expect.size() / 2 / 48000.0, played.size() / 2 / 48000.0, soundMs / 1000, gapMs, short20, d.same, d.frames, d.offset, d.maxAbs, d.snrDb);
    if (got < (long)packets.size() - 3) { std::printf("FAIL: only %ld of %zu sound packets came\n", got, packets.size()); bad++; }
    if (!d.found || played.size() != expect.size()) { std::printf("FAIL: %.2f s of sound came out, the codec makes %.2f s of the packets that came\n", played.size() / 2 / 48000.0, expect.size() / 2 / 48000.0); bad++; }
    else if (d.same != d.frames) { std::printf("FAIL: the sound that KAVL plays differs from the codec's own\n"); bad++; }
    if (gapMs > 150) { std::printf("FAIL: the sound has gaps\n"); bad++; }
    std::printf(bad ? "FAIL\n" : "OK\n");
    return bad ? 1 : 0;
}
