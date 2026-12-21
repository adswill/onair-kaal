// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kahy_tx.h"

#include "kaan/kahy.h"
#include "kava_sound.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <fcntl.h>
#include <future>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace kk = kaan::kahy;

namespace {
constexpr double kGroupSec = 0.2;
constexpr int kSoundKbit = 8, kChunk = 68;    // KAVA music at its lowest rate that fits the floor layer (8 kbit/s, the library default); a packet of 1360 bytes is 20 chunks
constexpr double kPcmLead = 3.2;              // the encoder is fed this far ahead of the picture clock (its packet delay)
std::string findTool(const char* name) {
    for (const char* d : {"", "/opt/homebrew/bin/", "/usr/local/bin/", "/usr/bin/"}) {
        const std::string p = std::string(d) + name;
        if (*d && access(p.c_str(), X_OK) == 0) return p;
        if (!*d) { const std::string c = std::string("command -v ") + name + " >/dev/null 2>&1"; if (std::system(c.c_str()) == 0) return name; }
    }
    return "";
}
// The library makes its encoder pipes without close-on-exec, so encoders started later (the next round of the loop) would inherit the write ends of the
// running round and it could never see end-of-input (its destructor then waits forever). Everything open now is marked close-on-exec.
void closeOnExec() { const int top = std::min(getdtablesize(), 4096); for (int fd = 3; fd < top; fd++) { const int fl = fcntl(fd, F_GETFD); if (fl >= 0 && !(fl & FD_CLOEXEC)) fcntl(fd, F_SETFD, fl | FD_CLOEXEC); } }
std::string q(const std::string& s) { std::string r = "'"; for (char c : s) { if (c == '\'') r += "'\\''"; else r += c; } return r + "'"; }
}  // namespace

struct KahyTx::Impl {
    Settings s;
    std::thread th, prep;
    std::atomic<bool> quit{false}, ended{false};
    mutable std::mutex m;
    std::deque<std::vector<std::complex<float>>> qu;
    size_t off = 0;
    std::string msg, tmp;
    std::mutex nm;
    std::unique_ptr<kk::KahyTx> next; bool nextReady = false, nextFail = false;
    std::vector<float> pcm;   // the sound of the clip, decoded once (every round of the loop uses it)
    void setMsg(const std::string& t) { std::lock_guard<std::mutex> l(m); msg = t; }
    std::string ff, svt, clip;
    // Streaming (default): returns in about a second, the four levels are encoded just ahead of the transmitter. prepareFirst: encodes everything first on all cores.
    bool prepare(std::unique_ptr<kk::KahyTx>& tx, bool first) {
        kk::TxConfig c; c.soundKbps = kSoundKbit; c.ffmpeg = ff; c.svt = svt; c.workDir = tmp;
        if (s.prepareFirst) { c.prepareFirst = true; c.threads = 0; }   // threads 0 = all cores
        tx = std::make_unique<kk::KahyTx>(c);
        const bool showPct = first && s.prepareFirst;
        const bool ok = tx->prepareFile(clip, 0, s.maxSec, [this, showPct](double p) { if (showPct) setMsg("Preparing the video: " + std::to_string((int)(p * 100)) + " %"); });
        closeOnExec();
        return ok;
    }
    void decodePcm() {
        pcm.clear();
        const std::string cmd = q(ff) + " -nostdin -loglevel error -i " + q(clip) + " -t " + std::to_string(s.maxSec) + " -vn -ac 2 -ar 48000 -f f32le - 2>/dev/null";
        if (FILE* p = popen(cmd.c_str(), "r")) { float b[8192]; size_t k; while ((k = fread(b, sizeof(float), 8192, p)) > 0) pcm.insert(pcm.end(), b, b + k); pclose(p); }
    }
    void pump() {
        std::unique_ptr<kk::KahyTx> tx = std::move(next); next = nullptr; nextReady = false;
        bool prepping = false;
        double vlen = tx->videoSeconds(); if (vlen <= 0 || vlen > s.maxSec) vlen = s.maxSec;
        const auto startNext = [&] { if (!s.loop || prepping) return; prepping = true; if (prep.joinable()) prep.join(); prep = std::thread([this] { std::unique_ptr<kk::KahyTx> t; const bool ok = prepare(t, false); std::lock_guard<std::mutex> l(nm); next = std::move(t); nextFail = !ok; nextReady = true; }); };
        if (s.prepareFirst) startNext();   // the whole video was encoded already: the next round is prepared while this one is sent
        std::unique_ptr<kavasound::Encoder> enc; std::vector<uint8_t> bytes; size_t pcmPos = 0; bool encDone = false; double credit = 0;
        const auto newStream = [&] { enc = std::make_unique<kavasound::Encoder>(kSoundKbit); bytes.clear(); pcmPos = 0; encDone = pcm.empty() || !enc->ok(); credit = 0; };
        newStream();
        auto t0 = std::chrono::steady_clock::now(); long n = 0, gi = 0;
        std::vector<std::complex<float>> buf(kk::kGroupSamples);
        while (!quit) {
            const double now = gi * kGroupSec;
            if (!s.prepareFirst && now > vlen - 8) startNext();   // streaming: the next round starts its encoders shortly before this one ends, so the loop has no gap
            while (!encDone && (double)pcmPos / 96000.0 < now + kPcmLead) {   // 48 kHz stereo floats
                const size_t frames = 9600, have = (pcm.size() - pcmPos) / 2, k = std::min(frames, have);
                if (k) { enc->push(pcm.data() + pcmPos, k); pcmPos += 2 * k; }
                if (k < frames) { enc->finish(); encDone = true; }
                for (auto& p : enc->take()) bytes.insert(bytes.end(), p.data.begin(), p.data.end());
            }
            credit += kSoundKbit * 1000 / 8.0 * kGroupSec / kChunk;
            for (; credit >= 1 && bytes.size() >= (size_t)kChunk; credit -= 1) { tx->pushSound(bytes.data(), kChunk); bytes.erase(bytes.begin(), bytes.begin() + kChunk); }
            if (credit > 8) credit = 8;
            tx->read(buf.data(), buf.size());
            { std::lock_guard<std::mutex> l(m); qu.emplace_back(buf); }
            n++; gi++;
            if (tx->drained() && bytes.empty()) {
                if (!s.loop) { ended = true; break; }
                std::lock_guard<std::mutex> l(nm);
                if (nextReady) { if (nextFail) { setMsg("the video could not be prepared again"); ended = true; break; } tx = std::move(next); next = nullptr; nextReady = false; prepping = false; vlen = tx->videoSeconds(); if (vlen <= 0 || vlen > s.maxSec) vlen = s.maxSec; newStream(); gi = 0; if (s.prepareFirst) startNext(); }
            }
            std::this_thread::sleep_until(t0 + std::chrono::microseconds((long long)(n * kGroupSec * 1e6) - 400000));
        }
        ended = true;
    }
};

