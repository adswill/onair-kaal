// CC0 1.0
#include <algorithm>
#include <cmath>
#include <cstring>
#include "conn.h"
#include "kalink/kalink.h"

namespace kalink {

std::vector<std::string> all_caps() {
  return {"rx", "tx", "audio", "video", "video_av1", "image", "data", "map", "table", "status", "log",
          "signal", "station", "settings", "audio_live", "video_live"};
}

namespace detail {

class Session {
 public:
  Session(Server& srv, plat::Sock s) : srv_(srv), conn_(s) {}
  void start() { th_ = std::thread([this] { run(); }); }
  void kill() { conn_.close(); }
  void join() { if (th_.joinable()) th_.join(); }
  bool done() const { return done_; }
  Conn& conn() { return conn_; }
  bool has_cap(const std::string& c) const { return std::find(caps_.begin(), caps_.end(), c) != caps_.end(); }

 private:
  void error(const std::string& code, const std::string& text, int ch = 0) {
    Json e = Json::object();
    e.set("type", "error").set("code", code).set("text", text);
    if (ch) e.set("channel", ch);
    conn_.send_json(static_cast<uint32_t>(ch), e);
  }
  Channel* find(uint32_t id) { auto it = chans_.find(static_cast<int>(id)); return it == chans_.end() ? nullptr : it->second.get(); }
  void run();
  bool hello();
  void handle(Frame& f);
  void handle_json(const Json& j, uint32_t hdr_channel);
  void handle_open(const Json& j);
  void handle_iq(Frame& f);
  void handle_audio(Frame& f);
  void handle_video(Frame& f);
  void handle_data(Frame& f);
  void close_channel(int id);
  bool pump_tx();
  bool tx_waiting() {
    for (auto& kv : chans_) { Channel& c = *kv.second; if (!c.rx_ && c.started_ && c.tx_credit_ > 0) return true; }
    return false;
  }

