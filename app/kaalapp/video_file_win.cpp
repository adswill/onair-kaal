// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
// Windows: the video's pictures through Media Foundation's source reader (the system's own decoders), as 32-bit RGB.
#include "video_file.h"
#ifdef _WIN32
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <cstring>
#include <mutex>

namespace kaalapp {
namespace {
const GUID kRotation = {0xc380465d, 0x2271, 0x428c, {0x9b, 0x83, 0xec, 0xea, 0x3b, 0x4a, 0x85, 0xc1}};   // MF_MT_VIDEO_ROTATION (not in every SDK)
template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? (size_t)n : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    if (!w.empty()) w.pop_back();
    return w;
}
struct MfDecoder : VideoDecoder {
    IMFSourceReader* r = nullptr;
    LONG stride = 0;
    ~MfDecoder() override { release(r); }
    bool read(VideoFrame& f) override {
        for (;;) {
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample* s = nullptr;
            if (FAILED(r->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &s))) return false;
            if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) { release(s); return false; }
            if (!s) continue;   // a gap in the stream
            IMFMediaBuffer* b = nullptr;
            BYTE* p = nullptr;
            DWORD len = 0;
            bool ok = SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && SUCCEEDED(b->Lock(&p, nullptr, &len));
            if (ok) {
                const LONG st = stride ? stride : (LONG)w * 4;
                const LONG a = st < 0 ? -st : st;
                ok = (DWORD)a * (DWORD)h <= len;
                if (ok) {
                    f.w = w; f.h = h; f.t = (double)ts / 1e7;
                    f.px.resize((size_t)w * h * 4);
                    const BYTE* top = st < 0 ? p + (size_t)a * (h - 1) : p;
                    for (int y = 0; y < h; y++) std::memcpy(&f.px[(size_t)y * w * 4], top + (ptrdiff_t)y * st, (size_t)w * 4);
                    for (size_t i = 3; i < f.px.size(); i += 4) f.px[i] = 255;
                }
                b->Unlock();
            }
            release(b);
            release(s);
            return ok;
        }
    }
};
}  // namespace

std::unique_ptr<VideoDecoder> openVideoDecoder(const std::string& path, std::string& err) {
    static std::once_flag once;
    std::call_once(once, [] { MFStartup(MF_VERSION, MFSTARTUP_LITE); });
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);   // this thread's; already set another way is fine too
    IMFAttributes* at = nullptr;
    if (FAILED(MFCreateAttributes(&at, 1))) { err = "Windows cannot read videos here."; return nullptr; }
    at->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    auto d = std::make_unique<MfDecoder>();
    const HRESULT hr = MFCreateSourceReaderFromURL(wide(path).c_str(), at, &d->r);
    release(at);
    if (FAILED(hr)) { err = "Windows cannot open this video."; return nullptr; }
    d->r->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(d->r->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE))) { err = "This file has no picture."; return nullptr; }
    IMFMediaType* nt = nullptr;
    if (SUCCEEDED(d->r->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &nt))) { d->rot = (int)MFGetAttributeUINT32(nt, kRotation, 0) % 360; release(nt); }
    IMFMediaType* t = nullptr;
    MFCreateMediaType(&t);
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    const HRESULT set = d->r->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, t);
    release(t);
    if (FAILED(set)) { err = "Windows has no decoder for this video's format. Install the video extension it asks for, or convert the video to H.264 MP4."; return nullptr; }
    IMFMediaType* ct = nullptr;
    if (FAILED(d->r->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &ct))) { err = "Windows cannot read this video."; return nullptr; }
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(ct, MF_MT_FRAME_SIZE, &w, &h);
    d->stride = (LONG)MFGetAttributeUINT32(ct, MF_MT_DEFAULT_STRIDE, (UINT32)(w * 4));
    release(ct);
    if (!w || !h) { err = "Windows cannot read this video."; return nullptr; }
    d->w = (int)w; d->h = (int)h;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(d->r->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &v)) && v.vt == VT_UI8) d->seconds = (double)v.uhVal.QuadPart / 1e7;
    PropVariantClear(&v);
    return d;
}

}  // namespace kaalapp
#endif