KahyTx::KahyTx(const Settings& s) : p_(new Impl) { p_->s = s; }
KahyTx::~KahyTx() { stop(); }
double KahyTx::payloadKbps() { return kk::levelInfo(3).videoKbps; }

bool KahyTx::toolsPresent(std::string& why) {
    if (findTool("ffmpeg").empty() || findTool("SvtAv1EncApp").empty()) { why = "KAHY-TV needs the programs ffmpeg and SvtAv1EncApp. Install them (for example: brew install ffmpeg svt-av1) and start again."; return false; }
    return true;
}

bool KahyTx::start() {
    Impl& m = *p_;
    stop();
    m.quit = false; m.ended = false;
    std::string why;
    if (!toolsPresent(why)) { m.setMsg(why); return false; }
    m.ff = findTool("ffmpeg"); m.svt = findTool("SvtAv1EncApp");
    char tpl[] = "/tmp/kahytxXXXXXX"; const char* d = mkdtemp(tpl); m.tmp = d ? d : "/tmp";
    m.clip = m.s.file;
    if (m.clip.empty()) {   // a test picture with a tone
        m.clip = m.tmp + "/test.mkv";
        m.setMsg("Making the test picture");
        const std::string c = q(m.ff) + " -nostdin -loglevel error -f lavfi -i testsrc2=size=768x432:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 -c:v libx264 -preset ultrafast -c:a aac " + q(m.clip) + " 2>/dev/null";
        if (std::system(c.c_str()) != 0) { m.setMsg("ffmpeg could not make the test picture"); return false; }
    }
    m.setMsg(m.s.prepareFirst ? "Preparing the video: 0 %" : "Starting the video");
    auto snd = std::async(std::launch::async, [&m] { m.decodePcm(); });
    const bool ok = m.prepare(m.next, true);
    snd.wait();
    if (!ok) { m.setMsg("the video could not be prepared (is it a video file ffmpeg can read?)"); return false; }
    m.setMsg("sending four picture levels");
    m.th = std::thread([&m] { m.pump(); });
    return true;
}

void KahyTx::stop() {
    Impl& m = *p_;
    m.quit = true;
    if (m.th.joinable()) m.th.join();
    if (m.prep.joinable()) m.prep.join();
    std::lock_guard<std::mutex> l(m.m);
    m.qu.clear(); m.off = 0; m.next.reset();
}

size_t KahyTx::read(std::complex<float>* out, size_t max) {
    Impl& m = *p_;
    std::lock_guard<std::mutex> l(m.m);
    size_t n = 0;
    while (n < max && !m.qu.empty()) {
        const auto& c = m.qu.front();
        const size_t k = std::min(max - n, c.size() - m.off);
        std::copy(c.begin() + (long)m.off, c.begin() + (long)(m.off + k), out + n);
        n += k; m.off += k;
        if (m.off == c.size()) { m.qu.pop_front(); m.off = 0; }
    }
    return n;
}

bool KahyTx::finished() const { std::lock_guard<std::mutex> l(p_->m); return p_->ended && p_->qu.empty(); }
std::string KahyTx::message() const { std::lock_guard<std::mutex> l(p_->m); return p_->msg; }
