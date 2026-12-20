// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
#include "video_file.h"
#include "tv_link.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#if defined(__linux__)
#include <sys/wait.h>
#endif

namespace kaalapp {

bool VideoFile::open(const std::string& path, std::string& err) {
    d_ = openVideoDecoder(path, err);
    path_ = path;
    started_ = end_ = false;
    return d_ != nullptr;
}
int VideoFile::width() const { return !d_ ? 0 : d_->rot == 90 || d_->rot == 270 ? d_->h : d_->w; }
int VideoFile::height() const { return !d_ ? 0 : d_->rot == 90 || d_->rot == 270 ? d_->w : d_->h; }
bool VideoFile::next(double t, int w, int h, uint8_t* yuv) {
    if (!d_ || (started_ && cur_.px.empty())) return false;
    if (!started_) {
        started_ = true;
        if (!d_->read(cur_)) { cur_.px.clear(); return false; }
        end_ = !d_->read(ahead_);
    }
    while (!end_ && ahead_.t <= t + 1e-6) { std::swap(cur_, ahead_); end_ = !d_->read(ahead_); }
    if (end_ && t > cur_.t + 0.25) return false;
    fitPicture(cur_.px.data(), cur_.w, cur_.h, (long)cur_.w * 4, d_->rot, w, h, yuv);
    return true;
}
bool VideoFile::rewind() {
    std::string e;
    return open(path_, e);
}

#if defined(__linux__)
// Linux: the user's own ffmpeg (and ffprobe) as programs, which bring their own decoders. Pictures come 20 a second, already upright and at
// most 1024 pixels across.
namespace {
std::string quoted(const std::string& s) {
    std::string o = "'";
    for (char c : s) o += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return o + "'";
}
struct FfmpegDecoder : VideoDecoder {
    FILE* pipe = nullptr;
    long n = 0;
    ~FfmpegDecoder() override { if (pipe) pclose(pipe); }
    bool read(VideoFrame& f) override {
        f.w = w; f.h = h; f.px.resize((size_t)w * h * 4);
        if (!pipe || fread(f.px.data(), 1, f.px.size(), pipe) != f.px.size()) return false;
        f.t = (double)n++ / 20.0;
        return true;
    }
};
}  // namespace
std::unique_ptr<VideoDecoder> openVideoDecoder(const std::string& path, std::string& err) {
    FILE* p = popen(("ffprobe -v error -select_streams v:0 -show_entries stream=width,height:stream_side_data=rotation:format=duration -of default=nw=1 " + quoted(path) + " 2>/dev/null").c_str(), "r");
    if (!p) { err = "Showing a video needs the ffmpeg program. Install it (for example: sudo apt install ffmpeg) and try again."; return nullptr; }
    std::string out;
    char buf[512];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, got);
    const int st = pclose(p);
    int w = 0, h = 0, rot = 0;
    double secs = 0;
    size_t at = 0;
    while (at < out.size()) {
        size_t e = out.find('\n', at);
        if (e == std::string::npos) e = out.size();
        const std::string line = out.substr(at, e - at);
        at = e + 1;
        if (line.rfind("width=", 0) == 0) w = std::atoi(line.c_str() + 6);
        else if (line.rfind("height=", 0) == 0) h = std::atoi(line.c_str() + 7);
        else if (line.rfind("rotation=", 0) == 0) rot = std::atoi(line.c_str() + 9);
        else if (line.rfind("duration=", 0) == 0) secs = std::atof(line.c_str() + 9);
    }
    if (w <= 0 || h <= 0) {
        err = WIFEXITED(st) && WEXITSTATUS(st) == 127 ? "Showing a video needs the ffmpeg program. Install it (for example: sudo apt install ffmpeg) and try again."
                                                       : "This file has no picture, or ffmpeg cannot read it.";
        return nullptr;
    }
    if (std::abs(rot) == 90 || std::abs(rot) == 270) std::swap(w, h);   // ffmpeg stands it upright itself
    const double f = std::min(1.0, 1024.0 / std::max(w, h));
    auto d = std::make_unique<FfmpegDecoder>();
    d->w = std::max(2, (int)std::lround(w * f / 2) * 2);
    d->h = std::max(2, (int)std::lround(h * f / 2) * 2);
    d->seconds = secs;
    const std::string cmd = "ffmpeg -v error -nostdin -i " + quoted(path) + " -an -sn -dn -vf fps=20,scale=" + std::to_string(d->w) + ":" + std::to_string(d->h) +
                            " -pix_fmt bgra -f rawvideo - 2>/dev/null";
    d->pipe = popen(cmd.c_str(), "r");
    if (!d->pipe) { err = "ffmpeg could not be started."; return nullptr; }
    return d;
}
#elif !defined(__APPLE__) && !defined(_WIN32)
std::unique_ptr<VideoDecoder> openVideoDecoder(const std::string&, std::string& err) {
    err = "Videos cannot be read on this system.";
    return nullptr;
}
#endif

}  // namespace kaalapp
