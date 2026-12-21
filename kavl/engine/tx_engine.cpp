// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app transmit engine (tx_engine.h).
#include "tx_engine.h"
#include "kava_sound.h"
#include "kavl/kavl_media.h"
#include "kavl/kavl_resampler.h"

#include <chrono>
#include <deque>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

double probeMediaDuration(const std::string& path) {
    const std::string probe = findTool("ffprobe");
    if (probe.empty()) return 0;
    const std::string cmd = shellQuote(probe) + " -v error -show_entries format=duration -of default=nw=1:nk=1 " + shellQuote(path);
    FILE* p = processOpen(cmd);
    if (!p) return 0;
    char buf[64] = {};
    const bool ok = std::fgets(buf, sizeof(buf), p) != nullptr;
    processClose(p);
    return ok ? std::atof(buf) : 0;
}

namespace {

// the output sample rate: the sink's own
double txRate(const TxEngine::Dest& d, double symRate) { return d.sink ? d.sink->rate() : kavl::kSps * symRate; }

}  // namespace

TxEngine::~TxEngine() {
    stop();
    quit_ = true;
    if (prepTh_.joinable()) prepTh_.join();
}

std::string TxEngine::prepareMessage() {
    std::lock_guard<std::mutex> lk(msgMtx_);
    return prepMsg_;
}

void TxEngine::prepare(const std::vector<std::string>& videoPaths, int profile, int fecIdx, const std::string& overlay, const std::string& overlaySig) {
    if (preparing_ || running_ || videoPaths.empty()) return;
    if (prepTh_.joinable()) prepTh_.join();
    ready_ = false;
    progress_ = 0;
    preparing_ = true;
    profile_ = profile;
    fec_ = fecIdx;
    overlaySig_ = overlaySig;
    std::vector<std::string> paths = videoPaths;
    if (paths.size() > static_cast<size_t>(kavl::station::kMaxServices)) paths.resize(kavl::station::kMaxServices);
    prepTh_ = std::thread([this, paths, profile, fecIdx, overlay] { encodeJob(paths, profile, fecIdx, overlay); });
}

