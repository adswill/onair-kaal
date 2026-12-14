// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// The backup audio of KAAL-M2 (M2BackupCodec, m2.h) made with KAVA music version 4 at 2 kbit/s. Its packet n stands for the same sound as packet n of the full audio.
#pragma once
#include "dect2/kaalm/m2.h"
#include "dect2/kaalm/music4.h"
#include <memory>

namespace dect2::kaalm {

#if KAVA_HAS_MUSIC4
inline bool hasKavaBackup() { return kava_music4_packet_bytes(KAVA_MUSIC4_BACKUP_KBIT) == kM2BackupAudioBytes; }   // an older library has no such rate
#else
inline bool hasKavaBackup() { return false; }
#endif
// Empty when the library cannot decode it.
inline M2BackupCodec kavaBackupCodec() {
    M2BackupCodec c;
    if (!hasKavaBackup()) return c;
    c.decoder = [] {
        auto d = std::make_shared<Music4Decoder>(KAVA_MUSIC4_BACKUP_KBIT);
        return [d](const uint8_t* packet, std::vector<float>& stereo) {
            if (packet) d->packet(packet, kM2BackupAudioBytes); else d->lost();
            d->read(stereo);
        };
    };
    return c;
}

}  // namespace dect2::kaalm
