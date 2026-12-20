// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// macOS: the video's pictures through AVFoundation (the system's own decoders), as BGRA.
#include "video_file.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#include <cmath>
#include <cstring>

namespace kaalapp {
namespace {
struct AvfDecoder : VideoDecoder {
    AVAssetReader* reader = nil;
    AVAssetReaderTrackOutput* out = nil;
    ~AvfDecoder() override { [reader cancelReading]; }
    bool read(VideoFrame& f) override {
        @autoreleasepool {
            for (;;) {
                if (reader.status != AVAssetReaderStatusReading) return false;
                CMSampleBufferRef sb = [out copyNextSampleBuffer];
                if (!sb) return false;
                CVImageBufferRef ib = CMSampleBufferGetImageBuffer(sb);
                if (!ib) { CFRelease(sb); continue; }
                f.t = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sb));
                CVPixelBufferLockBaseAddress(ib, kCVPixelBufferLock_ReadOnly);
                const int pw = (int)CVPixelBufferGetWidth(ib), ph = (int)CVPixelBufferGetHeight(ib);
                const size_t bpr = CVPixelBufferGetBytesPerRow(ib);
                const uint8_t* base = (const uint8_t*)CVPixelBufferGetBaseAddress(ib);
                f.w = pw; f.h = ph;
                f.px.resize((size_t)pw * ph * 4);
                if (base) for (int y = 0; y < ph; y++) std::memcpy(&f.px[(size_t)y * pw * 4], base + (size_t)y * bpr, (size_t)pw * 4);
                CVPixelBufferUnlockBaseAddress(ib, kCVPixelBufferLock_ReadOnly);
                CFRelease(sb);
                return base != nullptr;
            }
        }
    }
};
}  // namespace

std::unique_ptr<VideoDecoder> openVideoDecoder(const std::string& path, std::string& err) {
    @autoreleasepool {
        NSString* p = [NSString stringWithUTF8String:path.c_str()];
        if (!p || ![[NSFileManager defaultManager] fileExistsAtPath:p]) { err = "The video file is not there."; return nullptr; }
        AVURLAsset* a = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:p] options:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        NSArray<AVAssetTrack*>* tracks = [a tracksWithMediaType:AVMediaTypeVideo];   // the synchronous form: this runs on the sender's own thread
        if (tracks.count == 0) { err = "This file has no picture, or macOS cannot read it."; return nullptr; }
        AVAssetTrack* t = tracks[0];
        const CGAffineTransform x = t.preferredTransform;
        const CGSize n = t.naturalSize;
        const double secs = CMTimeGetSeconds(a.duration);
#pragma clang diagnostic pop
        int rot = (int)std::lround(std::atan2(x.b, x.a) * 180.0 / M_PI);
        rot = (((rot + 45) / 90 * 90) % 360 + 360) % 360;
        NSError* e = nil;
        AVAssetReader* r = [AVAssetReader assetReaderWithAsset:a error:&e];
        if (!r) { err = "macOS cannot read this video."; return nullptr; }
        AVAssetReaderTrackOutput* o = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:t outputSettings:@{(id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)}];
        o.alwaysCopiesSampleData = NO;
        if (![r canAddOutput:o]) { err = "macOS cannot read this video."; return nullptr; }
        [r addOutput:o];
        if (![r startReading]) {
            err = "macOS cannot play this video";
            if (r.error) err += std::string(": ") + r.error.localizedDescription.UTF8String;
            return nullptr;
        }
        auto d = std::make_unique<AvfDecoder>();
        d->reader = r; d->out = o;
        d->w = (int)std::lround(n.width); d->h = (int)std::lround(n.height); d->rot = rot;
        d->seconds = secs > 0 && std::isfinite(secs) ? secs : 0;
        return d;
    }
}

}  // namespace kaalapp