void TxEngine::encodeJob(std::vector<std::string> paths, int profile, int fecIdx, std::string overlay) {
    auto say = [&](const std::string& m) {
        std::lock_guard<std::mutex> lk(msgMtx_);
        prepMsg_ = m;
    };
    const kavl::VideoProfile& vp = kavl::videoProfile(profile);
    const int nsv = static_cast<int>(paths.size());
    // the services share the signal: the video and sound of one service are 1/n of what a single service has, the sound stays as it is
    const int kbps = kavl::station::serviceVideoKbps(kavl::videoKbps(vp, fecIdx), vp.kavaKbit > 0 ? vp.kavaKbit : vp.soundKbps, nsv);
    const std::string dir = (std::filesystem::temp_directory_path() / "kavl").string();
    std::filesystem::create_directories(dir);
    const std::string ffp = findTool("ffmpeg");
    if (ffp.empty()) {
        say(ffmpegMissingMessage());
        preparing_ = false;
        return;
    }
    const std::string ff = shellQuote(ffp);
    const int preset = vp.width > 2560 ? 5 : 2;
    char vf[256];
    std::snprintf(vf, sizeof(vf), "scale=%d:%d:force_original_aspect_ratio=decrease:flags=lanczos,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,fps=%d,format=yuv420p", vp.width,
                  vp.height, vp.width, vp.height, vp.fps);
    std::vector<Svc> out(static_cast<size_t>(nsv));
    for (int si = 0; si < nsv; si++) {
        const std::string& path = paths[static_cast<size_t>(si)];
        Svc& sv = out[static_cast<size_t>(si)];
        const std::string tag = si == 0 ? "" : "_" + std::to_string(si);
        const std::string mkv = dir + "/programme" + tag + ".mkv", ivf = dir + "/programme" + tag + ".ivf", ogg = dir + "/programme" + tag + ".ogg";
        const double dur = probeMediaDuration(path);
        // the callsign laid over the picture: a second input and a filter graph instead of -vf
        const std::string video = overlay.empty()
                                      ? " -vf " + shellQuote(vf)
                                      : " -f rawvideo -pix_fmt rgba -video_size " + std::to_string(vp.width) + "x" + std::to_string(vp.height) + " -i " + shellQuote(overlay) +
                                            " -filter_complex " + shellQuote(std::string("[0:v]") + vf + "[base];[base][1:v]overlay=0:0:format=auto,format=yuv420p[v]") +
                                            " -map " + shellQuote("[v]") + " -map " + shellQuote("0:a?");
        // two passes (the first only measures): the bit rate lands on the budget and the bits go where the picture needs them; key frames 4 x keySec
        // seconds apart (8 s, 16 s at 360p)
        const std::string passLog = shellQuote(dir + "/pass" + tag);
        const std::string enc1 = ff + " -hide_banner -nostats -loglevel error -y -i " + shellQuote(path) + video + " -an -c:v libsvtav1 -preset " + std::to_string(preset) +
                                 " -b:v " + std::to_string(kbps) + "k -bufsize " + std::to_string(kbps * 3 / 2) + "k -g " + std::to_string(vp.fps * 4 * vp.keySec) +
                                 " -svtav1-params lp=6:rc=1:tune=0 -pass 1 -passlogfile " + passLog + " -progress pipe:1 -f null " + std::string(nullDevice()) + " 2>&1";
        const std::string cmd = ff + " -hide_banner -nostats -loglevel error -y -i " + shellQuote(path) + video + " -c:v libsvtav1 -preset " +
                                std::to_string(preset) + " -b:v " + std::to_string(kbps) + "k -bufsize " + std::to_string(kbps * 3 / 2) + "k -g " +
                                std::to_string(vp.fps * 4 * vp.keySec) + " -svtav1-params lp=6:rc=1:tune=0 -pass 2 -passlogfile " + passLog + " " +
                                (vp.kavaKbit > 0 ? std::string("-an")   // KAVA sound: made below from the file's own sound
                                                 : "-c:a libopus -b:a " + std::to_string(vp.soundKbps) + "k -ac " + std::to_string(vp.soundChannels) +
                                                       " -frame_duration " + std::to_string(vp.soundFrameMs) + " -ar 48000") +
                                " -progress pipe:1 " + shellQuote(mkv) + " 2>&1";
        say("Encoding " + std::filesystem::path(path).filename().string() + " for " + vp.name + " (AV1 " + std::to_string(kbps) + " kbit/s" +
            (nsv > 1 ? ", service " + std::to_string(si + 1) + " of " + std::to_string(nsv) : std::string()) + ")...");
        float passBase = 0.f;
        const float passScale = 0.5f;
        std::string errors;
        FILE* p = processOpen(enc1);
        bool done = false;
        for (int pass = 1; p && pass <= 2; pass++) {
            char line[512];
            while (std::fgets(line, sizeof(line), p)) {
                if (quit_) break;
                if (!std::strncmp(line, "out_time_us=", 12) && dur > 0)
                    progress_ = std::min(0.99f, (static_cast<float>(si) + passBase + passScale * std::min(1.f, static_cast<float>(std::atof(line + 12) / 1e6 / dur))) /
                                                    static_cast<float>(nsv));
                else if (std::strncmp(line, "frame=", 6) && std::strncmp(line, "fps=", 4) && std::strchr(line, '=') == nullptr) errors += line;
            }
            const int rc = processClose(p);
            p = nullptr;
            if (rc != 0 || quit_) {
                say("Encoding failed: " + (errors.empty() ? std::string("ffmpeg returned an error") : errors.substr(0, 300)));
                preparing_ = false;
                return;
            }
            if (pass == 1) {
                passBase = 0.5f;
                p = processOpen(cmd);
                if (!p) break;
            } else {
                done = true;
            }
        }
        if (!done) {
            say(ffmpegMissingMessage());
            preparing_ = false;
            return;
        }
        const std::string split1 = ff + " -hide_banner -loglevel error -y -i " + shellQuote(mkv) + " -map 0:v -c copy -f ivf " + shellQuote(ivf);
        const std::string split2 = ff + " -hide_banner -loglevel error -y -i " + shellQuote(mkv) + " -map 0:a? -c copy -f ogg " + shellQuote(ogg);
        processRun(split1);
        processRun(split2);
        if (!kavl::media::readIvf(ivf, sv.vids) || sv.vids.empty()) {
            say("The encoded video could not be read");
            preparing_ = false;
            return;
        }
        if (vp.kavaKbit > 0) {   // the sound as 48 kHz stereo floats, then KAVA
            const std::string pcm = dir + "/programme" + tag + ".f32";
            std::filesystem::remove(pcm);
            const std::string a = ff + " -hide_banner -loglevel error -y -i " + shellQuote(path) + " -map 0:a:0? -vn -ac 2 -ar 48000 -c:a pcm_f32le -f f32le " + shellQuote(pcm);
            processRun(a);
            std::string err;
            if (std::filesystem::exists(pcm) && std::filesystem::file_size(pcm) > 0) {
                if (kavasound::encodeFile(pcm, vp.kavaKbit, sv.auds, err)) sv.opusHead = kavasound::config(vp.kavaKbit);
                else say("Sound left out: " + err);
            }
            std::filesystem::remove(pcm);
        } else
            kavl::media::readOggOpus(ogg, sv.opusHead, sv.auds);   // no sound is fine
        sv.programmeMs = sv.vids.back().ptsMs + 1000.0 / vp.fps;
    }
    svcs_ = std::move(out);
    programmeMs_ = 0;
    for (const auto& sv : svcs_) programmeMs_ = std::max(programmeMs_, sv.programmeMs);
    const Svc& s0 = svcs_[0];
    double vBytes = 0;
    for (const auto& v : s0.vids) vBytes += static_cast<double>(v.data.size());
    char m[256];
    std::snprintf(m, sizeof(m), "Ready: %s, %.1f s, %s video %.0f kbit/s, %s", vp.name, s0.programmeMs / 1000.0, nsv > 1 ? (std::to_string(nsv) + " services,").c_str() : "",
                  vBytes * 8 / (s0.programmeMs / 1000.0) / 1e3,
                  s0.auds.empty()      ? "no sound"
                  : vp.kavaKbit > 0 ? (std::string("KAVA stereo ") + std::to_string(vp.kavaKbit) + " kbit/s").c_str()
                                    : (std::string("Opus ") + (vp.soundChannels == 1 ? "mono " : "stereo ") + std::to_string(vp.soundKbps) + " kbit/s").c_str());
    say(m);
    progress_ = 1;
    ready_ = true;
    preparing_ = false;
}

