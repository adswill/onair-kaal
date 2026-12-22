// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app live programme (live_feed.h).
#include "live_feed.h"
#include "kava_sound.h"
#include "live_preset.h"
#include "kavl/kavl_media.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <regex>
#include <sstream>
#include <cmath>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <signal.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#endif

namespace {

std::string ffmpegPath() { return findTool("ffmpeg"); }

uint32_t le32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24); }

bool hasSequenceHeader(const std::vector<uint8_t>& d) {   // a key frame: the encoder repeats the sequence header (OBU type 1) in it
    for (size_t i = 0; i < d.size();) {
        const uint8_t h = d[i];
        const int type = (h >> 3) & 15, ext = (h >> 2) & 1, hasSize = (h >> 1) & 1;
        i += 1 + static_cast<size_t>(ext);
        uint64_t len = d.size() - i;
        if (hasSize) {
            len = 0;
            for (int s = 0; i < d.size(); s += 7) {
                const uint8_t b = d[i++];
                len |= static_cast<uint64_t>(b & 0x7F) << s;
                if (!(b & 0x80)) break;
            }
        }
        if (type == 1) return true;
        i += static_cast<size_t>(len);
    }
    return false;
}

struct Mode {
    int w = 0, h = 0;
    double fps = 0;
};

#ifdef _WIN32
std::wstring wide(const std::string& s) {   // UTF-8, or the system's own letters when it is not
    for (const UINT cp : {(UINT)CP_UTF8, (UINT)CP_ACP}) {
        const DWORD fl = cp == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0;
        const int n = MultiByteToWideChar(cp, fl, s.data(), (int)s.size(), nullptr, 0);
        if (n <= 0) continue;
        std::wstring w((size_t)n, L'\0');
        MultiByteToWideChar(cp, fl, s.data(), (int)s.size(), w.data(), n);
        return w;
    }
    return std::wstring();
}
// one argument as every Windows program reads it back (backslashes count only before a quote)
std::wstring winArg(const std::wstring& a) {
    std::wstring o = L"\"";
    size_t slashes = 0;
    for (const wchar_t c : a) {
        if (c == L'\\') { slashes++; continue; }
        o.append(c == L'"' ? 2 * slashes + 1 : slashes, L'\\');
        slashes = 0;
        o += c;
    }
    o.append(2 * slashes, L'\\');
    return o + L"\"";
}
// a pipe with a name: ffmpeg opens it as its output file (a child on Windows has no pipe:3)
HANDLE namedPipe(const std::string& name) {
    return CreateNamedPipeA(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE, PIPE_TYPE_BYTE | PIPE_WAIT, 1, 0, 1 << 20, 0, nullptr);
}
void waitForWriter(int fd) { ConnectNamedPipe(reinterpret_cast<HANDLE>(_get_osfhandle(fd)), nullptr); }
#endif

#ifdef _WIN32
std::vector<Mode> cameraModes(const std::string&, int) { return {}; }   // no camera capture on Windows (KavlTx::cameraSupported)
#else
// The capture modes a camera offers. AVFoundation refuses a frame rate the camera does not have; asking for an impossible one makes ffmpeg list them.
std::vector<Mode> cameraModes(const std::string& ff, int camera) {
    std::vector<Mode> modes;
    const std::string cmd = "'" + ff + "' -hide_banner -nostdin -f avfoundation -framerate 9999 -i '" + std::to_string(camera) + ":none' -t 0 -f null - 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return modes;
    char line[512];
    static const std::regex re("([0-9]+)x([0-9]+)@\\[([0-9. ]+)\\]fps");
    while (std::fgets(line, sizeof(line), p)) {
        std::string l(line);
        std::smatch m;
        if (!std::regex_search(l, m, re)) continue;
        std::istringstream rates(m[3].str());
        double r;
        while (rates >> r) modes.push_back({std::stoi(m[1].str()), std::stoi(m[2].str()), r});
    }
    pclose(p);
    return modes;
}
#endif

