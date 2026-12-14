// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors
//
// A station of one bitrate, 16 kbit/s if not said, from the real generator with a picture carousel or without, for the known bits test and bench.
#pragma once
#include "dect2/kaalm/generator.h"
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/receiver.h"
#include "hf_channel.h"
#include <algorithm>
#include <string>
#include <vector>

namespace knownsig {
using namespace dect2::kaalm;
using Bytes = std::vector<uint8_t>;

inline Bytes randomBytes(kaalmtest::Rng& r, size_t n) { Bytes b(n); for (auto& v : b) v = (uint8_t)(r.next() >> 20); return b; }

// Two pictures, 28 records one round.
inline std::vector<Picture> twoPictures(kaalmtest::Rng& r) {
    std::vector<Picture> v(2);
    for (int i = 0; i < 2; i++) { v[(size_t)i].id = (uint16_t)(7 + i); v[(size_t)i].title = i ? "The second" : "The first"; v[(size_t)i].data = randomBytes(r, i ? 4000 : 2500); }
    return v;
}

inline bool withBackup(ProtectionLevel l) { return l == ProtectionLevel::StrongBackup || l == ProtectionLevel::MediumBackup || l == ProtectionLevel::WeakBackup; }

// Sound of random bytes: the receiver gets its packets, what they sound like does not matter here.
inline void station(Generator& g, ProtectionLevel level, int superframes, bool pictures, uint64_t seed, int kbps = 16) {
    kaalmtest::Rng r(seed);
    g.setProfile(widthProfileId(1, shareRateIndex(kbps), SignalVariant::Strong), level);
    const bool m2 = withBackup(level);
    SlotInput in;
    in.name = "Known One";
    in.callsign = "KN1";
    in.channels = 2;
    in.pcm.assign((size_t)superframes * 65280 * 2, 0.f);
    in.music4 = randomBytes(r, (size_t)superframes * (size_t)kbps * 170);
    if (m2) in.backup = randomBytes(r, (size_t)superframes * kM2BackupAudioBytes);
    g.setSlot(0, in);
    StationMetadata md;
    md.broadcastName = "Known Radio"; md.stationName = "Known One"; md.callsign = "KN1"; md.country = "AE"; md.language = "en";
    md.nowPlaying = "Somebody - A song with quite a long title"; md.bio = "A station that says the same again and again, as every station does."; md.alternateFrequenciesHz = {7100000, 9400000};
    g.setMetadata(md);
    g.setUtcStart(1765700000);
    if (pictures) g.setPictures(twoPictures(r));
}
}  // namespace knownsig
