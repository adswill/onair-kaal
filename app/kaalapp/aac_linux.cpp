// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Linux: AAC through the fdk-aac or the faad2 library, whichever the user has installed, found when the first AAC song or stream is opened. OnAir KAAL
// neither ships nor links to them.
#include "aac_mf.h"
#ifdef __linux__
#include <dlfcn.h>
#include <algorithm>
#include <cstring>
#include <mutex>

namespace kaalapp {
namespace {

void* library(std::initializer_list<const char*> names) {
    for (const char* n : names) if (void* l = dlopen(n, RTLD_NOW | RTLD_LOCAL)) return l;
    return nullptr;
}
template <class F> bool find(void* lib, F& f, const char* name) { return (f = reinterpret_cast<F>(dlsym(lib, name))) != nullptr; }

struct Fdk {   // the parts of aacdecoder_lib.h that are used
    struct Info { int sampleRate, frameSize, numChannels; };   // how its CStreamInfo begins
    void* (*open)(int transport, unsigned layers) = nullptr;
    void (*close)(void*) = nullptr;
    int (*config)(void*, uint8_t* conf[], const unsigned len[]) = nullptr;
    int (*set)(void*, int param, int value) = nullptr;
    int (*fill)(void*, uint8_t* buf[], const unsigned size[], unsigned* left) = nullptr;
    int (*decode)(void*, int16_t* out, int size, unsigned flags) = nullptr;
    const Info* (*info)(void*) = nullptr;
    bool ok = false;
    Fdk() {
        void* l = library({"libfdk-aac.so.2", "libfdk-aac.so.1", "libfdk-aac.so"});
        ok = l && find(l, open, "aacDecoder_Open") && find(l, close, "aacDecoder_Close") && find(l, config, "aacDecoder_ConfigRaw") && find(l, set, "aacDecoder_SetParam") &&
             find(l, fill, "aacDecoder_Fill") && find(l, decode, "aacDecoder_DecodeFrame") && find(l, info, "aacDecoder_GetStreamInfo");
    }
};
struct Faad {   // neaacdec.h
    struct Config { unsigned char objectType; unsigned long rate; unsigned char format, downMatrix, oldAdts, noUpSample; };
    union Frame { struct { unsigned long consumed, samples; unsigned char channels, error; unsigned long rate; } f; unsigned char room[512]; };
    void* (*open)() = nullptr;
    void (*close)(void*) = nullptr;
    Config* (*config)(void*) = nullptr;
    unsigned char (*setConfig)(void*, Config*) = nullptr;
    signed char (*init)(void*, unsigned char*, unsigned long, unsigned long*, unsigned char*) = nullptr;
    void* (*decode)(void*, Frame*, unsigned char*, unsigned long) = nullptr;
    bool ok = false;
    Faad() {
        void* l = library({"libfaad.so.2", "libfaad.so"});
        ok = l && find(l, open, "NeAACDecOpen") && find(l, close, "NeAACDecClose") && find(l, config, "NeAACDecGetCurrentConfiguration") &&
             find(l, setConfig, "NeAACDecSetConfiguration") && find(l, init, "NeAACDecInit2") && find(l, decode, "NeAACDecDecode");
    }
};
// Looked for again as long as none is there: the stream starts as soon as one is installed.
const Fdk* fdk() { static std::mutex m; static Fdk* f = nullptr; std::lock_guard<std::mutex> l(m); if (!f) { Fdk t; if (t.ok) f = new Fdk(t); } return f; }
const Faad* faad() { static std::mutex m; static Faad* f = nullptr; std::lock_guard<std::mutex> l(m); if (!f) { Faad t; if (t.ok) f = new Faad(t); } return f; }
}  // namespace

struct SysAacDecoder::Impl {
    const Fdk* a = nullptr;
    const Faad* b = nullptr;
    void* h = nullptr;
    int rate = 0, channels = 0;
    std::vector<int16_t> pcm;
    ~Impl() { if (h) { if (a) a->close(h); else b->close(h); } }
};

SysAacDecoder::SysAacDecoder() : p_(new Impl) {}
SysAacDecoder::~SysAacDecoder() = default;
int SysAacDecoder::rate() const { return p_->rate; }
int SysAacDecoder::channels() const { return p_->channels; }
std::string SysAacDecoder::missing() {
    return fdk() || faad() ? "" : "AAC cannot be decoded on this system yet: install libfdk-aac2 or libfaad2 (Debian, Ubuntu), fdk-aac-free (Fedora) or libfdk-aac (Arch)";
}

bool SysAacDecoder::open(const uint8_t* asc, size_t ascLen, int rate, int channels, bool adts) {
    Impl& d = *p_;
    if (adts || !asc || !ascLen) return false;   // the caller takes the headers off
    std::vector<uint8_t> conf(asc, asc + ascLen);
    uint8_t* cp = conf.data();
    const unsigned len = (unsigned)ascLen;
    d.rate = rate; d.channels = channels;
    if ((d.a = fdk())) {
        d.h = d.a->open(0, 1);   // plain frames
        if (d.h && d.a->config(d.h, &cp, &len) == 0) { d.a->set(d.h, 0x0012, 2); return true; }   // at most two channels
        if (d.h) d.a->close(d.h);
        d.h = nullptr; d.a = nullptr;
    }
    if (!(d.b = faad()) || !(d.h = d.b->open())) return false;
    Faad::Config* c = d.b->config(d.h);
    c->format = 1;       // 16 bit
    c->downMatrix = 1;   // at most two channels
    d.b->setConfig(d.h, c);
    unsigned long r = 0;
    unsigned char ch = 0;
    return d.b->init(d.h, cp, len, &r, &ch) >= 0;
}

bool SysAacDecoder::decode(const uint8_t* p, size_t n, std::vector<float>& out) {
    Impl& d = *p_;
    if (!d.h) return false;
    auto take = [&](const int16_t* x, size_t k) { const size_t at = out.size(); out.resize(at + k); for (size_t i = 0; i < k; i++) out[at + i] = x[i] / 32768.f; };
    std::vector<uint8_t> in(p, p + n);
    uint8_t* ip = in.data();
    if (d.a) {
        const unsigned size = (unsigned)n;
        unsigned left = size;
        if (d.a->fill(d.h, &ip, &size, &left) != 0) return false;
        d.pcm.resize(8 * 4096);
        const int r = d.a->decode(d.h, d.pcm.data(), (int)d.pcm.size(), 0);
        if (r == 0x1002) return true;   // it wants more first
        const Fdk::Info* i = d.a->info(d.h);
        if (r != 0 || !i || i->sampleRate <= 0 || i->numChannels <= 0 || i->frameSize <= 0) return false;
        d.rate = i->sampleRate; d.channels = i->numChannels;
        take(d.pcm.data(), std::min(d.pcm.size(), (size_t)i->frameSize * (size_t)i->numChannels));
        return true;
    }
    Faad::Frame f;
    std::memset(&f, 0, sizeof f);
    const void* s = d.b->decode(d.h, &f, ip, (unsigned long)n);
    if (f.f.error) return false;
    if (!s || !f.f.samples || !f.f.channels) return true;   // the first frame gives nothing yet
    d.rate = (int)f.f.rate; d.channels = f.f.channels;
    take((const int16_t*)s, f.f.samples);
    return true;
}

}  // namespace kaalapp
#endif
