// SPDX-License-Identifier: LicenseRef-KAAL-Source-1.0
// Copyright (C) 2026 Kristijonas Adomaitis
#include "kahy_tx.h"

#include "kaan/kahy.h"
#include "kava_sound.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <mutex>
#include <random>

namespace kk = kaan::kahy;

namespace {
constexpr double kGroupSec = 0.2;
constexpr int kSoundKbit = 8, kChunk = 68;    // KAVA music at its lowest rate that fits the floor layer (8 kbit/s, the library default); a packet of 1360 bytes is 20 chunks
constexpr double kPcmLead = 3.2;              // the encoder is fed this far ahead of the picture clock (its packet delay)
namespace fs = std::filesystem;
#ifdef _WIN32
constexpr char kPathSep = ';';
constexpr const char* kExe = ".exe";
constexpr const char* kNull = "NUL";
constexpr const char* kPopenMode = "rb";   // binary: the floats must not be changed
#else
constexpr char kPathSep = ':';
constexpr const char* kExe = "";
constexpr const char* kNull = "/dev/null";
constexpr const char* kPopenMode = "r";
#endif
// The tool as a file in a folder of PATH (or a usual place): the library starts it itself, so a full path is what we hand over.
std::string kahyFindTool(const char* name) {
    std::vector<std::string> dirs;
    if (const char* e = std::getenv("PATH")) { std::string s = e, cur; for (char c : s + kPathSep) { if (c == kPathSep) { if (!cur.empty()) dirs.push_back(cur); cur.clear(); } else cur += c; } }
    for (const char* d : {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin"}) dirs.push_back(d);
    std::error_code ec;
    for (const auto& d : dirs) {
        const fs::path p = fs::path(d) / (std::string(name) + kExe);
        if (fs::is_regular_file(p, ec)) return p.string();
    }
    return "";
}
// A command line for the system shell (popen/system): single quotes on POSIX, double quotes on Windows (cmd.exe).
std::string q(const std::string& s) {
#ifdef _WIN32
    return "\"" + s + "\"";
#else
    std::string r = "'"; for (char c : s) { if (c == '\'') r += "'\\''"; else r += c; } return r + "'";
#endif
}
// cmd.exe drops the outer quotes of a command that starts with a quote: wrap the whole line once more.
std::string winWrap(const std::string& c) {
#ifdef _WIN32
    return "\"" + c + "\"";
#else
    return c;
#endif
}
std::string tempDir() {   // a new empty folder of ours
    std::random_device rd; std::error_code ec;
    for (int i = 0; i < 20; i++) {
        const fs::path p = fs::temp_directory_path(ec) / ("kahytx" + std::to_string(rd()));
        if (fs::create_directory(p, ec)) return p.string();
    }
    return fs::temp_directory_path(ec).string();
}
std::string installHint() {
#if defined(_WIN32)
    return "Install them: with MSYS2 run  pacman -S mingw-w64-ucrt-x86_64-ffmpeg mingw-w64-ucrt-x86_64-svt-av1  (or with winget:  winget install Gyan.FFmpeg  and put SvtAv1EncApp.exe in a folder of your PATH). Both programs must be on the PATH.";
#elif defined(__APPLE__)
    return "Install them with Homebrew:  brew install ffmpeg svt-av1";
#else
    return "Install them with:  sudo apt install ffmpeg svt-av1  (other systems: your package manager's ffmpeg and SvtAv1EncApp)";
#endif
}
// The levels are encoded by ffmpeg's SVT-AV1 encoder, with options that came in ffmpeg 5.1.
bool ffmpegCanEncode(const std::string& exe) {
    std::string out; char b[512];
    if (FILE* p = popen(winWrap(q(exe) + " -hide_banner -h encoder=libsvtav1 2>&1").c_str(), "r")) { while (fgets(b, sizeof b, p)) out += b; pclose(p); }
    return out.find("svtav1-params") != std::string::npos;
}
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
        return ok;
    }
    void decodePcm() {
        pcm.clear();
        const std::string cmd = q(ff) + " -nostdin -loglevel error -i " + q(clip) + " -t " + std::to_string(s.maxSec) + " -vn -ac 2 -ar 48000 -f f32le - 2>" + kNull;
        if (FILE* p = popen(winWrap(cmd).c_str(), kPopenMode)) { float b[8192]; size_t k; while ((k = fread(b, sizeof(float), 8192, p)) > 0) pcm.insert(pcm.end(), b, b + k); pclose(p); }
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

static bool toolsFound(std::string& why) {
    if (!kahyFindTool("ffmpeg").empty() && !kahyFindTool("SvtAv1EncApp").empty()) return true;
    why = "KAHY-TV needs the programs ffmpeg and SvtAv1EncApp. " + installHint() + " Then start again.";
    return false;
}
static std::string tooOld() { return "The ffmpeg on this computer is too old for KAHY-TV or has no SVT-AV1 encoder. It needs ffmpeg 5.1 or newer (Ubuntu 22.04 has 4.4; Ubuntu 24.04 is new enough). Install a newer ffmpeg, then start again."; }

bool KahyTx::toolsPresent(std::string& why) {
    if (!toolsFound(why)) return false;
    if (!ffmpegCanEncode(kahyFindTool("ffmpeg"))) { why = tooOld(); return false; }
    return true;
}

bool KahyTx::start() {
    Impl& m = *p_;
    stop();
    m.quit = false; m.ended = false;
    std::string why;
    if (!toolsFound(why)) { m.setMsg(why); return false; }
    m.ff = kahyFindTool("ffmpeg"); m.svt = kahyFindTool("SvtAv1EncApp");
    m.tmp = tempDir();
    m.clip = m.s.file;
    if (m.clip.empty()) {   // a test picture with a tone
        m.clip = m.tmp + "/test.mkv";
        m.setMsg("Making the test picture");
        const std::string c = q(m.ff) + " -nostdin -loglevel error -f lavfi -i testsrc2=size=768x432:rate=30 -f lavfi -i sine=frequency=440:sample_rate=48000 -t 10 -c:v libx264 -preset ultrafast -c:a aac " + q(m.clip) + " 2>" + kNull;
        if (std::system(winWrap(c).c_str()) != 0) { m.setMsg("ffmpeg could not make the test picture"); return false; }
    }
    m.setMsg(m.s.prepareFirst ? "Preparing the video: 0 %" : "Starting the video");
    auto can = std::async(std::launch::async, [&m] { return ffmpegCanEncode(m.ff); });   // beside the start, not before it: starting a program takes a while on Windows
    auto snd = std::async(std::launch::async, [&m] { m.decodePcm(); });
    const bool ok = m.prepare(m.next, true);
    snd.wait();
    if (!can.get()) { m.next.reset(); m.setMsg(tooOld()); return false; }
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
