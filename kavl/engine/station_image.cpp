// Copyright (c) 2026 Kristijonas Adomaitis (adswill). All rights reserved.
// Use is governed by the KAVL Source Licence (LICENSE).

// KAVL app: the station and service pictures (station_image.h).
#include "station_image.h"

#include "kavl/kavl_media.h"
#include "kavl/kavl_station.h"
#include "process.h"

#include <dav1d/dav1d.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace {
std::string quote(const std::string& s) { return shellQuote(s); }
uint8_t clamp8(float v) { return static_cast<uint8_t>(std::clamp(v, 0.f, 255.f) + 0.5f); }
}  // namespace

bool encodeStationImage(const std::string& path, std::vector<uint8_t>& av1, std::string& err) {
    static std::atomic<int> counter{0};   // two jobs for the same file never share a temporary file
    if (!std::filesystem::exists(path)) {
        err = "The picture file is not there";
        return false;
    }
    const std::string dir = (std::filesystem::temp_directory_path() / "kavl").string();
    std::filesystem::create_directories(dir);
    const std::string ivf = dir + "/station_image_" + std::to_string(std::hash<std::string>{}(path) & 0xFFFFFF) + "_" + std::to_string(counter++) + ".ivf";
    const std::string vf = "scale=" + std::to_string(kStationImageSize) + ":" + std::to_string(kStationImageSize) +
                           ":force_original_aspect_ratio=increase:flags=lanczos,crop=" + std::to_string(kStationImageSize) + ":" +
                           std::to_string(kStationImageSize) + ",format=yuv420p";
    const std::string ffp = findTool("ffmpeg");
    if (ffp.empty()) {
        err = ffmpegMissingMessage();
        return false;
    }
    const std::string ff = quote(ffp);
    for (int crf : {28, 36, 44, 52, 60, 63}) {   // a higher number = a smaller still
        std::filesystem::remove(ivf);
        const std::string cmd = ff + " -hide_banner -nostats -loglevel error -y -i " + quote(path) + " -frames:v 1 -vf " + quote(vf) +
                                " -c:v libsvtav1 -preset 4 -crf " + std::to_string(crf) + " -g 1 -f ivf " + quote(ivf) + " >" + nullDevice() + " 2>&1";
        if (processRun(cmd) != 0) {
            err = "ffmpeg could not make a still from this picture";
            return false;
        }
        std::vector<kavl::av::Packet> pk;
        if (!kavl::media::readIvf(ivf, pk) || pk.empty()) {
            err = "The encoded still could not be read";
            return false;
        }
        av1 = pk.front().data;
        if (av1.size() <= kStationImageTarget) {
            std::filesystem::remove(ivf);
            return true;
        }
    }
    std::filesystem::remove(ivf);
    err = "The picture is too detailed to send; try a simpler one";
    return av1.size() <= kavl::station::kMaxImage;
}

ImageJob::~ImageJob() {
    if (th_.joinable()) th_.join();
}

void ImageJob::start(const std::string& path) {
    if (busy_) return;
    if (th_.joinable()) th_.join();
    busy_ = true;
    done_ = false;
    th_ = std::thread([this, path] {
        std::vector<uint8_t> av1;
        std::string err;
        if (!encodeStationImage(path, av1, err)) av1.clear();
        {
            std::lock_guard<std::mutex> lk(m_);
            path_ = path;
            av1_ = std::move(av1);
            err_ = err;
        }
        done_ = true;
        busy_ = false;
    });
}

bool ImageJob::take(std::string& path, std::vector<uint8_t>& av1, std::string& err) {
    if (!done_.exchange(false)) return false;
    std::lock_guard<std::mutex> lk(m_);
    path = path_;
    av1 = std::move(av1_);
    err = err_;
    return true;
}

bool decodeStationImage(const std::vector<uint8_t>& av1, int& w, int& h, std::vector<uint8_t>& rgba) {
    if (av1.empty()) return false;
    Dav1dSettings s;
    dav1d_default_settings(&s);
#if DAV1D_API_VERSION_MAJOR >= 6   // dav1d 1.0 and later
    s.n_threads = 1;
    s.max_frame_delay = 1;
#else                              // dav1d 0.9 (Ubuntu 22.04)
    s.n_frame_threads = 1;
    s.n_tile_threads = 1;
#endif
    Dav1dContext* dec = nullptr;
    if (dav1d_open(&dec, &s) != 0) return false;
    Dav1dData data{};
    uint8_t* buf = dav1d_data_create(&data, av1.size());
    bool ok = false;
    if (buf) {
        std::memcpy(buf, av1.data(), av1.size());
        Dav1dPicture p{};
        int r = 0;
        for (int tries = 0; tries < 100 && !ok; tries++) {
            if (data.sz > 0) r = dav1d_send_data(dec, &data);
            const int g = dav1d_get_picture(dec, &p);
            if (g == 0) {
                ok = p.p.layout == DAV1D_PIXEL_LAYOUT_I420 && p.p.bpc == 8;
                if (ok) {
                    w = p.p.w;
                    h = p.p.h;
                    rgba.assign(static_cast<size_t>(w) * h * 4, 255);
                    for (int y = 0; y < h; y++)
                        for (int x = 0; x < w; x++) {   // BT.709, limited range, as the encoder writes
                            const float Y = static_cast<const uint8_t*>(p.data[0])[static_cast<ptrdiff_t>(y) * p.stride[0] + x] - 16.f;
                            const float U = static_cast<const uint8_t*>(p.data[1])[static_cast<ptrdiff_t>(y / 2) * p.stride[1] + x / 2] - 128.f;
                            const float V = static_cast<const uint8_t*>(p.data[2])[static_cast<ptrdiff_t>(y / 2) * p.stride[1] + x / 2] - 128.f;
                            uint8_t* o = &rgba[(static_cast<size_t>(y) * w + x) * 4];
                            o[0] = clamp8(1.164f * Y + 1.793f * V);
                            o[1] = clamp8(1.164f * Y - 0.213f * U - 0.533f * V);
                            o[2] = clamp8(1.164f * Y + 2.112f * U);
                        }
                }
                dav1d_picture_unref(&p);
                break;
            }
            if (g != DAV1D_ERR(EAGAIN) || (r != 0 && r != DAV1D_ERR(EAGAIN))) break;
        }
        if (data.sz > 0) dav1d_data_unref(&data);
    }
    dav1d_close(&dec);
    return ok;
}
