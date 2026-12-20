// CC0 1.0. Framing shared by server and client.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>
#include "kalink/json.h"
#include "platform.h"

namespace kalink {

constexpr uint32_t kMaxFrame = 16u * 1024 * 1024;  // length field limit (spec section 2)

struct Frame {
  uint8_t kind = 0;
  uint32_t channel = 0;
  std::vector<uint8_t> payload;
};

inline void put_u16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(x & 255); v.push_back(x >> 8); }
inline void put_u32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; i++) v.push_back((x >> (8 * i)) & 255); }
inline void put_u64(std::vector<uint8_t>& v, uint64_t x) { for (int i = 0; i < 8; i++) v.push_back((x >> (8 * i)) & 255); }
inline uint32_t get_u32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
inline uint16_t get_u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
inline uint64_t get_u64(const uint8_t* p) { return uint64_t(get_u32(p)) | (uint64_t(get_u32(p + 4)) << 32); }
void put_f64(std::vector<uint8_t>& v, double d);
double get_f64(const uint8_t* p);

class Conn {
 public:
  explicit Conn(plat::Sock s) : s_(s) {}
  ~Conn();
  // 1 = frame read, 0 = timeout, -1 = closed or protocol error
  int poll_frame(Frame& f, int ms);
  bool send_frame(uint8_t kind, uint32_t channel, const void* p, size_t n);
  bool send_frame2(uint8_t kind, uint32_t channel, const std::vector<uint8_t>& header, const void* p, size_t n);
  bool send_json(uint32_t channel, const Json& j);
  void close();  // wakes any blocked reader
  bool alive() const { return !dead_; }
  uint64_t bad_frames() const { return bad_; }

 private:
  plat::Sock s_;
  std::mutex wm_;
  std::vector<uint8_t> rb_;
  std::atomic<bool> dead_{false};
  std::atomic<uint64_t> bad_{0};
  bool closed_ = false;
};

}  // namespace kalink
