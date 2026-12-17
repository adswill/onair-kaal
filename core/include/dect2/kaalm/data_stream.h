// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// A data service: a service that carries the sender's own bytes where a music service carries audio. Its audio space of every superframe is cut into
// blocks of kDataBlock bytes, each with its own checksum, so a faded part of a superframe only loses its own blocks:
//   [0] 0xD5  [1] bit 7 first block of a message, bit 6 last, bits 0..5 unused  [2] block counter  [3] payload length  [4..125] payload  [126..127] CRC-16
// A message (one UDP datagram, or a piece of a TCP stream) arrives whole or not at all. The control block marks the service with kDataServiceFlag.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace dect2::kaalm {

constexpr uint8_t kDataServiceFlag = 0x80;   // in ControlBlock::audioChannels
constexpr uint8_t kNewCodecFlag = 0x40;      // in ControlBlock::audioChannels: the audio is KAVA version 2 (from 1.5). Without it, version 0.
constexpr uint8_t kCodec3Flag = 0x20;        // with kNewCodecFlag: KAVA version 3 (from 1.8, stereo of 128 kbit/s and more). A 1.7 receiver plays nothing for such a service.
constexpr uint8_t kMusic4Flag = 0x10;        // the audio is KAVA music version 4 (from 1.9, new signal only, stereo): music4.h. Never together with the two above.
constexpr uint8_t kEarlyCopyFlag = 0x08;     // with kMusic4Flag: the early copy of another service's song list (EarlyMark, framing.h). Not a station of its own.
constexpr uint8_t kPoolFlag = 0x04;          // with kMusic4Flag: the service's packets are in the shared pool (ProtectionLevel::StrongPool), each of its own size
constexpr uint8_t kChannelFlags = kDataServiceFlag | kNewCodecFlag | kCodec3Flag | kMusic4Flag | kEarlyCopyFlag | kPoolFlag;
constexpr size_t kDataBlock = 128, kDataBlockPayload = kDataBlock - 6;
constexpr size_t kDataMaxMessage = 8192;

// Sender side. push() may be called from the network thread while the transmitter calls fill().
class DataPacker {
public:
    // False (and nothing kept) when the message is empty, too long, or more is already waiting than maxQueued: the link is slower than the source.
    bool push(const uint8_t* d, size_t n);
    // The next superframe's space of n bytes: as much of the queue as fits, the rest of the space is padding.
    std::vector<uint8_t> fill(size_t n);
    size_t queuedBytes() const;
    uint64_t sentBytes() const;
    uint64_t droppedMessages() const;
    void setMaxQueued(size_t bytes);
private:
    mutable std::mutex mu_;
    std::deque<std::vector<uint8_t>> q_;
    size_t at_ = 0, queued_ = 0, max_ = 65536;
    uint64_t sent_ = 0, dropped_ = 0;
    uint8_t counter_ = 0;
};

// Receiver side: feed the data space of every superframe, get the complete messages.
class DataUnpacker {
public:
    void feed(const uint8_t* d, size_t n, std::vector<std::vector<uint8_t>>& out);
    void reset() { open_ = false; msg_.clear(); }
private:
    std::vector<uint8_t> msg_;
    bool open_ = false;
    uint8_t next_ = 0;
};

}  // namespace dect2::kaalm
