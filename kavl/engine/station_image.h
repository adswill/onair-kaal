// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: the station and service pictures. encodeStationImage makes a 128x128 AV1 still from any picture file with the ffmpeg command-line tool
// (SVT-AV1; the quality is lowered until the still is at most kTargetBytes, the receiver keeps at most kavl::station::kMaxImage); decodeStationImage
// turns such a still back into RGBA pixels with dav1d (the screen uploads them as a texture).
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

constexpr int kStationImageSize = 128;
constexpr size_t kStationImageTarget = 3000;

// The AV1 still (one temporal unit) for the picture file; false with a plain reason in err.
bool encodeStationImage(const std::string& path, std::vector<uint8_t>& av1, std::string& err);
// encodeStationImage in the background (ffmpeg takes a second or two): start() when a picture is chosen, take() each frame until it gives the result.
class ImageJob {
public:
    ~ImageJob();
    void start(const std::string& path);   // does nothing while a job is running
    bool busy() const { return busy_; }
    // The finished job's picture file, still and reason (empty when it worked); true once per job.
    bool take(std::string& path, std::vector<uint8_t>& av1, std::string& err);
private:
    std::thread th_;
    std::atomic<bool> busy_{false}, done_{false};
    std::mutex m_;
    std::string path_, err_;
    std::vector<uint8_t> av1_;
};

// RGBA, kStationImageSize x kStationImageSize (or what the stream says), from the AV1 still.
bool decodeStationImage(const std::vector<uint8_t>& av1, int& w, int& h, std::vector<uint8_t>& rgba);
