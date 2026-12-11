// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

#include "dect2/kaalm/data_stream.h"
#include "dect2/kaalm/framing.h"
#include <algorithm>
#include <cstring>

namespace dect2::kaalm {

bool DataPacker::push(const uint8_t* d, size_t n) {
    std::lock_guard<std::mutex> lk(mu_);
    if (n == 0 || n > kDataMaxMessage || queued_ + n > max_) { dropped_++; return false; }
    q_.emplace_back(d, d + n);
    queued_ += n;
    return true;
}

std::vector<uint8_t> DataPacker::fill(size_t n) {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<uint8_t> out(n, 0xFF);
    for (size_t o = 0; o + kDataBlock <= n && !q_.empty(); o += kDataBlock) {
        const std::vector<uint8_t>& m = q_.front();
        const size_t len = std::min(kDataBlockPayload, m.size() - at_);
        uint8_t* b = out.data() + o;
        std::memset(b, 0, kDataBlock);
        b[0] = 0xD5;
        b[1] = (uint8_t)((at_ == 0 ? 0x80 : 0) | (at_ + len == m.size() ? 0x40 : 0));
        b[2] = counter_++;
        b[3] = (uint8_t)len;
        std::memcpy(b + 4, m.data() + at_, len);
        const uint16_t c = crc16(b, kDataBlock - 2);
        b[kDataBlock - 2] = (uint8_t)(c >> 8);
        b[kDataBlock - 1] = (uint8_t)c;
        at_ += len;
        queued_ -= len;
        sent_ += len;
        if (at_ == m.size()) { q_.pop_front(); at_ = 0; }
    }
    return out;
}

size_t DataPacker::queuedBytes() const { std::lock_guard<std::mutex> lk(mu_); return queued_; }
uint64_t DataPacker::sentBytes() const { std::lock_guard<std::mutex> lk(mu_); return sent_; }
uint64_t DataPacker::droppedMessages() const { std::lock_guard<std::mutex> lk(mu_); return dropped_; }
void DataPacker::setMaxQueued(size_t b) { std::lock_guard<std::mutex> lk(mu_); max_ = b; }

void DataUnpacker::feed(const uint8_t* d, size_t n, std::vector<std::vector<uint8_t>>& out) {
    for (size_t o = 0; o + kDataBlock <= n; o += kDataBlock) {
        const uint8_t* b = d + o;
        const uint16_t c = (uint16_t)(b[kDataBlock - 2] << 8 | b[kDataBlock - 1]);
        if (b[0] != 0xD5 || b[3] > kDataBlockPayload || crc16(b, kDataBlock - 2) != c) continue;   // padding or damaged
        if (b[1] & 0x80) { msg_.clear(); open_ = true; }
        else if (!open_ || b[2] != next_) { open_ = false; continue; }   // a block of this message was lost
        next_ = (uint8_t)(b[2] + 1);
        msg_.insert(msg_.end(), b + 4, b + 4 + b[3]);
        if (msg_.size() > kDataMaxMessage) { open_ = false; continue; }
        if (b[1] & 0x40) { out.push_back(msg_); msg_.clear(); open_ = false; }
    }
}

}  // namespace dect2::kaalm
