// CC0 1.0. Reference client: what OnAir does, small enough to read as an example.
#include <algorithm>
#include <cmath>
#include <cstring>
#include "conn.h"
#include "kalink/kalink.h"

namespace kalink {

struct ClientConn {
  explicit ClientConn(plat::Sock s) : c(s) {}
  Conn c;
};

struct Client::Chan {
  bool tx = false;
  Format fmt = Format::cs16;
  uint32_t rate = 0;
  double centre = 0;
  uint64_t credit = 0, counter = 0, dropped = 0;       // rx
  std::vector<cf> txbuf; size_t head = 0;               // tx
  uint64_t underruns = 0, received = 0, audio_ms = 0, video_frames = 0;
};

Client::Client(ClientOptions o) : o_(std::move(o)) {}
Client::~Client() { disconnect(); }

std::vector<AppManifest> Client::discover(const std::string& dirIn) {
  std::string dir = dirIn.empty() ? plat::default_manifest_dir() : dirIn;
  std::vector<AppManifest> out;
  for (auto& path : plat::list_json_files(dir)) {
    std::string text; Json j;
    if (!plat::read_file(path, text) || !Json::parse(text, j) || !j.is_obj()) continue;
    AppManifest m;
    m.path = path; m.app = j["app"].as_str(); m.name = j["name"].as_str(); m.version = j["version"].as_str();
    m.token = j["token"].as_str(); m.port = static_cast<int>(j["port"].as_int()); m.pid = static_cast<long>(j["pid"].as_int());
    m.proto_major = static_cast<int>(j["protocol"].at(0).as_int()); m.proto_minor = static_cast<int>(j["protocol"].at(1).as_int());
    if (m.port <= 0 || !plat::pid_alive(m.pid)) continue;
    out.push_back(m);
  }
  return out;
}

bool Client::connect(const AppManifest& app, std::string* error) { return connect(app.port, app.token, error); }

bool Client::connect(int port, const std::string& token, std::string* error) {
  disconnect();
  std::string err;
  plat::Sock s = plat::connect_local(port, o_.connect_timeout_ms, &err);
  if (s == plat::kBad) { if (error) *error = err; return false; }
  c_.reset(new ClientConn(s));
  stop_ = false; error_code_.clear(); welcome_ = Json();
  th_ = std::thread([this] { reader(); });
  return handshake(token, error);
}

bool Client::handshake(const std::string& token, std::string* error) {
  Json h = Json::object();
  Json caps = Json::array(); for (auto& c : o_.caps) caps.push(c);
  Json proto = Json::array(); for (int p : o_.protocol) proto.push(p);
  h.set("type", "hello").set("protocol", proto).set("client", o_.client).set("version", o_.version).set("token", token).set("caps", caps);
  send_json(h);
  ClientEvent e;
  std::unique_lock<std::mutex> lk(mu_);
  auto match = [&]() {
    for (auto it = q_.begin(); it != q_.end(); ++it)
      if (it->kind == 0 && (it->json["type"].as_str() == "welcome" || it->json["type"].as_str() == "error")) { e = *it; q_.erase(it); return true; }
    return false;
  };
  cv_.wait_for(lk, std::chrono::seconds(5), [&] { return match() || !c_ || !c_->c.alive(); });
  if (e.kind != 0 || !e.json.is_obj()) { lk.unlock(); if (error) *error = "no welcome"; disconnect(); return false; }
  if (e.json["type"].as_str() == "welcome") { welcome_ = e.json; return true; }
  error_code_ = e.json["code"].as_str();
  if (error) *error = e.json["code"].as_str() + ": " + e.json["text"].as_str();
  lk.unlock();
  disconnect();
  return false;
}

void Client::disconnect() {
  stop_ = true;
  if (c_) c_->c.close();
  if (th_.joinable() && th_.get_id() != std::this_thread::get_id()) th_.join();
  std::lock_guard<std::mutex> g(mu_);
  chans_.clear(); next_channel_ = 1;
  c_.reset();
  cv_.notify_all();
}

bool Client::connected() const { return c_ && c_->c.alive() && !stop_; }

bool Client::send_json(const Json& j, uint32_t channel) {
  if (!c_) return false;
  if (j["channel"].is_num() && channel == 0) channel = static_cast<uint32_t>(j["channel"].as_int());
  return c_->c.send_json(channel, j);
}

void Client::reader() {
  Conn& c = c_->c;
  int64_t last_rx = plat::now_ms(), last_ping = last_rx;
  Frame f;
  std::vector<cf> tmp;
  while (!stop_ && c.alive()) {
    int r = c.poll_frame(f, 20);
    if (r < 0) break;
    if (r == 1) {
      last_rx = plat::now_ms();
      if (f.kind < 6) kinds_[f.kind]++;
      if (f.kind == KindJson) {
        Json j;
        if (!Json::parse(std::string(f.payload.begin(), f.payload.end()), j) || !j.is_obj()) continue;
        const std::string type = j["type"].as_str();
        if (type == "ping") { if (o_.answer_ping) { Json p = Json::object(); p.set("type", "pong").set("t", j["t"]); c.send_json(0, p); } continue; }
        if (type == "pong") continue;
        if (type == "credit") {
          std::lock_guard<std::mutex> g(mu_);
          auto it = chans_.find(static_cast<int>(j["channel"].as_int()));
          if (it != chans_.end()) {
            Chan& ch = *it->second;
            const std::string in = j["input"].as_str();
            if (in == "audio") ch.audio_ms += static_cast<uint64_t>(std::max(0LL, j["ms"].as_int()));
            else if (in == "video") ch.video_frames += static_cast<uint64_t>(std::max(0LL, j["frames"].as_int()));
            else if (!ch.tx) ch.credit += static_cast<uint64_t>(std::max(0LL, j["samples"].as_int()));
          }
          continue;
        }
        ClientEvent e; e.kind = 0; e.channel = f.channel; e.json = std::move(j);
        std::lock_guard<std::mutex> g(mu_);
        q_.push_back(std::move(e)); if (q_.size() > 8192) q_.pop_front();
        cv_.notify_all();
      } else if (f.kind == KindIq) {
        std::lock_guard<std::mutex> g(mu_);
        auto it = chans_.find(static_cast<int>(f.channel));
        if (it == chans_.end() || !it->second->tx || f.payload.size() < 16) continue;
        Chan& ch = *it->second;
        size_t n = (f.payload.size() - 16) / bytes_per_sample(ch.fmt);
        size_t old = ch.txbuf.size();
        ch.txbuf.resize(old + n);
        iq_to_cf32(ch.fmt, f.payload.data() + 16, n, ch.txbuf.data() + old);
        ch.received += n;
      } else {
        ClientEvent e; e.kind = f.kind; e.channel = f.channel; e.data = std::move(f.payload);
        std::lock_guard<std::mutex> g(mu_);
        q_.push_back(std::move(e)); if (q_.size() > 8192) q_.pop_front();
        cv_.notify_all();
      }
    }
    int64_t now = plat::now_ms();
    if (now - last_rx > o_.idle_timeout_ms) break;
    if (o_.auto_ping && now - last_ping >= o_.ping_interval_ms) {
      last_ping = now;
      Json p = Json::object(); p.set("type", "ping").set("t", now);
      c.send_json(0, p);
    }
  }
  c.close();
  std::lock_guard<std::mutex> g(mu_);
  cv_.notify_all();
}

bool Client::next_event(ClientEvent& e, int ms) {
  std::unique_lock<std::mutex> lk(mu_);
  cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return !q_.empty() || !(c_ && c_->c.alive()); });
  if (q_.empty()) return false;
  e = std::move(q_.front()); q_.pop_front();
  return true;
}

