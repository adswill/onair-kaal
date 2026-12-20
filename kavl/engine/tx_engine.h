// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app transmit engine.
//   prepare(): encodes a video file for a profile with the ffmpeg command-line tool (picture size and frame rate of the profile, AV1 at the profile's
//              video budget: SVT-AV1 preset 2, preset 5 for 4K, key frame every 4 s; Opus 112 kbit/s stereo), in the background, with progress.
//   start():   modulates the programme as a stream (pulse shaping with one frame of overlap) into an IqSink (iq_sink.h); a sink that is written once
//              (a file, memory) gets the programme once, else it loops seamlessly. KAAL's radios take the IQ from the sink.
// Transmitting is never refused here: the app shows a reminder about licences and band plans, the operator decides.
#pragma once
#include <cstdint>
#include "kavl/kavl_av.h"
#include "kavl/kavl_phy.h"
#include "kavl/kavl_station.h"
#include "live_feed.h"
#include "iq_sink.h"
#include "process.h"

#include <memory>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// The length of a media file in seconds (ffprobe), 0 when unknown.
double probeMediaDuration(const std::string& path);

class TxEngine {
public:
    ~TxEngine();
    // encoding
    // fecIdx: erasure protection (kavl_fec.h); overlay: the callsign image (callsign.h), overlaySig what it shows (an encode must match it)
    // One path = one service; several = one service each (at most kMaxServices), the bit rate shared out evenly (kavl_station.h serviceVideoKbps).
    void prepare(const std::vector<std::string>& videoPaths, int profile, int fecIdx = 0, const std::string& overlay = "", const std::string& overlaySig = "");
    void prepare(const std::string& videoPath, int profile, int fecIdx = 0, const std::string& overlay = "", const std::string& overlaySig = "") {
        prepare(std::vector<std::string>{videoPath}, profile, fecIdx, overlay, overlaySig);
    }
    const std::string& overlaySignature() const { return overlaySig_; }
    bool preparing() const { return preparing_; }
    bool ready() const { return ready_; }
    float progress() const { return progress_; }
    std::string prepareMessage();

    // transmitting
    struct Dest {
        double freqHz = 433e6;
        std::shared_ptr<IqSink> sink;   // where the IQ goes (required)
        bool invert = false;            // mirror the spectrum (a converter with its LO above the signal turns it back)
        bool lowDelay = false;          // live: the key frames come every second on every profile, and the sink is kept two frames ahead, not three seconds
    };
    bool start(const Dest& d);
    // For tests and tools: use packets that are already encoded (video / sound units with their times) instead of prepare().
    void loadProgramme(int profile, int fecIdx, std::vector<kavl::av::Packet> video, std::vector<kavl::av::Packet> audio);
    // Live: camera (or the test pattern, camera < 0) and microphone (-1 = none) encoded in real time for the profile while transmitting.
    bool startLive(const Dest& d, int profile, int fecIdx, int camera, int mic, int fps, const std::string& overlay = "");
    // Live from a video file: ffmpeg reads it at its own speed and encodes as it goes, so the sending starts at once (nothing is encoded first). loop off: the
    // run ends (the sink closes) once the file is out.
    bool startLiveFile(const Dest& d, int profile, int fecIdx, const std::string& file, bool loop);
    bool live() const { return live_; }
    LiveFeed::Status liveStatus() { return feed_.status(); }
    std::string liveError() { return feed_.error(); }
    // What the station says about itself (kavl_station.h), sent from the next start on; an empty name sends nothing. Live sends one service.
    void setStation(const kavl::station::StationInfo& s) {
        std::lock_guard<std::mutex> lk(idMtx_);
        station_ = s;
    }
    void stop();
    bool running() const { return running_; }
    // The callsign sent in the frame headers (station ID, kavl_phy.h); takes effect from the next frame, "" sends none.
    void setStationId(const std::string& callsign) {
        std::lock_guard<std::mutex> lk(idMtx_);
        stationId_ = callsign;
    }
    struct Status {
        double seconds = 0, programmeSec = 0, sampleRate = 0, payloadMbps = 0;
        long frames = 0, underruns = 0, loops = 0;
        std::string message;
    };
    Status status();
    int profile() const { return profile_; }
    int fec() const { return fec_; }

private:
    void encodeJob(std::vector<std::string> paths, int profile, int fecIdx, std::string overlay);
    std::string overlaySig_;
    void modulateLoop(Dest d);
    bool startLiveFeed(const Dest& d, int profile, int fecIdx, int camera, int mic, int fps, const std::string& overlay, const std::string& file, bool loop);

    std::thread prepTh_, txTh_;
    std::atomic<double> freqHz_{433e6};
    std::atomic<bool> preparing_{false}, ready_{false}, running_{false}, quit_{false};
    std::atomic<float> progress_{0};
    std::mutex msgMtx_;
    std::string prepMsg_;
    int profile_ = 4, fec_ = 0;
    struct Svc {   // one encoded service of a file programme
        std::vector<kavl::av::Packet> vids, auds;
        std::vector<uint8_t> opusHead;
        double programmeMs = 0;
    };
    std::vector<Svc> svcs_;
    std::vector<uint8_t> opusHead_;   // live
    double programmeMs_ = 0;

    std::mutex stMtx_;
    std::mutex idMtx_;
    std::string stationId_;
    kavl::station::StationInfo station_;
    Status st_;
    LiveFeed feed_;
    std::atomic<bool> live_{false};
};
