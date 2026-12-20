// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Kristijonas Adomaitis and OnAir contributors

// Text compression for short KAMS messages: a static model of typical amateur-radio text (common words as single symbols, order-2 characters
// and character-shape contexts, trained at start-up on a built-in corpus) driving a range coder. Integer arithmetic only, so every platform
// agrees. The packed bytes never end in a zero byte (the receiver pads with zeros), so they fit a short KA-NARROW frame. Anything can be
// packed (a byte outside the model costs an escape and 8 bits; a flag falls back to plain bytes when that is smaller).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace dect2::narrow {

std::vector<uint8_t> packText(const std::string& text);
// false when the bytes are not a valid packing (a message that was not packed)
bool unpackText(const std::vector<uint8_t>& packed, std::string& text);

}  // namespace dect2::narrow