bool Client::wait_json(const std::string& type, Json& out, int ms, int channel) {
  std::unique_lock<std::mutex> lk(mu_);
  bool found = false;
  auto match = [&]() {
    for (auto it = q_.begin(); it != q_.end(); ++it)
      if (it->kind == 0 && it->json["type"].as_str() == type && (channel < 0 || static_cast<int>(it->channel) == channel)) {
        out = it->json; q_.erase(it); found = true; return true;
      }
    return false;
  };
  cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return match() || !(c_ && c_->c.alive()); });
  return found;
}

bool Client::wait_kind(int kind, ClientEvent& out, int ms, int channel) {
  std::unique_lock<std::mutex> lk(mu_);
  bool found = false;
  auto match = [&]() {
    for (auto it = q_.begin(); it != q_.end(); ++it)
      if (it->kind == kind && (channel < 0 || static_cast<int>(it->channel) == channel)) { out = std::move(*it); q_.erase(it); found = true; return true; }
    return false;
  };
  cv_.wait_for(lk, std::chrono::milliseconds(ms), [&] { return match() || !(c_ && c_->c.alive()); });
  return found;
}

uint64_t Client::frames_received(int kind) const { return kind >= 0 && kind < 6 ? kinds_[kind].load() : 0; }

int Client::open(const std::string& mode, const std::string& dir, uint32_t rate, Format fmt, double centre_hz, std::string* error) {
  int ch;
  {
    std::lock_guard<std::mutex> g(mu_);
    ch = next_channel_++;
    auto c = std::make_shared<Chan>();
    c->tx = (dir == "tx"); c->fmt = fmt; c->rate = rate; c->centre = centre_hz;
    chans_[ch] = c;
  }
  Json o = Json::object();
  o.set("type", "open").set("channel", ch).set("mode", mode).set("dir", dir).set("rate", rate).set("format", format_name(fmt)).set("centre_hz", centre_hz);
  send_json(o);
  std::unique_lock<std::mutex> lk(mu_);
  ClientEvent e; bool got = false;
  auto match = [&]() {
    for (auto it = q_.begin(); it != q_.end(); ++it) {
      const std::string t = it->json["type"].as_str();
      if (it->kind == 0 && (t == "opened" || t == "error") && static_cast<int>(it->json["channel"].as_int()) == ch) { e = *it; q_.erase(it); got = true; return true; }
    }
    return false;
  };
  cv_.wait_for(lk, std::chrono::seconds(5), [&] { return match() || !(c_ && c_->c.alive()); });
  if (!got || e.json["type"].as_str() == "error") {
    if (error) *error = got ? e.json["code"].as_str() + ": " + e.json["text"].as_str() : "no answer";
    if (got) error_code_ = e.json["code"].as_str();
    chans_.erase(ch);
    return 0;
  }
  lk.unlock();
  if (dir == "tx" && o_.tx_auto_credit) grant_tx(ch, std::max<uint32_t>(1, rate / 2));
  return ch;
}

