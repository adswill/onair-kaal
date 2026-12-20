// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// onair-kaal: the pictures of a video file for KAAN-TV, decoded by the system: AVFoundation on macOS, Media Foundation on Windows, and on
// Linux the ffmpeg program the user has installed. OnAir KAAL ships no video decoder (docs/CODECS.md).
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace kaalapp {

class VideoSource {
public:
    virtual ~VideoSource() {}
    virtual int width() const = 0;    // as it is meant to be seen (a phone video stood upright)
    virtual int height() const = 0;
    // The picture at t seconds from the start, fitted into w x h as YUV 4:2:0 (tv_link.h fitPicture); t only grows until rewind(). false: the
    // video has ended.
    virtual bool next(double t, int w, int h, uint8_t* yuv) = 0;
    virtual bool rewind() = 0;
};

struct VideoFrame { std::vector<uint8_t> px; int w = 0, h = 0; double t = 0; };   // BGRA, top row first, rows w * 4 bytes
struct VideoDecoder {   // one per system
    virtual ~VideoDecoder() {}
    virtual bool read(VideoFrame& f) = 0;   // the next picture in order; false at the end
    int w = 0, h = 0, rot = 0;              // as stored, and the clockwise turn that stands it upright
    double seconds = 0;                     // 0: not known
};
std::unique_ptr<VideoDecoder> openVideoDecoder(const std::string& path, std::string& err);

class VideoFile : public VideoSource {
public:
    bool open(const std::string& path, std::string& err);
    int width() const override;
    int height() const override;
    double seconds() const { return d_ ? d_->seconds : 0; }
    bool next(double t, int w, int h, uint8_t* yuv) override;
    bool rewind() override;
private:
    std::unique_ptr<VideoDecoder> d_;
    std::string path_;
    VideoFrame cur_, ahead_;
    bool started_ = false, end_ = false;
};

}  // namespace kaalapp
