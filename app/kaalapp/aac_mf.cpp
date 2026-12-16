// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#ifdef _WIN32
#include "aac_mf.h"
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <algorithm>
#include <cstring>
#include <mutex>

namespace kaalapp {

namespace {
template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }
bool mfStarted() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] { ok = SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)); });   // kept for the life of the program
    return ok;
}
}  // namespace

struct SysAacDecoder::Impl {
    IMFTransform* mft = nullptr;
    bool com = false, isFloat = true, ownSamples = true;
    int rate = 0, ch = 0;
    DWORD outSize = 0;
    ~Impl() {
        release(mft);
        if (com) CoUninitialize();
    }
};

SysAacDecoder::SysAacDecoder() : p_(new Impl) {}
std::string SysAacDecoder::missing() { return ""; }
SysAacDecoder::~SysAacDecoder() = default;
int SysAacDecoder::rate() const { return p_->rate; }
int SysAacDecoder::channels() const { return p_->ch; }

bool SysAacDecoder::open(const uint8_t* asc, size_t ascLen, int rate, int channels, bool adts) {
    Impl& d = *p_;
    d.com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    if (!mfStarted()) return false;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate** found = nullptr;
    UINT32 n = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_AUDIO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, nullptr, &found, &n)) || n == 0) return false;
    HRESULT hr = found[0]->ActivateObject(IID_PPV_ARGS(&d.mft));
    for (UINT32 i = 0; i < n; i++) found[i]->Release();
    CoTaskMemFree(found);
    if (FAILED(hr) || !d.mft) return false;

    IMFMediaType* t = nullptr;
    if (FAILED(MFCreateMediaType(&t))) return false;
    // HEAACWAVEINFO after its WAVEFORMATEX: payload type, profile (0xFE: not given), struct type, two reserved fields; then the AudioSpecificConfig
    std::vector<uint8_t> ud(12, 0);
    ud[0] = adts ? 1 : 0;
    ud[2] = 0xFE;
    ud.insert(ud.end(), asc, asc + (asc ? ascLen : 0));
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    t->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    t->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)rate);
    t->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, (UINT32)channels);
    t->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    t->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, adts ? 1 : 0);
    t->SetBlob(MF_MT_USER_DATA, ud.data(), (UINT32)ud.size());
    hr = d.mft->SetInputType(0, t, 0);
    release(t);
    if (FAILED(hr)) return false;

    bool set = false;
    for (DWORD i = 0; !set; i++) {   // float if it offers it, else 16-bit PCM
        IMFMediaType* o = nullptr;
        if (FAILED(d.mft->GetOutputAvailableType(0, i, &o))) break;
        GUID sub{};
        o->GetGUID(MF_MT_SUBTYPE, &sub);
        UINT32 bits = 0;
        o->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
        const bool f = sub == MFAudioFormat_Float, pcm16 = sub == MFAudioFormat_PCM && bits == 16;
        if ((f || pcm16) && SUCCEEDED(d.mft->SetOutputType(0, o, 0))) {
            set = true;
            d.isFloat = f;
            UINT32 r = 0, c = 0;
            o->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &r);
            o->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c);
            d.rate = (int)r; d.ch = (int)c;
        }
        release(o);
    }
    if (!set || d.rate <= 0 || d.ch <= 0) return false;
    MFT_OUTPUT_STREAM_INFO si{};
    if (FAILED(d.mft->GetOutputStreamInfo(0, &si))) return false;
    d.ownSamples = !(si.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES));
    d.outSize = std::max<DWORD>(si.cbSize, 2048u * 8u * (DWORD)d.ch * 4u);   // room for an HE-AAC frame (2048 samples) and more
    d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    d.mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return true;
}

bool SysAacDecoder::decode(const uint8_t* p, size_t n, std::vector<float>& out) {
    Impl& d = *p_;
    if (!d.mft || !n) return d.mft != nullptr;
    IMFSample* s = nullptr;
    IMFMediaBuffer* b = nullptr;
    if (FAILED(MFCreateMemoryBuffer((DWORD)n, &b))) return false;
    BYTE* w = nullptr;
    b->Lock(&w, nullptr, nullptr);
    std::memcpy(w, p, n);
    b->Unlock();
    b->SetCurrentLength((DWORD)n);
    MFCreateSample(&s);
    if (s) s->AddBuffer(b);
    release(b);
    if (!s) return false;
    HRESULT hr = d.mft->ProcessInput(0, s, 0);
    release(s);
    if (FAILED(hr) && hr != MF_E_NOTACCEPTING) return false;
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER ob{};
        IMFSample* os = nullptr;
        if (d.ownSamples) {
            IMFMediaBuffer* obuf = nullptr;
            if (FAILED(MFCreateMemoryBuffer(d.outSize, &obuf))) return false;
            MFCreateSample(&os);
            if (os) os->AddBuffer(obuf);
            release(obuf);
            if (!os) return false;
            ob.pSample = os;
        }
        DWORD status = 0;
        hr = d.mft->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { release(os); if (!d.ownSamples) release(ob.pSample); break; }
        if (FAILED(hr)) { release(os); if (!d.ownSamples) release(ob.pSample); return hr == MF_E_TRANSFORM_STREAM_CHANGE; }
        IMFMediaBuffer* cb = nullptr;
        if (ob.pSample && SUCCEEDED(ob.pSample->ConvertToContiguousBuffer(&cb))) {
            BYTE* r = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(cb->Lock(&r, nullptr, &len))) {
                if (d.isFloat) {
                    const float* f = reinterpret_cast<const float*>(r);
                    out.insert(out.end(), f, f + len / sizeof(float));
                } else {
                    const int16_t* v = reinterpret_cast<const int16_t*>(r);
                    for (DWORD i = 0; i < len / 2; i++) out.push_back(v[i] / 32768.f);
                }
                cb->Unlock();
            }
            release(cb);
        }
        if (d.ownSamples) release(os); else release(ob.pSample);
    }
    return true;
}

}  // namespace kaalapp
#endif