// the capture mode for a picture of w x h at fps: the highest frame rate up to fps, then the smallest size that covers the picture (else the largest)
bool pickMode(const std::vector<Mode>& modes, int w, int h, int fps, Mode& out) {
    if (modes.empty()) return false;
    double best = -1;
    for (const auto& m : modes)
        if (m.fps <= fps + 0.01 && m.fps > best) best = m.fps;
    if (best < 0) {   // every rate is above the wanted one: the lowest
        best = 1e9;
        for (const auto& m : modes) best = std::min(best, m.fps);
    }
    const Mode* cover = nullptr;
    const Mode* largest = nullptr;
    for (const auto& m : modes) {
        if (std::abs(m.fps - best) > 0.01 || m.w <= m.h) continue;   // landscape modes only (not square or portrait)
        const long a = static_cast<long>(m.w) * m.h;
        if (!largest || a > static_cast<long>(largest->w) * largest->h) largest = &m;
        if (m.w >= w && m.h >= h && (!cover || a < static_cast<long>(cover->w) * cover->h)) cover = &m;
    }
    const Mode* pick = cover ? cover : largest;
    if (!pick) return false;
    out = *pick;
    return true;
}

}  // namespace

void listCaptureDevices(std::vector<CaptureDevice>& cameras, std::vector<CaptureDevice>& microphones) {
    cameras.clear();
    microphones.clear();
#ifndef _WIN32
    const std::string ff = ffmpegPath();
    if (ff.empty()) return;
    const std::string cmd = "'" + ff + "' -hide_banner -f avfoundation -list_devices true -i '' 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) return;
    char line[512];
    int section = 0;
    static const std::regex re("\\[([0-9]+)\\] (.+)");
    while (std::fgets(line, sizeof(line), p)) {
        std::string l(line);
        if (l.find("video devices") != std::string::npos) section = 1;
        else if (l.find("audio devices") != std::string::npos) section = 2;
        std::smatch m;
        const size_t br = l.rfind("] [");
        const std::string tail = br != std::string::npos ? l.substr(br + 2) : l;
        if (section && std::regex_search(tail, m, re)) {
            CaptureDevice d;
            d.index = std::stoi(m[1].str());
            d.name = m[2].str();
            while (!d.name.empty() && (d.name.back() == '\n' || d.name.back() == '\r')) d.name.pop_back();
            if (d.name.find("Capture screen") != std::string::npos) continue;   // screens are not cameras
            (section == 1 ? cameras : microphones).push_back(d);
        }
    }
    pclose(p);
#endif
}

bool LiveFeed::start(int camera, int mic, int width, int height, int fps, int videoKbps, const LiveEncode& enc, const std::string& overlay) {
    return startAny(camera, mic, "", false, true, width, height, fps, videoKbps, enc, overlay);
}

bool LiveFeed::startFile(const std::string& file, bool loop, bool realtime, int width, int height, int fps, int videoKbps, const LiveEncode& enc, const std::string& overlay) {
    return startAny(-1, -1, file, loop, realtime, width, height, fps, videoKbps, enc, overlay);
}

namespace {
// does the file carry sound (ffprobe)? Assumes yes when it cannot ask.
bool fileHasSound(const std::string& file) {
    const std::string probe = findTool("ffprobe");
    if (probe.empty()) return true;
    const std::string cmd = shellQuote(probe) + " -v error -select_streams a:0 -show_entries stream=index -of csv=p=0 " + shellQuote(file) + " 2>" + nullDevice();
    FILE* p = processOpen(cmd);
    if (!p) return true;
    char b[64] = {};
    const bool any = std::fgets(b, sizeof(b), p) != nullptr && b[0] >= '0' && b[0] <= '9';
    processClose(p);
    return any;
}
}  // namespace