bool Client::close_channel(int ch) {
  Json j = Json::object(); j.set("type", "close").set("channel", ch);
  bool ok = send_json(j);
  std::lock_guard<std::mutex> g(mu_);
  chans_.erase(ch);
  return ok;
}
bool Client::set(int ch, const std::string& key, const Json& v) {
  Json j = Json::object(); j.set("type", "set").set("channel", ch).set("key", key).set("value", v); return send_json(j);
}
bool Client::start(int ch) { Json j = Json::object(); j.set("type", "start").set("channel", ch); return send_json(j); }
bool Client::stop(int ch) { Json j = Json::object(); j.set("type", "stop").set("channel", ch); return send_json(j); }
bool Client::show(const std::string& mode) { Json j = Json::object(); j.set("type", "show").set("mode", mode); return send_json(j); }

size_t Client::send_iq(int chn, const cf* iq, size_t n, double centre) {
  uint64_t counter, accept; Format fmt; double cen; uint64_t dropped_now = 0;
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = chans_.find(chn);
    if (it == chans_.end() || it->second->tx) return 0;
    Chan& c = *it->second;
    if (centre >= 0) c.centre = centre;
    cen = c.centre; fmt = c.fmt; counter = c.counter;
    accept = std::min<uint64_t>(n, c.credit);
    c.credit -= accept; c.counter += n;
    if (accept < n) { dropped_now = n - accept; c.dropped += dropped_now; }
  }
  std::vector<uint8_t> wire;
  for (uint64_t off = 0; off < accept;) {
    size_t m = static_cast<size_t>(std::min<uint64_t>(accept - off, 16384));
    wire.resize(m * bytes_per_sample(fmt));
    cf32_to_iq(fmt, iq + off, m, wire.data());
    std::vector<uint8_t> h; put_u64(h, counter + off); put_f64(h, cen);
    if (!c_ || !c_->c.send_frame2(KindIq, static_cast<uint32_t>(chn), h, wire.data(), wire.size())) return static_cast<size_t>(off);
    off += m;
  }
  if (dropped_now) {
    Json j = Json::object(); j.set("type", "dropped").set("channel", chn).set("samples", dropped_now); send_json(j);
  }
  return static_cast<size_t>(accept);
}

