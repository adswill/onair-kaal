// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Sound input through miniaudio on Linux and Windows. MINIAUDIO_IMPLEMENTATION lives in audioout_miniaudio.cpp.
#include "audioin_impl.h"
#include "miniaudio.h"
#include <string>
#include <vector>

namespace dect2 {

namespace {
struct Capture {
    ma_context ctx{};
    ma_device dev{};
    bool haveCtx = false, haveDev = false;
    void close() {
        if (haveDev) ma_device_uninit(&dev);
        if (haveCtx) ma_context_uninit(&ctx);
        haveDev = haveCtx = false;
    }
};

void onCapture(ma_device* d, void*, const void* in, ma_uint32 frames) {
    static_cast<AudioIn::Impl*>(d->pUserData)->push(static_cast<const float*>(in), frames, 2);
}
}  // namespace

bool audioInMicStart(AudioIn::Impl* I, int rate, const std::string& deviceId, std::string& err) {
    auto* c = new Capture;
    if (ma_context_init(nullptr, 0, nullptr, &c->ctx) != MA_SUCCESS) { err = "no sound system found"; delete c; return false; }
    c->haveCtx = true;
    ma_device_config cfg = ma_device_config_init(ma_device_type_capture);
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = 2;
    cfg.sampleRate = (ma_uint32)rate;
    cfg.dataCallback = onCapture;
    cfg.pUserData = I;
    ma_device_id chosen{};
    if (!deviceId.empty()) {
        ma_device_info* devs = nullptr; ma_uint32 n = 0;
        if (ma_context_get_devices(&c->ctx, nullptr, nullptr, &devs, &n) == MA_SUCCESS)
            for (ma_uint32 i = 0; i < n; i++)
                if (deviceId == std::to_string(i)) { chosen = devs[i].id; cfg.capture.pDeviceID = &chosen; break; }
    }
    if (ma_device_init(&c->ctx, &cfg, &c->dev) != MA_SUCCESS) { err = "the input device could not be opened"; c->close(); delete c; return false; }
    c->haveDev = true;
    if (ma_device_start(&c->dev) != MA_SUCCESS) { err = "the input device could not be started"; c->close(); delete c; return false; }
    I->backend = c;
    return true;
}

void audioInMicStop(AudioIn::Impl* I) {
    auto* c = static_cast<Capture*>(I->backend);
    if (!c) return;
    c->close();
    delete c;
    I->backend = nullptr;
}

std::vector<AudioInputDevice> audioInListMic() {
    std::vector<AudioInputDevice> out;
    ma_context ctx;
    if (ma_context_init(nullptr, 0, nullptr, &ctx) != MA_SUCCESS) return out;
    ma_device_info* devs = nullptr; ma_uint32 n = 0;
    if (ma_context_get_devices(&ctx, nullptr, nullptr, &devs, &n) == MA_SUCCESS)
        for (ma_uint32 i = 0; i < n; i++) out.push_back({std::to_string(i), devs[i].name});
    ma_context_uninit(&ctx);
    return out;
}

}  // namespace dect2
