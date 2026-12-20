// CC0 1.0
#include "conn.h"
#include <cstring>

namespace kalink {

void put_f64(std::vector<uint8_t>& v, double d) { uint64_t u; std::memcpy(&u, &d, 8); put_u64(v, u); }
double get_f64(const uint8_t* p) { uint64_t u = get_u64(p); double d; std::memcpy(&d, &u, 8); return d; }

Conn::~Conn() { close(); plat::close_sock(s_); }

void Conn::close() {
  std::lock_guard<std::mutex> g(wm_);
  dead_ = true;
  if (!closed_) { closed_ = true; plat::shutdown_sock(s_); }
}

int Conn::poll_frame(Frame& f, int ms) {
  for (int pass = 0; pass < 2; pass++) {
    if (rb_.size() >= 4) {
      uint32_t len = get_u32(rb_.data());
      if (len > kMaxFrame || len < 5) { bad_++; dead_ = true; return -1; }
      if (rb_.size() >= 4u + len) {
        f.kind = rb_[4];
        f.channel = get_u32(rb_.data() + 5);
        f.payload.assign(rb_.begin() + 9, rb_.begin() + 4 + len);
        rb_.erase(rb_.begin(), rb_.begin() + 4 + len);
        return 1;
      }
    }
    if (pass == 1 || dead_) break;
    uint8_t tmp[65536];
    long r = plat::recv_timeout(s_, tmp, sizeof tmp, ms);
    if (r < 0) { dead_ = true; return -1; }
    if (r == 0) return 0;
    rb_.insert(rb_.end(), tmp, tmp + r);
    // keep reading what is already waiting so big frames arrive in one call
    for (;;) {
      long r2 = plat::recv_timeout(s_, tmp, sizeof tmp, 0);
      if (r2 <= 0) { if (r2 < 0) dead_ = true; break; }
      rb_.insert(rb_.end(), tmp, tmp + r2);
      if (rb_.size() > (size_t)kMaxFrame + 16) break;
    }
  }
  return dead_ ? -1 : 0;
}

bool Conn::send_frame(uint8_t kind, uint32_t channel, const void* p, size_t n) {
  return send_frame2(kind, channel, {}, p, n);
}

bool Conn::send_frame2(uint8_t kind, uint32_t channel, const std::vector<uint8_t>& header, const void* p, size_t n) {
  size_t body = 5 + header.size() + n;
  if (body > kMaxFrame) return false;
  std::vector<uint8_t> h;
  put_u32(h, static_cast<uint32_t>(body));
  h.push_back(kind);
  put_u32(h, channel);
  h.insert(h.end(), header.begin(), header.end());
  std::lock_guard<std::mutex> g(wm_);
  if (dead_) return false;
  if (!plat::send_all(s_, h.data(), h.size(), 10000) || (n && !plat::send_all(s_, p, n, 10000))) { dead_ = true; return false; }
  return true;
}

bool Conn::send_json(uint32_t channel, const Json& j) {
  std::string s = j.dump();
  return send_frame(0, channel, s.data(), s.size());
}

}  // namespace kalink