bool LiveFeed::startAny(int camera, int mic, const std::string& file, bool loop, bool realtime, int width, int height, int fps, int videoKbps, const LiveEncode& enc,
                        const std::string& overlay) {
    stop();
    fileMode_ = !file.empty();
    readersLeft_ = 2;
    {
        std::lock_guard<std::mutex> lk(m_);
        err_.clear();
        v_.clear();
        vWall_.clear();
        a_.clear();
        head_.clear();
        st_ = Status();
        win_.clear();
    }
    const std::string ff = ffmpegPath();
    if (ff.empty()) {
        std::lock_guard<std::mutex> lk(m_);
        err_ = ffmpegMissingMessage();
        return false;
    }
    int vp[2] = {-1, -1}, ap[2] = {-1, -1}, ep[2] = {-1, -1};
#ifndef _WIN32
    if (pipe(vp) != 0 || pipe(ap) != 0 || pipe(ep) != 0) return false;
    // move every end above fd 10, so the child's dup2 onto 2, 3 and 4 cannot collide with an end it still has to close
    for (int* p : {&vp[0], &vp[1], &ap[0], &ap[1], &ep[0], &ep[1]}) {
        const int hi = fcntl(*p, F_DUPFD_CLOEXEC, 10);
        close(*p);
        *p = hi;
    }
#endif
    Mode cam;
    if (camera >= 0) {
        if (!pickMode(cameraModes(ff, camera), width, height, fps, cam)) {
            for (const int f : {vp[0], vp[1], ap[0], ap[1], ep[0], ep[1]}) if (f >= 0) close(f);
            std::lock_guard<std::mutex> lk(m_);
            err_ = "The camera did not answer (is it in use, or has KAVL no camera access? System Settings, Privacy & Security, Camera)";
            return false;
        }
        fps = std::max(1, static_cast<int>(std::lround(cam.fps)));   // send what the camera gives: a 30 fps camera makes a 30 fps programme
    }
    {
        std::lock_guard<std::mutex> lk(m_);
        st_.captureW = cam.w, st_.captureH = cam.h, st_.captureFps = cam.fps;
    }
    char vf[256];
    std::snprintf(vf, sizeof(vf), "scale=%d:%d:force_original_aspect_ratio=decrease:flags=bicubic,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,fps=%d,format=yuv420p", width,
                  height, width, height, fps);
    std::vector<std::string> args = {ff, "-hide_banner", "-loglevel", "error", "-nostdin"};
    if (fileMode_) {
        if (realtime) args.push_back("-re");
        if (loop) args.insert(args.end(), {"-stream_loop", "-1"});
        // the source is decoded by the machine's video block when it has one (VideoToolbox, D3D11/DXVA, VAAPI): the same frames, measured 20 % less CPU
        // per clip (1080p H.264, 12.3 -> 9.9 s of CPU for 15 s); when the codec or the machine has none, ffmpeg falls back to the software decoder by itself
        // two decoder threads: the picture is the same (md5 of the encoded stream equal) and ffmpeg held 229 MB instead of 153..172 MB at 720p30 (1080p H.264 in software decodes 15x real time on one thread)
        args.insert(args.end(), {"-threads", "2", "-hwaccel", "auto", "-i", file});
    } else if (camera < 0) {   // test pattern and tone
        args.insert(args.end(), {"-re", "-f", "lavfi", "-i", "testsrc2=size=" + std::to_string(width) + "x" + std::to_string(height) + ":rate=" + std::to_string(fps),
                                 "-re", "-f", "lavfi", "-i", "sine=frequency=1000:sample_rate=48000"});
    } else {
        char rate[32];
        std::snprintf(rate, sizeof(rate), "%.6f", cam.fps);
        // no probing and no input buffering: the camera's own parameters are known, and every frame should go to the encoder at once
        args.insert(args.end(), {"-fflags", "nobuffer", "-flags", "low_delay", "-probesize", "32", "-analyzeduration", "0", "-f", "avfoundation", "-framerate",
                                 rate, "-video_size", std::to_string(cam.w) + "x" + std::to_string(cam.h), "-i",
                                 std::to_string(camera) + ":" + (mic >= 0 ? std::to_string(mic) : std::string("none"))});
    }
    // the callsign: one more input (a still RGBA image the size of the picture), laid over the scaled picture
    std::string vmap = "0:v";
    std::vector<std::string> vfilter = {"-vf", vf};
    if (!overlay.empty()) {
        const int idx = !fileMode_ && camera < 0 ? 2 : 1;   // after the test pattern and its tone, or after the camera
        args.insert(args.end(), {"-f", "rawvideo", "-pix_fmt", "rgba", "-video_size", std::to_string(width) + "x" + std::to_string(height), "-i", overlay});
        vfilter = {"-filter_complex", std::string("[0:v]") + vf + "[base];[base][" + std::to_string(idx) + ":v]overlay=0:0:format=auto,format=yuv420p[v]"};
        vmap = "[v]";
    }
    const std::string bv = std::to_string(videoKbps) + "k";
    // SVT-AV1 real-time mode (rtc=1, CBR): it holds the bit rate (the plain low-delay CBR overshot 2x at 1440p). A key frame every second (4 s on the narrow profiles), so a
    // receiver that tunes in shows a picture within about a second.
    const LiveSvt svt = liveSvt(width, height, fps);
    const char* preset = svt.preset;
    // low delay: a key frame is sent at 1 / fps s per 100 % of a frame's share, so its air time is pct / (100 fps) s: at most 0.3 s (the first picture of a
    // 98 kbit/s signal waited 0.66 s for its 8 kB key frame), never under the default 300 %
    const int intraPct = enc.lowDelay ? std::clamp(static_cast<int>(30.0 * fps), 300, 1000) : 1000;
    args.insert(args.end(), vfilter.begin(), vfilter.end());
    // a receiver needs up to two air frames to lock and its first frame is cut at the start: with an air frame over 0.5 s a key frame every 0.5 s for the
    // first 3 air frames gives it a picture at once instead of at the next key frame
    if (enc.lowDelay && enc.airSec > 0.5) {
        std::string t;
        for (double s = 0.5; s < 3.0 * enc.airSec; s += 0.5) t += (t.empty() ? "" : ",") + std::to_string(s);
        args.insert(args.end(), {"-force_key_frames", t});
    }
    args.insert(args.end(), {"-map", vmap, "-c:v", "libsvtav1", "-preset", preset, "-b:v", bv, "-g", std::to_string(fps * std::max(1, enc.keySec)), "-svtav1-params",
                             // the key frame may take up to 10x a frame's share and the rate buffer is 1 s (the defaults capped a key frame at 3x: at 45 kbit/s
                             // a 360p key frame got 900 bytes and the picture crept up from a blur); measured +5..7 VMAF at the same bit rate
                             "lp=" + std::to_string(svt.lp) + ":rtc=1:pred-struct=1:rc=2:max-intra-bitrate-pct=" + std::to_string(intraPct) + ":buf-sz=1000:buf-initial-sz=500:buf-optimal-sz=700", "-bufsize", std::to_string(std::max(1, videoKbps)) + "k", "-flush_packets", "1", "-f", "ivf", "pipe:3"});
    const bool sound = fileMode_ ? fileHasSound(file) : (camera < 0 || mic >= 0);
    const std::string amap = fileMode_ ? "0:a:0" : camera < 0 ? "1:a" : "0:a";
    if (sound && enc.kavaKbit > 0) {   // KAVA: the raw sound, the codec runs here
        args.insert(args.end(), {"-map", amap, "-ac", "2", "-ar", "48000", "-c:a", "pcm_f32le", "-f", "f32le", "pipe:4"});
    } else if (sound) {
        // speech-grade sound (the narrow profiles) uses Opus's voice mode; one Ogg page per Opus frame so each packet comes as it is made
        args.insert(args.end(), {"-map", amap, "-c:a", "libopus", "-b:a", std::to_string(enc.soundKbps) + "k", "-vbr", "constrained", "-ac",   // constrained: plain VBR made 2x the rate on a tone, and a signal that carries less than is sent grows a queue (delay)
                                 
                                 std::to_string(enc.soundChannels), "-ar", "48000", "-application", enc.soundKbps <= 32 ? "voip" : "lowdelay", "-frame_duration",
                                 std::to_string(enc.soundFrameMs), "-page_duration", std::to_string(enc.soundFrameMs * 1000), "-flush_packets", "1", "-f",
                                 "ogg", "pipe:4"});
    }
#ifdef _WIN32
    static std::atomic<int> count{0};
    const std::string base = "\\\\.\\pipe\\onair-kaal-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(count++);
    const std::string vName = base + "-v", aName = base + "-a";
    args.insert(args.begin() + 1, "-y");   // the pipe is there already: write to it
    for (auto& a : args) a = a == "pipe:3" ? vName : a == "pipe:4" ? aName : a;
    const HANDLE vh = namedPipe(vName), ah = sound ? namedPipe(aName) : INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE er = nullptr, ew = nullptr;
    const HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    bool ok = vh != INVALID_HANDLE_VALUE && (!sound || ah != INVALID_HANDLE_VALUE) && CreatePipe(&er, &ew, &sa, 0) && SetHandleInformation(er, HANDLE_FLAG_INHERIT, 0);
    PROCESS_INFORMATION pi{};
    if (ok) {
        std::wstring line;
        for (const auto& a : args) line += (line.empty() ? L"" : L" ") + winArg(wide(a));
        // only these two handles go to ffmpeg (another program started at the same moment keeps its own)
        HANDLE give[2] = {nul, ew};
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<char> mem(size);
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = nul;
        si.StartupInfo.hStdError = ew;
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(mem.data());
        ok = InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size) &&
             UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof(give), nullptr, nullptr) &&
             CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
        DeleteProcThreadAttributeList(si.lpAttributeList);
    }
    if (ew) CloseHandle(ew);
    if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
    if (!ok) {
        for (const HANDLE h : {vh, ah}) if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (er) CloseHandle(er);
        std::lock_guard<std::mutex> lk(m_);
        err_ = "ffmpeg did not start";
        return false;
    }
    CloseHandle(pi.hThread);
    proc_ = pi.hProcess;
    const auto toFd = [](HANDLE h) { return _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY); };
    vp[0] = toFd(vh);
    if (sound) ap[0] = toFd(ah);
    ep[0] = toFd(er);
    // when ffmpeg ends before it opened a pipe, its reader still waits for a writer: this comes in its place and leaves
    wth_ = std::thread([h = pi.hProcess, vName, aName, sound] {
        WaitForSingleObject(h, INFINITE);
        for (const std::string& n : {vName, sound ? aName : std::string()}) {
            if (n.empty()) continue;
            const HANDLE c = CreateFileA(n.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (c != INVALID_HANDLE_VALUE) CloseHandle(c);
        }
    });
#else
    std::vector<char*> argv;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, vp[1], 3);
    posix_spawn_file_actions_adddup2(&fa, ap[1], 4);
    posix_spawn_file_actions_adddup2(&fa, ep[1], 2);   // ffmpeg's errors, shown in the window
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, ff.c_str(), &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    close(vp[1]);
    close(ap[1]);
    close(ep[1]);
    if (rc != 0) {
        close(vp[0]);
        close(ap[0]);
        close(ep[0]);
        std::lock_guard<std::mutex> lk(m_);
        err_ = "ffmpeg did not start";
        return false;
    }
    pid_ = pid;
