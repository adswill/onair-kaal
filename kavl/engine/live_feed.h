// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: live programme. The ffmpeg program captures a camera and a microphone (macOS AVFoundation), or makes a test pattern with a tone, and
// encodes AV1 (SVT-AV1, low delay, constant bit rate) and Opus in real time into two pipes; this reads them as they come (IVF and Ogg streams)
// and hands out packets with their times. ffmpeg is a separate program (LGPL, bundled in KAVL.app; it is not part of KAVL).
#pragma once
#include <cstdint>
#include "kavl/kavl_av.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "process.h"

struct CaptureDevice {
    int index = 0;
    std::string name;
};
// The cameras and microphones AVFoundation offers (asks ffmpeg).
void listCaptureDevices(std::vector<CaptureDevice>& cameras, std::vector<CaptureDevice>& microphones);

// how the live programme is encoded beyond picture and rate (from the profile, kavl_phy.h)
struct LiveEncode {
    int keySec = 1;          // a key frame this often
    int soundKbps = 112;     // Opus
    int soundChannels = 2;
    int soundFrameMs = 20;
    int kavaKbit = 0;        // > 0: KAVA sound (kava_sound.h) instead of Opus
    bool lowDelay = false;   // live with as little delay as possible: a key frame may take 0.3 s of air time at most, and a long air frame gets extra key frames at the start
    double airSec = 0;       // the air time of one PHY frame (lowDelay)
};

class LiveFeed {
public:
    ~LiveFeed() { stop(); }
    // camera < 0: a test pattern with a 1 kHz tone (no camera needed). mic < 0: no sound from the camera side (the test pattern has its tone).
    // overlay: a raw RGBA image of width x height laid over the picture (the callsign, callsign.h); empty = none
    bool start(int camera, int mic, int width, int height, int fps, int videoKbps, const LiveEncode& enc = {}, const std::string& overlay = "");
    // A video file instead of a camera: ffmpeg reads it (at its own speed when realtime, else as fast as it can encode) and the packets come as they are
    // made, so the sending starts at once. loop: the file again and again.
    bool startFile(const std::string& file, bool loop, bool realtime, int width, int height, int fps, int videoKbps, const LiveEncode& enc = {}, const std::string& overlay = "");
    void stop();
    bool running() const { return running_; }
    // a file that is not looped was read to its end and every packet of it is out of the encoder (take() has handed out what is left)
    bool ended() const { return readersLeft_ == 0; }
    std::string error();
    // the packets that arrived since the last call; head = the OpusHead once known; videoWallMs (optional): when each video unit came out of the
    // encoder (ms, Unix time)
    void take(std::vector<kavl::av::Packet>& video, std::vector<kavl::av::Packet>& audio, std::vector<uint8_t>& head,
              std::vector<int64_t>* videoWallMs = nullptr);
    struct Status {
        long videoUnits = 0, audioPackets = 0;
        double fps = 0, kbps = 0;
        int captureW = 0, captureH = 0;   // the camera mode in use (0 for the test pattern)
        double captureFps = 0;
    };
    Status status();

private:
    bool startAny(int camera, int mic, const std::string& file, bool loop, bool realtime, int width, int height, int fps, int videoKbps, const LiveEncode& enc,
                  const std::string& overlay);
    std::atomic<int> readersLeft_{2};
    bool fileMode_ = false;
    void readVideo(int fd);
    void readAudio(int fd);
    void readPcm(int fd, int kavaKbit);   // 48 kHz stereo floats from ffmpeg, made into KAVA packets
    std::atomic<bool> running_{false};
#ifdef _WIN32
    void* proc_ = nullptr;    // ffmpeg
    std::thread wth_;         // waits for its end
#else
    int pid_ = 0;
#endif
    std::thread vth_, ath_, eth_;
    std::mutex m_;
    std::deque<kavl::av::Packet> v_, a_;
    std::deque<int64_t> vWall_;
    std::vector<uint8_t> head_;
    int kavaKbit_ = 0;
    std::string err_;
    Status st_;
    std::deque<std::pair<double, size_t>> win_;   // (seconds, bytes) of the recent video units
};