bool TxEngine::startLive(const Dest& d, int profile, int fecIdx, int camera, int mic, int fps, const std::string& overlay) {
    return startLiveFeed(d, profile, fecIdx, camera, mic, fps, overlay, "", false);
}

bool TxEngine::startLiveFile(const Dest& d, int profile, int fecIdx, const std::string& file, bool loop) {
    return startLiveFeed(d, profile, fecIdx, -1, -1, 1000, "", file, loop);
}

bool TxEngine::startLiveFeed(const Dest& d, int profile, int fecIdx, int camera, int mic, int fps, const std::string& overlay, const std::string& file, bool loop) {
    stop();
    profile_ = profile;
    fec_ = fecIdx;
    const kavl::VideoProfile& vp = kavl::videoProfile(profile);
    // real-time AV1 is less efficient than the slow file encodes: the same budget, a softer picture
    LiveEncode enc;
    // longer groups cost fewer key-frame bits: measured +3..4 VMAF at 720p30 (tune-in takes up to that long). The narrow profiles (135 and 250 kbit/s video) live:
    // a key frame every second ate a big share of the bits, 4 s measured VMAF +17 (720p30 135 kbit/s, moving picture) and +13 (1080p30 250 kbit/s) at the same
    // bit rate and 5..20 % less CPU; a receiver tunes in within 4 s (2 s on average) and a lost frame heals at the next key frame
    enc.keySec = d.lowDelay ? (vp.kavaKbit > 0 ? 4 : 1) : vp.height <= 360 ? 6 : 4;
    enc.soundKbps = vp.soundKbps;
    enc.soundChannels = vp.soundChannels;
    enc.soundFrameMs = vp.soundFrameMs;
    enc.kavaKbit = vp.kavaKbit;
    enc.lowDelay = d.lowDelay;
    enc.airSec = kavl::frameSeconds(vp);
    // low delay: the rate controller overshoots its target (measured +10..20 % on a busy picture with a key frame every second), and a signal that
    // carries less than the encoder makes grows its queue without end: 10 % of the budget stays unused, the queue guard below catches the rest
    const int videoKb = d.lowDelay ? kavl::videoKbps(vp, fecIdx) * 9 / 10 : kavl::videoKbps(vp, fecIdx);
    const bool fed = file.empty() ? feed_.start(camera, mic, vp.width, vp.height, std::min(vp.fps, fps), videoKb, enc, overlay)
                                  : feed_.startFile(file, loop, true, vp.width, vp.height, vp.fps, videoKb, enc, overlay);
    if (!fed) {
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.message = feed_.error();
        return false;
    }
    live_ = true;
    programmeMs_ = 0;
    opusHead_.clear();
    if (!start(d)) {
        feed_.stop();
        live_ = false;
        return false;
    }
    return true;
}