#endif
    running_ = true;
    vth_ = std::thread([this, fd = vp[0]] {
#ifdef _WIN32
        waitForWriter(fd);
#endif
        readVideo(fd);
    });
    eth_ = std::thread([this, fd = ep[0]] {   // keep the last error line
        std::string acc;
        char b[512];
        ssize_t k;
        while ((k = read(fd, b, sizeof(b))) > 0) {
            acc.append(b, static_cast<size_t>(k));
            size_t nl;
            while ((nl = acc.find('\n')) != std::string::npos) {
                std::string l = acc.substr(0, nl);
                acc.erase(0, nl + 1);
                if (l.empty() || l.rfind("Svt[", 0) == 0) continue;
                std::lock_guard<std::mutex> lk(m_);
                err_ = l;
            }
        }
        close(fd);
    });
    kavaKbit_ = enc.kavaKbit;
    if (sound && enc.kavaKbit > 0) {   // known from the start: the receiver learns of the KAVA sound (and its wait) with the first picture, not with the first sound
        std::lock_guard<std::mutex> lk(m_);
        head_ = kavasound::config(enc.kavaKbit);
    }
    ath_ = std::thread([this, fd = ap[0], sound, kava = enc.kavaKbit] {
#ifdef _WIN32
        if (sound) waitForWriter(fd);
#endif
        if (sound && kava > 0) readPcm(fd, kava);
        else if (sound) readAudio(fd);
        if (fd >= 0) close(fd);
        readersLeft_--;
    });
    return true;
}

