// CC0 1.0
#include "kalink/kalink.h"
#include "conn.h"
#include <cmath>
#include <cstring>

namespace kalink {

bool parse_format(const std::string& s, Format& f) {
  if (s == "cs16") f = Format::cs16; else if (s == "cf32") f = Format::cf32; else if (s == "cs8") f = Format::cs8; else return false;
  return true;
}
const char* format_name(Format f) { return f == Format::cs16 ? "cs16" : f == Format::cf32 ? "cf32" : "cs8"; }
size_t bytes_per_sample(Format f) { return f == Format::cs16 ? 4 : f == Format::cf32 ? 8 : 2; }

void iq_to_cf32(Format f, const uint8_t* in, size_t n, std::complex<float>* out) {
  if (f == Format::cs16) {
    for (size_t i = 0; i < n; i++) {
      int16_t a = static_cast<int16_t>(in[4 * i] | (in[4 * i + 1] << 8));
      int16_t b = static_cast<int16_t>(in[4 * i + 2] | (in[4 * i + 3] << 8));
      out[i] = {a / 32768.0f, b / 32768.0f};
    }
  } else if (f == Format::cs8) {
    for (size_t i = 0; i < n; i++)
      out[i] = {static_cast<int8_t>(in[2 * i]) / 128.0f, static_cast<int8_t>(in[2 * i + 1]) / 128.0f};
  } else {
    for (size_t i = 0; i < n; i++) {
      uint32_t a = get_u32(in + 8 * i), b = get_u32(in + 8 * i + 4);
      float x, y; std::memcpy(&x, &a, 4); std::memcpy(&y, &b, 4);
      out[i] = {x, y};
    }
  }
}

static int clampi(float v, int lo, int hi) {
  long r = std::lround(v);
  return r < lo ? lo : r > hi ? hi : static_cast<int>(r);
}

void cf32_to_iq(Format f, const std::complex<float>* in, size_t n, uint8_t* out) {
  if (f == Format::cs16) {
    for (size_t i = 0; i < n; i++) {
      int a = clampi(in[i].real() * 32768.0f, -32768, 32767), b = clampi(in[i].imag() * 32768.0f, -32768, 32767);
      out[4 * i] = a & 255; out[4 * i + 1] = (a >> 8) & 255; out[4 * i + 2] = b & 255; out[4 * i + 3] = (b >> 8) & 255;
    }
  } else if (f == Format::cs8) {
    for (size_t i = 0; i < n; i++) {
      out[2 * i] = static_cast<uint8_t>(static_cast<int8_t>(clampi(in[i].real() * 128.0f, -128, 127)));
      out[2 * i + 1] = static_cast<uint8_t>(static_cast<int8_t>(clampi(in[i].imag() * 128.0f, -128, 127)));
    }
  } else {
    for (size_t i = 0; i < n; i++) {
      float x = in[i].real(), y = in[i].imag(); uint32_t a, b;
      std::memcpy(&a, &x, 4); std::memcpy(&b, &y, 4);
      for (int k = 0; k < 4; k++) { out[8 * i + k] = (a >> (8 * k)) & 255; out[8 * i + 4 + k] = (b >> (8 * k)) & 255; }
    }
  }
}

}  // namespace kalink