bool TxEngine::start(const Dest& d) {
    if (!live_) stop();
    if (!ready_ && !live_) return false;
    quit_ = false;
    {
        std::lock_guard<std::mutex> sl(stMtx_);
        st_ = Status();
    }
    const kavl::VideoProfile& vp = kavl::videoProfile(profile_);
    const double rate = txRate(d, vp.symRate);
    freqHz_ = d.freqHz;
    if (!d.sink) {
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.message = "No IQ output";
        return false;
    }
    {
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.sampleRate = rate;
        st_.payloadMbps = kavl::netBitRate(*kavl::modcod(vp.modcod), vp.symRate) / 1e6;
        st_.programmeSec = programmeMs_ / 1000.0;
        st_.message = (live_ ? "Live, sending to " : "Sending to ") + d.sink->describe();
    }
    running_ = true;
    txTh_ = std::thread([this, d] { modulateLoop(d); });
    return true;
}

void TxEngine::loadProgramme(int profile, int fecIdx, std::vector<kavl::av::Packet> video, std::vector<kavl::av::Packet> audio) {
    profile_ = profile;
    fec_ = fecIdx;
    Svc sv;
    sv.vids = std::move(video);
    sv.auds = std::move(audio);
    uint32_t end = 0;
    for (const auto* v : {&sv.vids, &sv.auds})
        if (!v->empty()) end = std::max(end, v->back().ptsMs);
    sv.programmeMs = end + 100.0;
    programmeMs_ = sv.programmeMs;
    svcs_.clear();
    svcs_.push_back(std::move(sv));
    opusHead_.clear();
    ready_ = true;
}

void TxEngine::stop() {
    quit_ = true;
    if (txTh_.joinable()) txTh_.join();
    feed_.stop();
    live_ = false;
    running_ = false;
    quit_ = false;
}

TxEngine::Status TxEngine::status() {
    std::lock_guard<std::mutex> sl(stMtx_);
    return st_;
}