  Server& srv_;
  Conn conn_;
  std::thread th_;
  std::atomic<bool> done_{false};
  std::vector<std::string> caps_;
  std::map<int, std::unique_ptr<Channel>> chans_;
  std::vector<cf> buf_;
  std::vector<uint8_t> wire_;
};

static bool ct_equal(const std::string& a, const std::string& b) {
  unsigned d = a.size() ^ b.size();
  for (size_t i = 0; i < a.size() && i < b.size(); i++) d |= static_cast<unsigned char>(a[i] ^ b[i]);
  return d == 0;
}

bool Session::hello() {
  Frame f;
  int64_t t0 = plat::now_ms();
  int r;
  do { r = conn_.poll_frame(f, 100); } while (r == 0 && plat::now_ms() - t0 < srv_.cfg_.hello_timeout_ms);
  if (r != 1) { if (r == 0) error("hello", "no hello received"); return false; }
  Json j;
  if (f.kind != KindJson || !Json::parse(std::string(f.payload.begin(), f.payload.end()), j) || j["type"].as_str() != "hello") {
    srv_.protocol_errors_++;
    error("hello", "the first message must be hello");
    return false;
  }
  const Json& p = j["protocol"];
  if (!p.at(0).is_num() || p.at(0).as_int() != kProtocolMajor) {
    srv_.protocol_errors_++;
    error("protocol", "this app speaks KA Link protocol major " + std::to_string(kProtocolMajor));
    return false;
  }
  if (srv_.cfg_.require_token && !ct_equal(j["token"].as_str(), srv_.token_)) {
    srv_.protocol_errors_++;
    error("token", "wrong token");
    return false;
  }
  for (auto& c : j["caps"].items()) if (c.is_str()) caps_.push_back(c.as_str());
  Json w = Json::object();
  w.set("type", "welcome").set("protocol", Json::array().push(kProtocolMajor).push(kProtocolMinor));
  w.set("app", srv_.cfg_.app_id).set("name", srv_.cfg_.name).set("version", srv_.cfg_.version);
  w.set("modes", srv_.modes_json());
  return conn_.send_json(0, w);
}

void Session::run() {
  if (hello()) {
    int64_t last_rx = plat::now_ms(), last_ping = last_rx;
    Frame f;
    while (conn_.alive() && srv_.running_) {
      int r = conn_.poll_frame(f, tx_waiting() ? 2 : 50);
      int guard = 0;
      while (r == 1) {
        last_rx = plat::now_ms();
        handle(f);
        if (++guard >= 256 || !conn_.alive()) break;
        r = conn_.poll_frame(f, 0);
      }
      if (r < 0) break;
      pump_tx();
      int64_t now = plat::now_ms();
      if (now - last_rx > srv_.cfg_.idle_timeout_ms) break;
      if (now - last_ping >= srv_.cfg_.ping_interval_ms) {
        last_ping = now;
        Json p = Json::object(); p.set("type", "ping").set("t", now);
        conn_.send_json(0, p);
      }
    }
  }
  if (conn_.bad_frames()) srv_.protocol_errors_++;
  std::vector<int> ids;
  for (auto& kv : chans_) ids.push_back(kv.first);
  for (int id : ids) close_channel(id);
  conn_.close();
  done_ = true;
}

void Session::close_channel(int id) {
  auto it = chans_.find(id);
  if (it == chans_.end()) return;
  Channel& c = *it->second;
  c.started_ = false;
  if (c.h_ && c.h_->close) c.h_->close(c);
  chans_.erase(it);
}

void Session::handle(Frame& f) {
  switch (f.kind) {
    case KindJson: {
      Json j;
      if (!Json::parse(std::string(f.payload.begin(), f.payload.end()), j) || !j.is_obj()) { srv_.protocol_errors_++; return; }
      handle_json(j, f.channel);
      break;
    }
    case KindIq: handle_iq(f); break;
    case KindAudio: handle_audio(f); break;
    case KindVideo: handle_video(f); break;
    case KindData: handle_data(f); break;
    default: break;  // unknown kinds are ignored
  }
}

void Session::handle_json(const Json& j, uint32_t hdr_channel) {
  const std::string type = j["type"].as_str();
  uint32_t ch = j["channel"].is_num() ? static_cast<uint32_t>(j["channel"].as_int()) : hdr_channel;
  if (type == "open") { handle_open(j); return; }
  if (type == "ping") { Json p = Json::object(); p.set("type", "pong").set("t", j["t"]); conn_.send_json(0, p); return; }
  if (type == "show") { if (srv_.on_show) srv_.on_show(j["mode"].as_str()); return; }
  if (type == "set" && ch == 0) { if (srv_.on_set) srv_.on_set(j["key"].as_str(), j["value"]); return; }
  Channel* c = find(ch);
  if (!c) return;  // unknown channel or unknown type: ignored
  if (type == "close") close_channel(static_cast<int>(ch));
  else if (type == "credit") {
    if (!c->rx_ && j["samples"].is_num()) {
      uint64_t cap = static_cast<uint64_t>(c->rate_) * 4;
      uint64_t add = static_cast<uint64_t>(std::max(0LL, j["samples"].as_int()));
      c->tx_credit_ = std::min<uint64_t>(c->tx_credit_ + add, cap);
    }
  }
  else if (type == "dropped") c->dropped_ += static_cast<uint64_t>(std::max(0LL, j["samples"].as_int()));
  else if (type == "underrun") c->underruns_ += static_cast<uint64_t>(std::max(0LL, j["samples"].as_int()));
  else if (type == "set") { if (c->h_->set) c->h_->set(c, j["key"].as_str(), j["value"]); }
  else if (type == "start") { if (!c->rx_) { c->started_ = true; if (c->h_->start) c->h_->start(*c); } }
  else if (type == "stop") { if (!c->rx_) { c->started_ = false; if (c->h_->stop) c->h_->stop(*c); } }
}

void Session::handle_open(const Json& j) {
  int id = static_cast<int>(j["channel"].as_int());
  if (id <= 0 || chans_.count(id) || chans_.size() >= 64) { error("channel", "bad or used channel id", id > 0 ? id : 0); return; }
  const std::string mode = j["mode"].as_str(), dir = j["dir"].as_str();
  Json desc; std::shared_ptr<ModeHandler> h;
  {
    std::lock_guard<std::mutex> g(srv_.mu_);
    for (auto& m : srv_.modes_) if (m.first["id"].as_str() == mode) { desc = m.first; h = m.second; }
  }
  if (!h) { error("mode", "unknown mode: " + mode, id); return; }
  if ((dir != "rx" && dir != "tx") || !desc[dir].as_bool(false)) { error("dir", "mode " + mode + " has no " + dir, id); return; }
  Format fmt = Format::cs16;
  if (j.contains("format") && !parse_format(j["format"].as_str(), fmt)) { error("format", "unknown IQ format", id); return; }
  const long long rate_in = j["rate"].is_num() ? j["rate"].as_int() : desc["rate"].as_int(0);   // KAAL change: a negative or huge number is a bad rate, not a wrapped one
  if (rate_in < 0 || rate_in > 4000000000LL) { error("rate", "bad sample rate", id); return; }
  uint32_t rate = static_cast<uint32_t>(rate_in);
  if (rate == 0) { error("rate", "no sample rate given", id); return; }
  { std::string why = "this mode cannot use that sample rate"; if (h->check_rate && !h->check_rate(rate, why)) { error("rate", why, id); return; } }   // KAAL change
  auto c = std::make_unique<Channel>();
  c->s_ = this; c->id_ = id; c->mode_ = mode; c->rx_ = (dir == "rx"); c->rate_ = rate; c->fmt_ = fmt;
  c->centre_ = j["centre_hz"].as_num(0); c->h_ = h; c->window_ = std::max<uint64_t>(1, rate / 2);
  Channel* raw = c.get();
  chans_[id] = std::move(c);
  std::string why = "the mode refused to open";
  if (h->open && !h->open(*raw, why)) { chans_.erase(id); error("open", why, id); return; }
  Json o = Json::object();
  o.set("type", "opened").set("channel", id).set("mode", mode).set("rate", rate).set("format", format_name(fmt));
  conn_.send_json(static_cast<uint32_t>(id), o);
  if (raw->rx_) raw->grant(raw->window_);  // first credit: about 0.5 s
}

void Session::handle_iq(Frame& f) {
  Channel* c = find(f.channel);
  if (!c || !c->rx_ || f.payload.size() < 16) return;
  const uint8_t* p = f.payload.data();
  uint64_t counter = get_u64(p);
  double centre = get_f64(p + 8);
  if (std::isfinite(centre)) c->centre_ = centre;
  size_t bps = bytes_per_sample(c->fmt_);
  size_t n = (f.payload.size() - 16) / bps;
  if (!n) return;
  if (counter > c->rx_expected_) c->gap_ += counter - c->rx_expected_;
  c->rx_expected_ = counter + n;
  buf_.resize(n);
  iq_to_cf32(c->fmt_, p + 16, n, buf_.data());
  c->rx_samples_ += n;
  if (c->h_->on_iq) c->h_->on_iq(*c, buf_.data(), n, counter);
  if (c->h_->auto_credit) {
    c->pending_grant_ += n;
    if (c->pending_grant_ >= std::max<uint64_t>(1, c->window_ / 8)) { uint64_t g = c->pending_grant_; c->pending_grant_ = 0; c->grant(g); }
  }
}

void Session::handle_audio(Frame& f) {
  Channel* c = find(f.channel);
  if (!c || f.payload.size() < 5 || !c->h_->on_audio) return;
  uint32_t rate = get_u32(f.payload.data());
  uint8_t chn = f.payload[4];
  if (!chn) return;
  size_t frames = (f.payload.size() - 5) / (4u * chn);
  std::vector<float> pcm(frames * chn);
  for (size_t i = 0; i < pcm.size(); i++) { uint32_t u = get_u32(f.payload.data() + 5 + 4 * i); std::memcpy(&pcm[i], &u, 4); }
  c->h_->on_audio(*c, pcm.data(), frames, rate, chn);
}

void Session::handle_video(Frame& f) {
  Channel* c = find(f.channel);
  if (!c || f.payload.size() < 13 || !c->h_->on_video) return;
  const uint8_t* p = f.payload.data();
  c->h_->on_video(*c, p[0], get_u16(p + 1), get_u16(p + 3), get_u64(p + 5), p + 13, f.payload.size() - 13);
}

void Session::handle_data(Frame& f) {
  Channel* c = find(f.channel);
  if (!c || f.payload.size() < 3 || !c->h_->on_data) return;
  const uint8_t* p = f.payload.data();
  size_t nl = get_u16(p + 1);
  if (3 + nl > f.payload.size()) return;
  c->h_->on_data(*c, p[0] == 1, std::string(reinterpret_cast<const char*>(p + 3), nl), p + 3 + nl, f.payload.size() - 3 - nl);
}

bool Session::pump_tx() {
  bool any = false;
  for (auto& kv : chans_) {
    Channel& c = *kv.second;
    if (c.rx_ || !c.started_ || !c.h_->pull) continue;
    for (int it = 0; it < 4 && c.tx_credit_ > 0 && c.started_; it++) {
      size_t chunk = std::min<size_t>(65536, std::max<size_t>(256, c.rate_ / 50));
      size_t n = static_cast<size_t>(std::min<uint64_t>(c.tx_credit_, chunk));
      buf_.resize(n);
      size_t m = c.h_->pull(c, buf_.data(), n);
      if (m > n) m = n;
      if (m < n) c.short_pulls_++;
      if (m == 0) break;
      wire_.resize(m * bytes_per_sample(c.fmt_));
      cf32_to_iq(c.fmt_, buf_.data(), m, wire_.data());
      std::vector<uint8_t> hd;
      put_u64(hd, c.tx_samples_);
      put_f64(hd, c.centre_);
      if (!conn_.send_frame2(KindIq, static_cast<uint32_t>(c.id_), hd, wire_.data(), wire_.size())) return any;
      c.tx_samples_ += m;
      c.tx_credit_ -= std::min<uint64_t>(m, c.tx_credit_);
      any = true;
    }
  }
  return any;
}

}  // namespace detail

// ---- Channel

bool Channel::client_has_cap(const std::string& cap) const { return s_->has_cap(cap); }

bool Channel::send_message(const std::string& type, Json body) {
  if (!body.is_obj()) body = Json::object();
  body.set("type", type).set("channel", id_);
  return s_->conn().send_json(static_cast<uint32_t>(id_), body);
}
bool Channel::send_audio(const float* pcm, size_t frames, uint32_t rate, uint8_t channels) {
  std::vector<uint8_t> h, data(frames * channels * 4);
  put_u32(h, rate); h.push_back(channels);
  for (size_t i = 0; i < frames * channels; i++) { uint32_t u; std::memcpy(&u, &pcm[i], 4); for (int k = 0; k < 4; k++) data[4 * i + k] = (u >> (8 * k)) & 255; }
  return s_->conn().send_frame2(KindAudio, static_cast<uint32_t>(id_), h, data.data(), data.size());
}
bool Channel::send_video(uint8_t codec, uint16_t w, uint16_t h, uint64_t pts_us, const void* d, size_t n) {
  std::vector<uint8_t> hd; hd.push_back(codec); put_u16(hd, w); put_u16(hd, h); put_u64(hd, pts_us);
  return s_->conn().send_frame2(KindVideo, static_cast<uint32_t>(id_), hd, d, n);
}
bool Channel::send_image(uint8_t format, uint32_t id, const void* d, size_t n) {
  std::vector<uint8_t> hd; hd.push_back(format); put_u32(hd, id);
  return s_->conn().send_frame2(KindImage, static_cast<uint32_t>(id_), hd, d, n);
}
bool Channel::send_data(bool is_text, const std::string& name, const void* d, size_t n) {
  std::vector<uint8_t> hd; hd.push_back(is_text ? 1 : 0); put_u16(hd, static_cast<uint16_t>(std::min<size_t>(name.size(), 65535)));
  hd.insert(hd.end(), name.begin(), name.begin() + std::min<size_t>(name.size(), 65535));
  return s_->conn().send_frame2(KindData, static_cast<uint32_t>(id_), hd, d, n);
}
bool Channel::send_status(const Json& items) { Json b = Json::object(); b.set("items", items); return send_message("status", b); }
bool Channel::send_log(const std::string& text) { Json b = Json::object(); b.set("text", text); return send_message("log", b); }
bool Channel::send_table(const std::string& name, const Json& columns, const Json& rows) {
  Json b = Json::object(); b.set("name", name).set("columns", columns).set("rows", rows); return send_message("table", b);
}
bool Channel::send_map(const Json& m) { return send_message("map", m); }
bool Channel::send_signal(const Json& s) { return send_message("signal", s); }
bool Channel::send_station(const Json& s) { return send_message("station", s); }
bool Channel::send_tx_done() { return send_message("tx_done"); }
bool Channel::send_error(const std::string& code, const std::string& text) {
  Json b = Json::object(); b.set("code", code).set("text", text); return send_message("error", b);
}
bool Channel::grant(uint64_t samples) { Json b = Json::object(); b.set("samples", samples); return send_message("credit", b); }
bool Channel::grant_audio_ms(uint32_t ms) { Json b = Json::object(); b.set("input", "audio").set("ms", ms); return send_message("credit", b); }
bool Channel::grant_video_frames(uint32_t n) { Json b = Json::object(); b.set("input", "video").set("frames", n); return send_message("credit", b); }

// ---- Server

Server::Server(ServerConfig cfg) : cfg_(std::move(cfg)) {}
Server::~Server() { stop(); }

void Server::add_mode(const Json& d, ModeHandler h) {
  {
    std::lock_guard<std::mutex> g(mu_);
    auto sp = std::make_shared<ModeHandler>(std::move(h));
    for (auto& m : modes_) if (m.first["id"].as_str() == d["id"].as_str()) { m = {d, sp}; sp = nullptr; break; }
    if (sp) modes_.emplace_back(d, sp);
  }
  broadcast_modes();
}
void Server::remove_mode(const std::string& id) {
  {
    std::lock_guard<std::mutex> g(mu_);
    modes_.erase(std::remove_if(modes_.begin(), modes_.end(), [&](auto& m) { return m.first["id"].as_str() == id; }), modes_.end());
  }
  broadcast_modes();
}
Json Server::modes_json() const {
  std::lock_guard<std::mutex> g(mu_);
  Json a = Json::array();
  for (auto& m : modes_) a.push(m.first);
  return a;
}
void Server::broadcast_modes() {
  if (!running_) return;
  Json m = Json::object(); m.set("type", "modes").set("modes", modes_json());
  std::vector<std::shared_ptr<detail::Session>> s;
  { std::lock_guard<std::mutex> g(mu_); s = sessions_; }
  for (auto& x : s) if (!x->done()) x->conn().send_json(0, m);
}
int Server::clients() const {
  std::lock_guard<std::mutex> g(mu_);
  int n = 0; for (auto& s : sessions_) if (!s->done()) n++;
  return n;
}

bool Server::start(std::string* error) {
  if (running_) return true;
  std::string err;
  for (char ch : cfg_.app_id) if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) {
    if (error) *error = "app_id must be lower case letters, digits, - or _"; return false;
  }
  if (cfg_.app_id.empty()) { if (error) *error = "app_id is empty"; return false; }
  plat::net_init();
  plat::Sock l = plat::listen_local(cfg_.port, &port_, &err);
  if (l == plat::kBad) { if (error) *error = err; return false; }
  listener_ = l;
  unsigned char r[16]; plat::random_bytes(r, sizeof r);
  static const char* hx = "0123456789abcdef";
  token_.clear();
  for (unsigned char b : r) { token_ += hx[b >> 4]; token_ += hx[b & 15]; }
  if (cfg_.write_manifest) {
    std::string dir = cfg_.manifest_dir.empty() ? plat::default_manifest_dir() : cfg_.manifest_dir;
    if (!plat::make_dirs(dir)) { plat::close_sock(l); if (error) *error = "cannot create " + dir; return false; }
    Json m = Json::object();
    m.set("app", cfg_.app_id).set("name", cfg_.name).set("version", cfg_.version);
    m.set("protocol", Json::array().push(kProtocolMajor).push(kProtocolMinor));
    m.set("port", port_).set("token", cfg_.require_token ? token_ : std::string()).set("pid", static_cast<long long>(plat::self_pid()));
    manifest_path_ = dir + "/" + cfg_.app_id + ".json";
    if (!plat::write_private_atomic(manifest_path_, m.dump() + "\n")) {
      plat::close_sock(l); manifest_path_.clear();
      if (error) *error = "cannot write the manifest in " + dir; return false;
    }
  }
  running_ = true;
  accept_thread_ = std::thread([this] { accept_loop(); });
  return true;
}

void Server::accept_loop() {
  while (running_) {
    plat::Sock c = plat::accept_timeout(listener_, 100);
    std::vector<std::shared_ptr<detail::Session>> dead;
    {
      std::lock_guard<std::mutex> g(mu_);
      for (auto it = sessions_.begin(); it != sessions_.end();) {
        if ((*it)->done()) { dead.push_back(*it); it = sessions_.erase(it); } else ++it;
      }
    }
    for (auto& d : dead) d->join();
    if (c == plat::kBad) continue;
    auto s = std::make_shared<detail::Session>(*this, c);
    { std::lock_guard<std::mutex> g(mu_); sessions_.push_back(s); }
    s->start();
  }
}

void Server::stop() {
  if (!running_.exchange(false)) return;
  if (accept_thread_.joinable()) accept_thread_.join();
  plat::close_sock(listener_);
  std::vector<std::shared_ptr<detail::Session>> s;
  { std::lock_guard<std::mutex> g(mu_); s.swap(sessions_); }
  for (auto& x : s) x->kill();
  for (auto& x : s) x->join();
  if (!manifest_path_.empty()) { plat::remove_file(manifest_path_); manifest_path_.clear(); }
}

}  // namespace kalink
