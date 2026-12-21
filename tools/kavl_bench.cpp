// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
// KAVL receive benchmark (not a test: built with the target kavl_bench, kept out of ctest). Per stage of the receive path, for one or more profiles:
//   kavl_bench <cache dir> <seconds of signal> <profile>...
// The IQ of a test clip is made once per profile (ffmpeg + KavlTx) and kept in the cache dir. Stages (run one after the other, CPU = user + system of
// the whole process): receiver (resample, sync, demod, LDPC), demux (+ erasure FEC), AV1 decode (dav1d as the player sets it), YUV to NV12 (the GPU does the colour), and the
// whole KavlRx fed at the real-time pace (CPU share of one core while it plays).
#include "kavl_rx.h"
#include "kavl_tx.h"
#include "kavl/kavl_av.h"
#include "process.h"

#include <dav1d/dav1d.h>
#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>

using Clock = std::chrono::steady_clock;

static double cpuSec() {
    rusage r;
    getrusage(RUSAGE_SELF, &r);
    return r.ru_utime.tv_sec + r.ru_stime.tv_sec + 1e-6 * (r.ru_utime.tv_usec + r.ru_stime.tv_usec);
}
struct Timer {
    Clock::time_point w0 = Clock::now();
    double c0 = cpuSec();
    double wall() const { return std::chrono::duration<double>(Clock::now() - w0).count(); }
    double cpu() const { return cpuSec() - c0; }
};

static bool makeIq(const std::string& path, int profile, int seconds, double& fs) {
    if (std::filesystem::exists(path)) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (f && std::fread(&fs, 8, 1, f) == 1) { std::fclose(f); return true; }
        if (f) std::fclose(f);
    }
    const auto& vp = kavl::videoProfile(profile);
    const std::string clip = path + ".mkv";
    const std::string mk = shellQuote(findTool("ffmpeg")) + " -hide_banner -loglevel error -y -f lavfi -i testsrc2=duration=" + std::to_string(seconds) + ":size=" + std::to_string(vp.width) + "x" + std::to_string(vp.height) + ":rate=" + std::to_string(vp.fps) + " -f lavfi -i sine=frequency=440:duration=" + std::to_string(seconds) + " -c:v ffv1 -c:a pcm_s16le " + shellQuote(clip);
    if (processRun(mk) != 0) return false;
    KavlTx::Settings s;
    s.profile = profile;
    s.file = clip;
    s.callsign = "TEST";
    s.station = "Bench";
    s.loop = false;
    KavlTx tx(s);
    tx.prepare();
    while (tx.preparing()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!tx.ready() || !tx.start()) return false;
    fs = tx.sampleRate();
    FILE* f = std::fopen((path + ".tmp").c_str(), "wb");
    if (!f) return false;
    std::fwrite(&fs, 8, 1, f);
    std::vector<kavl::cf> buf(65536);
    int idle = 0;
    while (!tx.finished() && idle < 6000) {
        const size_t n = tx.read(buf.data(), buf.size());
        if (n) { std::fwrite(buf.data(), sizeof(kavl::cf), n, f); idle = 0; } else { std::this_thread::sleep_for(std::chrono::milliseconds(5)); idle++; }
    }
    std::fclose(f);
    tx.stop();
    std::filesystem::rename(path + ".tmp", path);
    std::filesystem::remove(clip);
    return true;
}

static std::vector<kavl::cf> loadIq(const std::string& path, double& fs) {
    std::vector<kavl::cf> v;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return v;
    if (std::fread(&fs, 8, 1, f) != 1) { std::fclose(f); return v; }
    std::fseek(f, 0, SEEK_END);
    const long sz = std::ftell(f) - 8;
    std::fseek(f, 8, SEEK_SET);
    v.resize(static_cast<size_t>(sz) / sizeof(kavl::cf));
    if (std::fread(v.data(), sizeof(kavl::cf), v.size(), f) != v.size()) v.clear();
    std::fclose(f);
    return v;
}

static void row(const char* stage, double sigSec, double cpu, double wall, const char* unit, double per) {
    std::printf("  %-22s cpu %8.3f s  wall %8.3f s  = %8.2f ms/s of signal, %6.1f %% of a core at real time, x%-8.2f real time   %s %.3f\n", stage, cpu, wall, 1000.0 * cpu / sigSec, 100.0 * cpu / sigSec, sigSec / cpu, unit, per);
}

