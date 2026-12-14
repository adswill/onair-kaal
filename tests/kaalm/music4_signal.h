// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Test helper: KAAL-M signals with chosen bytes in the audio area of each service and a chosen channels byte in its control block: a sender of KAVA music
// version 4 (packets of Music4Encoder), or of a sound this build does not know. Everything else of the signal is the Generator's own.
#pragma once
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/music4.h"
#include "dect2/kaalm/ofdm.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace kaalmtest {

// One service of one superframe.
struct Service {
    uint8_t channels = 2;         // ControlBlock::audioChannels with its flags
    std::vector<uint8_t> area;    // audio bytes
    int kbps = 0;                 // of a channel whose services have rates of their own, else 0
};

// Notes that change all the time, different left and right: no two packets sound alike.
inline std::vector<float> music(double seconds, int variant = 0) {
    const size_t n = (size_t)(seconds * 48000);
    std::vector<float> x(2 * n);
    const int scale[7] = {0, 3, 5, 7, 10, 12, 15};
    for (size_t i = 0; i < n; i++) {
        const double t = (double)i / 48000.0;
        const int k = (int)(t / 0.31);
        const double u = t - 0.31 * k, env = std::min(1.0, u * 200) * std::exp(-3 * u);
        const double f = 220 * std::pow(2.0, scale[(k * 5 + variant * 3) % 7] / 12.0), g = 330 * std::pow(2.0, scale[(k * 3 + 2 + variant) % 7] / 12.0);
        double a = 0, b = 0;
        for (int h = 1; h <= 5; h++) { a += std::sin(6.283185307179586 * f * h * t) / h; b += std::sin(6.283185307179586 * g * h * t) / h; }
        x[2 * i] = (float)(env * (0.22 * a + 0.08 * b));
        x[2 * i + 1] = (float)(env * (0.08 * a + 0.22 * b));
    }
    return x;
}

inline std::vector<std::vector<uint8_t>> packets(int kbps, const std::vector<float>& pcm) {
    dect2::kaalm::Music4Encoder e(kbps);
    e.push(pcm.data(), pcm.size() / 2);
    e.finish();
    std::vector<std::vector<uint8_t>> out;
    for (std::vector<uint8_t> p; e.pull(p); p.clear()) out.push_back(p);
    return out;
}

// The superframes of one profile, made one at a time.
class Signal {
public:
    explicit Signal(const dect2::kaalm::BroadcastProfile& p) : p_(p), budget_(dect2::kaalm::computeBudget(p)), mod_(dect2::kaalm::ofdmConfigFor(p)) {
        if (p.level != dect2::kaalm::ProtectionLevel::Standard) gen.setProfile(p.id, p.level);
        else gen.setProfile(p.id, p.family);
        for (int s = 0; s < p.slots; s++) {
            dect2::kaalm::SlotInput in;
            in.name = "S" + std::to_string(s);
            in.pcm.assign((size_t)(p.superframeSeconds() * 48000) * 2, 0.f);
            in.data = std::make_shared<dect2::kaalm::DataPacker>();   // no sound to encode: its area is replaced
            gen.setSlot(s, in);
            map_.emplace_back(p, s);
        }
        gen.setControlHook([this](dect2::kaalm::ControlBlock& cb) {
            const Service& v = now_.at(cb.slot);
            cb.audioChannels = v.channels;
            cb.rate = (uint8_t)(v.kbps ? dect2::kaalm::shareRateIndex(v.kbps) + 1 : 0);
        });
    }
    dect2::kaalm::Generator gen;   // for its metadata, guide and pictures
    const dect2::kaalm::BroadcastProfile& profile() const { return p_; }
    int packetsPerFrame() const { return (int)std::lround(p_.superframeSeconds() * 48000) / (int)dect2::kaalm::kMusic4Frames; }
    size_t areaBytes() const { return dect2::kaalm::slotPayloadLayout(p_, budget_.slots[0]).audioBytes; }
    // The audio area of a service the Generator itself made (its superframe sf).
    std::vector<uint8_t> areaOf(dect2::kaalm::Generator& g, int slot, int sf) const {
        const auto L = dect2::kaalm::slotPayloadLayout(p_, budget_.slots[(size_t)slot]);
        const std::vector<uint8_t> y = dect2::kaalm::joinLevels(g.slotLevelBytes(slot, sf));
        std::vector<uint8_t> a;
        for (int l = 0; l < p_.audioLayers; l++) a.insert(a.end(), y.begin() + (long)L.layerOff[l], y.begin() + (long)(L.layerOff[l] + L.layerLen[l]));
        return a;
    }
    // Superframe number sf, as real samples at the profile's rate.
    std::vector<float> frame(uint64_t sf, const std::vector<Service>& services) {
        namespace km = dect2::kaalm;
        now_ = services;
        gen.setCarouselPosition(sf);
        const bool shared = services[0].kbps != 0;
        std::vector<uint8_t> pool, bits(mod_.layout().bitsPerFrame(), 0);
        for (const Service& v : services) pool.insert(pool.end(), v.area.begin(), v.area.end());
        size_t at = 0;
        for (int s = 0; s < p_.slots; s++) {
            const km::SlotBudget& b = budget_.slots[(size_t)s];
            std::vector<uint8_t> y = km::joinLevels(gen.slotLevelBytes(s, 0));
            if (shared) {
                const size_t n = std::min(pool.size() - at, km::sharedAudioBytes(p_, b));
                std::copy_n(pool.begin() + (long)at, n, y.begin() + (long)p_.controlBytes());
                at += n;
            } else {
                const auto L = km::slotPayloadLayout(p_, b);
                const std::vector<uint8_t>& a = services[(size_t)s].area;
                if (a.size() != L.audioBytes) throw std::runtime_error("test signal: audio area size");
                size_t src = 0;
                for (int l = 0; l < p_.audioLayers; src += L.layerLen[l], l++) std::copy_n(a.begin() + (long)src, L.layerLen[l], y.begin() + (long)L.layerOff[l]);
            }
            auto levels = km::splitIntoLevels(y, b);
            if (p_.sealed()) km::sealPiece(levels[0].data(), levels[0].size(), p_.controlBytes() - 2);
            map_[(size_t)s].encode(levels, bits);
        }
        if (shared && at != pool.size()) throw std::runtime_error("test signal: these services do not fit");
        return mod_.modulateFrame(bits);
    }
private:
    dect2::kaalm::BroadcastProfile p_;
    dect2::kaalm::ProfileBudget budget_;
    dect2::kaalm::OfdmModulator mod_;
    std::vector<dect2::kaalm::MultilevelMapper> map_;
    std::vector<Service> now_;
};

}  // namespace kaalmtest