uint64_t Client::rx_credit(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->credit; }
uint64_t Client::rx_dropped(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->dropped; }
uint64_t Client::tx_underruns(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->underruns; }
uint64_t Client::tx_received(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->received; }
uint64_t Client::audio_credit_ms(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->audio_ms; }
uint64_t Client::video_credit_frames(int ch) const { std::lock_guard<std::mutex> g(mu_); auto it = chans_.find(ch); return it == chans_.end() ? 0 : it->second->video_frames; }

bool Client::grant_tx(int ch, uint64_t samples) {
  Json j = Json::object(); j.set("type", "credit").set("channel", ch).set("samples", samples); return send_json(j);
}

size_t Client::read_tx(int chn, cf* out, size_t n) {
  size_t m = 0, missing = 0;
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = chans_.find(chn);
    if (it == chans_.end() || !it->second->tx) { std::fill(out, out + n, cf(0, 0)); return 0; }
    Chan& c = *it->second;
    size_t avail = c.txbuf.size() - c.head;
    m = std::min(avail, n);
    std::copy(c.txbuf.begin() + c.head, c.txbuf.begin() + c.head + m, out);
    c.head += m;
    if (c.head > 65536 && c.head * 2 > c.txbuf.size()) { c.txbuf.erase(c.txbuf.begin(), c.txbuf.begin() + c.head); c.head = 0; }
    missing = n - m;
    c.underruns += missing;
  }
  std::fill(out + m, out + n, cf(0, 0));
  if (m && o_.tx_auto_credit) grant_tx(chn, m);
  if (missing) { Json j = Json::object(); j.set("type", "underrun").set("channel", chn).set("samples", missing); send_json(j); }
  return m;
}

bool Client::send_tx_audio(int chn, const float* pcm, size_t frames, uint32_t rate, uint8_t channels) {
  uint64_t ms = std::max<uint64_t>(1, frames * 1000 / std::max<uint32_t>(1, rate));
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = chans_.find(chn);
    if (it == chans_.end() || it->second->audio_ms < ms) return false;
    it->second->audio_ms -= ms;
  }
  std::vector<uint8_t> h, data(frames * channels * 4);
  put_u32(h, rate); h.push_back(channels);
  for (size_t i = 0; i < frames * channels; i++) { uint32_t u; std::memcpy(&u, &pcm[i], 4); for (int k = 0; k < 4; k++) data[4 * i + k] = (u >> (8 * k)) & 255; }
  return c_ && c_->c.send_frame2(KindAudio, static_cast<uint32_t>(chn), h, data.data(), data.size());
}

bool Client::send_tx_video_i420(int chn, uint16_t w, uint16_t h, uint64_t pts_us, const void* data, size_t n) {
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = chans_.find(chn);
    if (it == chans_.end() || it->second->video_frames < 1) return false;
    it->second->video_frames--;
  }
  std::vector<uint8_t> hd; hd.push_back(0); put_u16(hd, w); put_u16(hd, h); put_u64(hd, pts_us);
  return c_ && c_->c.send_frame2(KindVideo, static_cast<uint32_t>(chn), hd, data, n);
}

bool Client::send_data(int chn, bool is_text, const std::string& name, const void* d, size_t n) {
  std::vector<uint8_t> hd; hd.push_back(is_text ? 1 : 0); put_u16(hd, static_cast<uint16_t>(std::min<size_t>(name.size(), 65535)));
  hd.insert(hd.end(), name.begin(), name.begin() + std::min<size_t>(name.size(), 65535));
  return c_ && c_->c.send_frame2(KindData, static_cast<uint32_t>(chn), hd, d, n);
}

}  // namespace kalink