int main(int argc, char** argv) {
    if (argc < 4 || findTool("ffmpeg").empty()) { std::printf("usage: kavl_bench <cache dir> <seconds> <profile>...  (needs ffmpeg)\n"); return 2; }
    const std::string dir = argv[1];
    std::filesystem::create_directories(dir);
    const int secs = std::atoi(argv[2]);
    for (int a = 3; a < argc; a++) {
        const int profile = std::atoi(argv[a]);
        const auto& vp = kavl::videoProfile(profile);
        double fs = 0;
        const std::string path = dir + "/p" + std::to_string(profile) + "_" + std::to_string(secs) + ".iq";
        if (!makeIq(path, profile, secs, fs)) { std::printf("profile %d: could not make the IQ\n", profile); return 1; }
        const auto iq = loadIq(path, fs);
        const double sig = static_cast<double>(iq.size()) / fs;
        std::printf("profile %d: %s  %dx%d@%d, IQ %.0f Hz, %.2f s of signal\n", profile, vp.name, vp.width, vp.height, vp.fps, fs, sig);

        // 1. the receiver
        kavl::Receiver::Options o;
        o.symRate = vp.symRate;
        o.layout = kavl::layoutOfModcod(vp.modcod);
        o.inRate = fs;
        std::vector<kavl::RxFrame> frames;
        {
            kavl::Receiver rx(o);
            Timer t;
            for (size_t i = 0; i < iq.size(); i += 16384)
                for (auto& f : rx.push(iq.data() + i, std::min<size_t>(16384, iq.size() - i))) frames.push_back(std::move(f));
            row("receiver (PHY+LDPC)", sig, t.cpu(), t.wall(), "frames", static_cast<double>(frames.size()));
        }
        long ok = 0;
        for (auto& f : frames) ok += f.allOk;
        std::printf("  frames decoded %zu, all code words ok %ld\n", frames.size(), ok);

        // 2. demux
        std::vector<kavl::av::Packet> vid;
        {
            kavl::av::Demuxer d;
            Timer t;
            for (auto& f : frames) {
                d.pushFrame(f);
                for (auto& p : d.take())
                    if (p.type == kavl::av::kVideo) vid.push_back(std::move(p));
            }
            row("demux + FEC", sig, t.cpu(), t.wall(), "video units", static_cast<double>(vid.size()));
        }

        // 3. dav1d, set as the player does
        int w = 0, h = 0;
        long pics = 0;
        std::vector<uint8_t> Y, U, V;
        {
            Dav1dSettings s;
            dav1d_default_settings(&s);
            s.n_threads = 6;
            s.max_frame_delay = 1;
            Dav1dContext* dec = nullptr;
            dav1d_open(&dec, &s);
            Timer t;
            bool key = false;
            for (auto& pk : vid) {
                key = key || pk.key;
                if (!key) continue;
                Dav1dData data{};
                uint8_t* b = dav1d_data_create(&data, pk.data.size());
                std::memcpy(b, pk.data.data(), pk.data.size());
                int r;
                do {
                    r = dav1d_send_data(dec, &data);
                    Dav1dPicture p{};
                    while (dav1d_get_picture(dec, &p) == 0) {
                        pics++;
                        if (!w) {
                            w = p.p.w; h = p.p.h;
                            const int cw = (w + 1) / 2, ch = (h + 1) / 2;
                            Y.resize(static_cast<size_t>(w) * h); U.resize(static_cast<size_t>(cw) * ch); V.resize(U.size());
                            for (int r2 = 0; r2 < h; r2++) std::memcpy(&Y[static_cast<size_t>(r2) * w], static_cast<uint8_t*>(p.data[0]) + static_cast<ptrdiff_t>(r2) * p.stride[0], w);
                            for (int r2 = 0; r2 < ch; r2++) {
                                std::memcpy(&U[static_cast<size_t>(r2) * cw], static_cast<uint8_t*>(p.data[1]) + static_cast<ptrdiff_t>(r2) * p.stride[1], cw);
                                std::memcpy(&V[static_cast<size_t>(r2) * cw], static_cast<uint8_t*>(p.data[2]) + static_cast<ptrdiff_t>(r2) * p.stride[1], cw);
                            }
                        }
                        dav1d_picture_unref(&p);
                    }
                } while (r == DAV1D_ERR(EAGAIN) && data.sz > 0);
                if (data.sz > 0) dav1d_data_unref(&data);
            }
            const double c = t.cpu(), wl = t.wall();
            dav1d_close(&dec);
            row("AV1 decode (dav1d)", sig, c, wl, "ms/frame wall", pics ? 1000.0 * wl / pics : 0.0);
        }

        // 4. YUV -> RGB of one picture (what latestPicture does for every picture it gives)
        if (w) {
            KavlRx::Picture pic;
            const int reps = 200;
            Timer t;
            for (int i = 0; i < reps; i++) kavlYuvToNv12(Y.data(), U.data(), V.data(), w, h, pic.nv12);
            const double perPic = t.cpu() / reps;
            std::printf("  %-22s %.3f ms per %dx%d picture; at %d pictures/s = %.1f %% of a core\n", "YUV -> NV12", 1000.0 * perPic, w, h, vp.fps, 100.0 * perPic * vp.fps);
        }

        // 5. the whole KavlRx, fed at the real-time pace
        {
            KavlRx rx(fs, profile);
            if (!rx.start()) { std::printf("  KavlRx did not start\n"); return 1; }
            long got = 0;
            KavlRx::Picture pic;
            std::vector<float> snd(4800);
            Timer t;
            const size_t chunk = static_cast<size_t>(fs / 100);   // 10 ms of IQ
            for (size_t i = 0, k = 0; i < iq.size(); i += chunk, k++) {
                rx.push(iq.data() + i, std::min(chunk, iq.size() - i));
                while (std::chrono::duration<double>(Clock::now() - t.w0).count() < (k + 1) * 0.01) {
                    if (rx.latestPicture(pic)) got++;
                    rx.readAudio(snd.data(), 480);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            }
            for (int i = 0; i < 200; i++) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); if (rx.latestPicture(pic)) got++; }
            const double wl = t.wall(), c = t.cpu();
            const long lost = rx.lost(), fr = rx.frames(), shown = rx.shown(), late = rx.skipped();
            rx.stop();
            row("whole KavlRx (paced)", sig, c, wl, "pictures", static_cast<double>(got));
            std::printf("  frames %ld lost %ld shown %ld late %ld\n", fr, lost, shown, late);
        }
    }
    return 0;
}