void TxEngine::modulateLoop(Dest d) {
    const kavl::VideoProfile& vp = kavl::videoProfile(profile_);
    const kavl::Modcod& mc = *kavl::modcod(vp.modcod);
    const double r4 = kavl::kSps * vp.symRate;
    const double rate = txRate(d, vp.symRate);
    const bool resample = std::abs(rate - r4) > 0.5;
    kavl::Resampler up;
    if (resample) up.configure(r4, rate);
    IqSink* sink = d.sink.get();
    const bool once = sink && sink->once();   // a file holds the programme once; a radio, a pipe or a port repeat it
    if (sink) {
        {
            std::lock_guard<std::mutex> sl(stMtx_);
            if (!sink->once() && d.sink->describe().rfind("port", 0) == 0) st_.message = "Waiting for a connection on " + sink->describe();
        }
        std::string err;
        if (!sink->open(quit_, err)) {
            std::lock_guard<std::mutex> sl(stMtx_);
            st_.message = quit_ ? "Stopped" : err;
            running_ = false;
            return;
        }
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.message = (live_ ? "Live, sending to " : "Sending to ") + sink->describe();
    }
    long long sinkSamples = 0;
    const double frameMs = kavl::frameSeconds(vp) * 1000.0;
    const double leadMs = std::max(3000.0, 3.0 * frameMs);   // 3 s ahead (3 frames on the narrow profiles): a protection group must arrive whole
    const int H = kavl::kRrcSpan / 2 + 2;   // symbols of overlap on each side for the pulse shaping
    kavl::av::Muxer mux(mc, fec_);
    kavl::station::StationInfo si;
    {
        std::lock_guard<std::mutex> lk(idMtx_);
        si = station_;
    }
    const bool announce = !si.name.empty();
    if (announce) si.services.resize(live_ ? 1 : std::max<size_t>(1, svcs_.size()));   // live is one service: the camera or the test pattern; a file has one per encoded video
    kavl::station::Announcer ann(si);
    kavl::Transmitter tx(mc.id);
    std::vector<kavl::cf> prev(static_cast<size_t>(H), kavl::cf(0, 0)), cur, next;
    // file programme: each service has its own cursors and its own continuous time line (the offset of the current loop of its programme)
    const size_t nsv = live_ ? 0 : svcs_.size();
    std::vector<size_t> vi(nsv, 0), ai(nsv, 0);
    std::vector<double> base(nsv, 0);
    std::vector<uint32_t> cfgAt(nsv, 0);
    auto allSent = [&] {
        for (size_t k = 0; k < nsv; k++)
            if (vi[k] < svcs_[k].vids.size() || ai[k] < svcs_[k].auds.size()) return false;
        return true;
    };
    uint32_t nextCfg = 0;
    long n = 0;
    int seq = 0;
    long loops = 0;
    int tailFrames = 0;
    std::deque<kavl::av::Packet> liveV, liveA;
    std::deque<int64_t> liveWall;   // when each live video unit left the encoder
    bool feedDone = false;          // a video file that is not looped was encoded to its end and every packet of it went into a frame
    auto lastClock = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto stationIdFor = [&](int s) {
        std::lock_guard<std::mutex> lk(idMtx_);
        return kavl::stationIdSlice(stationId_, s);
    };
    auto announceNow = [&] {   // station information, once per frame, on the stream's own clock
        if (announce)
            for (const auto& p : ann.poll(static_cast<int64_t>(n * frameMs))) mux.push(p);
    };
    auto makeFrame = [&]() {
        if (live_) {   // everything that arrived goes out at once, in time order; padding when nothing is waiting
            std::vector<kavl::av::Packet> v, a;
            std::vector<int64_t> wall;
            const bool over = feed_.ended();   // asked before take(): everything the encoder made is then in what take() hands out
            feed_.take(v, a, opusHead_, &wall);
            if (over) feedDone = true;
            for (auto& p : v) liveV.push_back(std::move(p));
            for (auto w : wall) liveWall.push_back(w);
            if (d.lowDelay) {   // the encoder made more than the signal carries (a rate controller overshoots on a busy picture): the delay would grow without end
                // (the mux below takes no more than two frames at a time). Past the limit the pictures before the newest key frame are not sent: a short
                // freeze, then the live picture again.
                const double limitMs = 600.0 + 2.0 * frameMs;
                if (liveV.size() > 1 && liveV.back().ptsMs - liveV.front().ptsMs > limitMs) {
                    size_t k = liveV.size();
                    while (k > 0 && !liveV[k - 1].key) k--;
                    if (k > 1) {
                        liveV.erase(liveV.begin(), liveV.begin() + static_cast<long>(k - 1));
                        const size_t drop = std::min(k - 1, liveWall.size());
                        liveWall.erase(liveWall.begin(), liveWall.begin() + static_cast<long>(drop));
                    }
                }
            }
            for (auto& p : a) liveA.push_back(std::move(p));
            while (!liveV.empty() || !liveA.empty()) {
                const bool tv = liveA.empty() || (!liveV.empty() && liveV.front().ptsMs <= liveA.front().ptsMs);
                if (d.lowDelay && static_cast<int>(mux.pending()) > 2 * kavl::framePayloadBytes(mc)) break;   // enough for the next two frames: the rest waits in liveV
                kavl::av::Packet p = std::move(tv ? liveV.front() : liveA.front());
                (tv ? liveV : liveA).pop_front();
                int64_t wallMs = 0;
                if (tv && !liveWall.empty()) {
                    wallMs = liveWall.front();
                    liveWall.pop_front();
                }
                if (!opusHead_.empty() && p.ptsMs >= nextCfg) {
                    kavl::av::Packet c;
                    c.type = kavl::av::kAudioConfig;
                    c.ptsMs = p.ptsMs;
                    c.data = opusHead_;
                    mux.push(c);
                    nextCfg = p.ptsMs + kavl::av::kConfigEveryMs;
                }
                mux.push(p);
                if (tv && wallMs && std::chrono::steady_clock::now() - lastClock > std::chrono::milliseconds(kavl::av::kClockEveryMs)) {   // the clock, every kClockEveryMs
                    mux.push(kavl::av::clockPacket(p.ptsMs, wallMs));
                    lastClock = std::chrono::steady_clock::now();
                }
            }
            announceNow();
            const auto pay = mux.takeFrame(!mux.frameReady());
            kavl::Header h;
            h.modcod = mc.id;
            h.fec = fec_;
            h.seq = seq++ & 0xFFFF;
            h.id = stationIdFor(h.seq);
            n++;
            return kavl::frameSymbols(mc, h, pay.data());
        }
        announceNow();
        const double due = n * frameMs + leadMs;
        while (!mux.frameReady()) {
            // the next packet of all services by time (video before sound at the same time); a service that has run out starts again on its own time line
            int best = -1;
            bool bestVideo = false;
            double bestPts = 0;
            for (size_t k = 0; k < nsv; k++) {
                const Svc& S = svcs_[k];
                if (vi[k] >= S.vids.size() && ai[k] >= S.auds.size()) {   // a file holds the programme once
                    if (once) continue;
                    vi[k] = ai[k] = 0;
                    base[k] += S.programmeMs;
                    if (k == 0) loops++;
                }
                const bool tv = ai[k] >= S.auds.size() || (vi[k] < S.vids.size() && S.vids[vi[k]].ptsMs <= S.auds[ai[k]].ptsMs);
                const double pts = (tv ? S.vids[vi[k]].ptsMs : S.auds[ai[k]].ptsMs) + base[k];
                if (best < 0 || pts < bestPts) best = static_cast<int>(k), bestVideo = tv, bestPts = pts;
            }
            if (best < 0 || bestPts > due) break;
            const size_t k = static_cast<size_t>(best);
            const Svc& S = svcs_[k];
            kavl::av::Packet p = bestVideo ? S.vids[vi[k]] : S.auds[ai[k]];
            p.ptsMs = static_cast<uint32_t>(p.ptsMs + base[k]);
            p.stream = static_cast<uint8_t>(k);
            if (!S.opusHead.empty() && p.ptsMs >= cfgAt[k]) {
                kavl::av::Packet c;
                c.type = kavl::av::kAudioConfig;
                c.stream = p.stream;
                c.ptsMs = p.ptsMs;
                c.data = S.opusHead;
                mux.push(c);
                cfgAt[k] = p.ptsMs + kavl::av::kConfigEveryMs;
            }
            mux.push(p);
            (bestVideo ? vi[k] : ai[k])++;
        }
        const auto pay = mux.takeFrame(!mux.frameReady());
        kavl::Header h;
        h.modcod = mc.id;
        h.fec = fec_;
        h.seq = seq++ & 0xFFFF;
        h.id = stationIdFor(h.seq);
        n++;
        return kavl::frameSymbols(mc, h, pay.data());
    };
    cur = makeFrame();
    const auto t0 = std::chrono::steady_clock::now();
    while (!quit_) {
        next = makeFrame();
        const std::vector<kavl::cf>& after = next;   // its first H symbols: the preamble
        // pulse shaping of the current frame with H symbols of the previous and the next one around it
        std::vector<kavl::cf> win;
        win.reserve(cur.size() + 2 * static_cast<size_t>(H));
        win.insert(win.end(), prev.end() - H, prev.end());
        win.insert(win.end(), cur.begin(), cur.end());
        win.insert(win.end(), after.begin(), after.begin() + H);
        const auto shaped = kavl::Transmitter::shape(win);
        std::vector<kavl::cf> iq(shaped.begin() + static_cast<long>(H) * kavl::kSps, shaped.begin() + static_cast<long>(H + cur.size()) * kavl::kSps);
        std::vector<kavl::cf> out;
        if (resample) up.process(iq.data(), iq.size(), out);
        else out.swap(iq);
        if (sink) {
            if (!sink->write(out.data(), out.size(), d.invert)) {
                std::lock_guard<std::mutex> sl(stMtx_);
                if (!quit_) st_.message = "The other end closed the connection";
                quit_ = true;
            }
            sinkSamples += static_cast<long long>(out.size());
            if (live_) std::this_thread::sleep_until(t0 + std::chrono::microseconds(static_cast<long long>(std::max(0.0, n - (d.lowDelay ? 2.0 : 0.0)) * frameMs * 1000.0)));
            if (live_ && once && feedDone && liveV.empty() && liveA.empty() && !mux.pending() && ++tailFrames > 2) quit_ = true;
            else if (sink->realtime()) std::this_thread::sleep_until(t0 + std::chrono::microseconds(static_cast<long long>(std::max(0.0, static_cast<double>(sinkSamples) / rate - 0.3) * 1e6)));
            if (!live_ && once && allSent() && !mux.pending() && ++tailFrames > 2) quit_ = true;
        }
        prev.swap(cur);
        cur.swap(next);
        std::lock_guard<std::mutex> sl(stMtx_);
        st_.frames = n;
        st_.loops = loops;
        st_.seconds = static_cast<double>(sinkSamples) / rate;
    }
    if (sink) {
        sink->close();
        std::lock_guard<std::mutex> sl(stMtx_);
        if (once) st_.message = "Written: " + sink->describe();
    }
    running_ = false;
}