void LiveFeed::stop() {
#ifdef _WIN32
    if (proc_) TerminateProcess(proc_, 1);
    if (wth_.joinable()) wth_.join();
    if (proc_) CloseHandle(proc_);
    proc_ = nullptr;
#else
    if (pid_ > 0) {
        kill(pid_, SIGTERM);
        for (int i = 0; i < 40 && waitpid(pid_, nullptr, WNOHANG) == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        if (waitpid(pid_, nullptr, WNOHANG) == 0) {
            kill(pid_, SIGKILL);
            waitpid(pid_, nullptr, 0);
        }
        pid_ = 0;
    }
#endif
    if (vth_.joinable()) vth_.join();
    if (ath_.joinable()) ath_.join();
    if (eth_.joinable()) eth_.join();
    running_ = false;
}

std::string LiveFeed::error() {
    std::lock_guard<std::mutex> lk(m_);
    return err_;
}

LiveFeed::Status LiveFeed::status() {
    std::lock_guard<std::mutex> lk(m_);
    return st_;
}

void LiveFeed::take(std::vector<kavl::av::Packet>& video, std::vector<kavl::av::Packet>& audio, std::vector<uint8_t>& head, std::vector<int64_t>* videoWallMs) {
    std::lock_guard<std::mutex> lk(m_);
    while (!v_.empty()) {
        video.push_back(std::move(v_.front()));
        v_.pop_front();
        if (videoWallMs) videoWallMs->push_back(vWall_.front());
        vWall_.pop_front();
    }
    while (!a_.empty()) {
        audio.push_back(std::move(a_.front()));
        a_.pop_front();
    }
    if (head.empty()) head = head_;
}

// IVF as it arrives: a 32-byte header (time base at 16/20), then 12-byte frame headers and the frames
void LiveFeed::readVideo(int fd) {
    std::vector<uint8_t> buf;
    uint8_t tmp[65536];
    bool haveHdr = false;
    uint32_t rate = 1000, scale = 1;
    size_t pos = 0;
    const auto t0 = std::chrono::steady_clock::now();
    long fpsN = 0;
    auto fpsT = t0;
    for (;;) {
        const ssize_t r = read(fd, tmp, sizeof(tmp));
        if (r <= 0) break;
        buf.insert(buf.end(), tmp, tmp + r);
        if (!haveHdr && buf.size() >= 32) {
            if (std::memcmp(buf.data(), "DKIF", 4)) break;
            rate = le32(&buf[16]);
            scale = le32(&buf[20]);
            pos = buf[6] | (buf[7] << 8);
            haveHdr = true;
        }
        while (haveHdr && pos + 12 <= buf.size()) {
            const uint32_t sz = le32(&buf[pos]);
            const uint64_t ts = le32(&buf[pos + 4]) | (static_cast<uint64_t>(le32(&buf[pos + 8])) << 32);
            if (pos + 12 + sz > buf.size()) break;
            kavl::av::Packet p;
            p.type = kavl::av::kVideo;
            p.data.assign(buf.begin() + static_cast<long>(pos + 12), buf.begin() + static_cast<long>(pos + 12 + sz));
            p.ptsMs = static_cast<uint32_t>(rate ? ts * 1000ull * scale / rate : 0);
            p.key = hasSequenceHeader(p.data);
            pos += 12 + sz;
            const auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> lk(m_);
            const double t = std::chrono::duration<double>(now - t0).count();
            win_.emplace_back(t, p.data.size());
            while (!win_.empty() && win_.front().first < t - 3.0) win_.pop_front();
            size_t bytes = 0;
            for (const auto& w : win_) bytes += w.second;
            st_.kbps = win_.size() > 1 ? bytes * 8.0 / std::max(0.5, win_.back().first - win_.front().first) / 1000.0 : 0;
            st_.videoUnits++;
            fpsN++;
            const double dt = std::chrono::duration<double>(now - fpsT).count();
            if (dt >= 1.0) {
                st_.fps = fpsN / dt;
                fpsN = 0;
                fpsT = now;
            }
            v_.push_back(std::move(p));
            vWall_.push_back(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
            if (v_.size() > 600) {
                v_.pop_front();
                vWall_.pop_front();
            }
        }
        if (pos > (1u << 20)) {
            buf.erase(buf.begin(), buf.begin() + static_cast<long>(pos));
            pos = 0;
        }
    }
    close(fd);
    if (running_ && !fileMode_) {
        std::lock_guard<std::mutex> lk(m_);
        if (err_.empty()) err_ = "The live encoder stopped (no camera access, or the camera is in use?)";
    }
    running_ = false;
    readersLeft_--;
}

// KAVA: the sound counts from the first sample (the pipe starts with the camera); a packet every 1.36 s
void LiveFeed::readPcm(int fd, int kavaKbit) {
    kavasound::Encoder enc(kavaKbit);
    if (!enc.ok()) {
        std::lock_guard<std::mutex> lk(m_);
        err_ = "The KAVA sound encoder did not start";
        return;
    }
    {
        std::lock_guard<std::mutex> lk(m_);
        head_ = kavasound::config(kavaKbit);
    }
    std::vector<uint8_t> buf;
    uint8_t tmp[16384];
    for (;;) {
        const ssize_t r = read(fd, tmp, sizeof(tmp));
        if (r <= 0) break;
        buf.insert(buf.end(), tmp, tmp + r);
        const size_t frames = buf.size() / 8;
        if (!frames) continue;
        std::vector<float> pcm(frames * 2);
        std::memcpy(pcm.data(), buf.data(), frames * 8);
        buf.erase(buf.begin(), buf.begin() + static_cast<long>(frames * 8));
        enc.push(pcm.data(), frames);
        auto out = enc.take();
        if (out.empty()) continue;
        std::lock_guard<std::mutex> lk(m_);
        for (auto& p : out) {
            a_.push_back(std::move(p));
            st_.audioPackets++;
        }
        while (a_.size() > 600) a_.pop_front();
    }
    // the sound ended (a file that is not looped): the encoder still holds the last samples; without finish() the last packets are never made
    enc.finish();
    auto last = enc.take();
    if (!last.empty()) {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& p : last) {
            a_.push_back(std::move(p));
            st_.audioPackets++;
        }
    }
}

// Ogg as it arrives: pages -> packets; OpusHead, OpusTags, then sound
void LiveFeed::readAudio(int fd) {
    std::vector<uint8_t> buf, pk;
    uint8_t tmp[16384];
    int n = 0, preSkip = 0;
    long long samples = 0;
    bool timed = false;   // the first sound page set the time line from its granule position (the microphone may start later than the camera)
    for (;;) {
        const ssize_t r = read(fd, tmp, sizeof(tmp));
        if (r <= 0) break;
        buf.insert(buf.end(), tmp, tmp + r);
        size_t pos = 0;
        while (pos + 27 <= buf.size()) {
            if (std::memcmp(&buf[pos], "OggS", 4)) {   // lost the page start: look for the next one
                pos++;
                continue;
            }
            const int nseg = buf[pos + 26];
            if (pos + 27 + static_cast<size_t>(nseg) > buf.size()) break;
            size_t data = pos + 27 + static_cast<size_t>(nseg), total = 0;
            for (int s = 0; s < nseg; s++) total += buf[pos + 27 + static_cast<size_t>(s)];
            if (data + total > buf.size()) break;
            uint64_t granule = 0;
            for (int b = 7; b >= 0; b--) granule = (granule << 8) | buf[pos + 6 + static_cast<size_t>(b)];
            if (!timed && n >= 2 && pk.empty() && granule != ~0ull) {   // the end of this page in samples, less the packets that end on it
                long long inPage = 0;
                size_t at = data, len = 0;
                for (int s = 0; s < nseg; s++) {
                    const int l = buf[pos + 27 + static_cast<size_t>(s)];
                    len += static_cast<size_t>(l);
                    if (l < 255) {
                        inPage += kavl::media::opusSamples(std::vector<uint8_t>(buf.begin() + static_cast<long>(at), buf.begin() + static_cast<long>(at + len)));
                        at += len;
                        len = 0;
                    }
                }
                samples = std::max(0LL, static_cast<long long>(granule) - inPage);
                timed = true;
            }
            for (int s = 0; s < nseg; s++) {
                const int l = buf[pos + 27 + static_cast<size_t>(s)];
                pk.insert(pk.end(), buf.begin() + static_cast<long>(data), buf.begin() + static_cast<long>(data) + l);
                data += static_cast<size_t>(l);
                if (l < 255) {
                    std::lock_guard<std::mutex> lk(m_);
                    if (n == 0 && pk.size() >= 19 && !std::memcmp(pk.data(), "OpusHead", 8)) {
                        head_ = pk;
                        preSkip = pk[10] | (pk[11] << 8);
                    } else if (n >= 2) {
                        kavl::av::Packet p;
                        p.type = kavl::av::kAudio;
                        p.ptsMs = static_cast<uint32_t>(std::max(0LL, samples - preSkip) / 48);
                        samples += kavl::media::opusSamples(pk);
                        p.data = pk;
                        a_.push_back(std::move(p));
                        st_.audioPackets++;
                        if (a_.size() > 600) a_.pop_front();
                    }
                    n++;
                    pk.clear();
                }
            }
            pos = data;
        }
        buf.erase(buf.begin(), buf.begin() + static_cast<long>(pos));
    }
}
