// KA Link 1.0: server library for mode apps, plus a reference client (the OnAir side).
// CC0 1.0. Spec: docs/EXTERNAL-MODES.md. Only the C++17 standard library and OS sockets are used.
#pragma once
#include <atomic>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "kalink/json.h"

namespace kalink {

constexpr int kProtocolMajor = 1;
constexpr int kProtocolMinor = 0;
constexpr int kFallbackPort = 7373;

using cf = std::complex<float>;
enum class Format { cs16, cf32, cs8 };
enum Kind : uint8_t { KindJson = 0, KindIq = 1, KindAudio = 2, KindVideo = 3, KindImage = 4, KindData = 5 };

bool parse_format(const std::string& name, Format& out);
const char* format_name(Format f);
size_t bytes_per_sample(Format f);  // I and Q together
// Wire IQ (little endian) <-> complex float. cs16 scales by 1/32768, cs8 by 1/128; output clamps.
void iq_to_cf32(Format f, const uint8_t* in, size_t nsamples, cf* out);
void cf32_to_iq(Format f, const cf* in, size_t nsamples, uint8_t* out);
std::vector<std::string> all_caps();  // the caps list OnAir sends in hello

namespace detail { class Session; }
struct ModeHandler;
struct ClientConn;

// ---------------------------------------------------------------- server

// One open channel of one connected OnAir. Handed to your callbacks.
// Send methods are thread safe and return false once the connection is gone.
// Do not keep a Channel after your close callback returned.
class Channel {
 public:
  int id() const { return id_; }
  const std::string& mode() const { return mode_; }
  bool is_rx() const { return rx_; }
  bool is_tx() const { return !rx_; }
  uint32_t rate() const { return rate_; }
  Format format() const { return fmt_; }
  double centre_hz() const { return centre_.load(); }
  bool client_has_cap(const std::string& cap) const;

  bool send_audio(const float* interleaved, size_t frames, uint32_t rate, uint8_t channels = 1);
  bool send_video(uint8_t codec, uint16_t w, uint16_t h, uint64_t pts_us, const void* data, size_t n);
  bool send_image(uint8_t format, uint32_t id, const void* data, size_t n);
  bool send_data(bool is_text, const std::string& name, const void* data, size_t n);
  bool send_message(const std::string& type, Json body = Json::object());  // adds "type" and "channel"
  bool send_status(const Json& items);   // [{"key","text","lamp"}]
  bool send_log(const std::string& text);
  bool send_table(const std::string& name, const Json& columns, const Json& rows);
  bool send_map(const Json& marker);
  bool send_signal(const Json& fields);  // snr_db, locked, offset_hz, ...
  bool send_station(const Json& fields);
  bool send_tx_done();
  bool send_error(const std::string& code, const std::string& text);

  // rx: allow N more samples (manual credit). Automatic unless ModeHandler::auto_credit is false.
  bool grant(uint64_t samples);
  // tx live inputs (tx_inputs audio_live / video_live): allow OnAir to send more.
  bool grant_audio_ms(uint32_t ms);
  bool grant_video_frames(uint32_t frames);

  uint64_t dropped() const { return dropped_; }              // samples OnAir said it dropped (rx)
  uint64_t underruns() const { return underruns_; }          // zeros OnAir inserted (tx)
  uint64_t samples_received() const { return rx_samples_; }  // rx samples delivered to on_iq
  uint64_t gap_samples() const { return gap_; }              // rx counter jumps seen
  uint64_t samples_sent() const { return tx_samples_; }      // tx samples sent
  uint64_t short_pulls() const { return short_pulls_; }      // pull calls that returned fewer than asked
  uint64_t tx_credit() const { return tx_credit_; }
  bool started() const { return started_; }

  std::shared_ptr<void> user;  // yours

 private:
  friend class detail::Session;
  detail::Session* s_ = nullptr;
  int id_ = 0;
  std::string mode_;
  bool rx_ = true;
  uint32_t rate_ = 0;
  Format fmt_ = Format::cs16;
  std::atomic<double> centre_{0};
  std::shared_ptr<ModeHandler> h_;
  std::atomic<uint64_t> dropped_{0}, underruns_{0}, rx_samples_{0}, gap_{0}, tx_samples_{0}, short_pulls_{0}, tx_credit_{0};
  std::atomic<bool> started_{false};
  uint64_t rx_expected_ = 0, pending_grant_ = 0, window_ = 0;
};

// All callbacks run on the connection's thread: keep them short, never block in them for long
// (hand heavy work to your own thread). Every callback is optional.
struct ModeHandler {
  // KAAL change (see NOTICE-CHANGES): refuse a bad sample rate with error code "rate" (section 9 rule 2); the connection stays.
  std::function<bool(uint32_t rate, std::string& error_text)> check_rate;
  std::function<bool(Channel&, std::string& error_text)> open;  // false = refuse. Do not send results from here.
  std::function<void(Channel&)> close;
  std::function<void(Channel&)> start, stop;                      // tx
  std::function<void(Channel*, const std::string& key, const Json& value)> set;  // Channel* null = app-wide
  // rx: IQ as complex float. counter = index of first sample since open, dropped samples included.
  std::function<void(Channel&, const cf* iq, size_t n, uint64_t counter)> on_iq;
  // tx: fill out[0..n) and return how many you wrote (0 = nothing ready; OnAir inserts zeros).
  std::function<size_t(Channel&, cf* out, size_t n)> pull;
  // tx live inputs
  std::function<void(Channel&, const float* pcm, size_t frames, uint32_t rate, uint8_t channels)> on_audio;
  std::function<void(Channel&, uint8_t codec, uint16_t w, uint16_t h, uint64_t pts_us, const uint8_t* data, size_t n)> on_video;
  // a file or text sent by OnAir (kind 5)
  std::function<void(Channel&, bool is_text, const std::string& name, const uint8_t* data, size_t n)> on_data;
  bool auto_credit = true;  // rx: re-grant credit as on_iq returns
};

struct ServerConfig {
  std::string app_id;          // manifest file name; lower case, no spaces
  std::string name, version;
  int port = 0;                // 0 = any free port (normal); kFallbackPort for the token-less fallback
  bool require_token = true;   // false only together with a fixed fallback port
  bool write_manifest = true;
  std::string manifest_dir;    // empty = the OS default folder
  int ping_interval_ms = 2000;
  int idle_timeout_ms = 10000;
  int hello_timeout_ms = 5000;
};

class Server {
 public:
  explicit Server(ServerConfig cfg);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  // The mode description is the JSON object from the spec (id, name, rx, tx, rate, settings, ...).
  // May be called while running: connected clients get a new "modes" message.
  void add_mode(const Json& description, ModeHandler handler);
  void remove_mode(const std::string& id);
  // Set both before start(). They run on a connection thread.
  std::function<void(const std::string& mode)> on_show;  // "show" request: raise your window
  std::function<void(const std::string& key, const Json& value)> on_set;  // "set" on channel 0 (app-wide)

  bool start(std::string* error = nullptr);  // listens, writes the manifest
  void stop();                                // closes everything, removes the manifest
  int port() const { return port_; }
  const std::string& token() const { return token_; }
  const std::string& manifest_path() const { return manifest_path_; }
  int clients() const;
  uint64_t protocol_errors() const { return protocol_errors_; }

 private:
  friend class detail::Session;
  void accept_loop();
  void broadcast_modes();
  Json modes_json() const;
  ServerConfig cfg_;
  int port_ = 0;
  std::string token_, manifest_path_;
  intptr_t listener_ = -1;
  std::atomic<bool> running_{false};
  std::thread accept_thread_;
  mutable std::mutex mu_;
  std::vector<std::pair<Json, std::shared_ptr<ModeHandler>>> modes_;
  std::vector<std::shared_ptr<detail::Session>> sessions_;
  std::atomic<uint64_t> protocol_errors_{0};
};

// ---------------------------------------------------------------- reference client (the OnAir side)

struct AppManifest {
  std::string path, app, name, version, token;
  int port = 0, proto_major = 0, proto_minor = 0;
  long pid = 0;
};

struct ClientOptions {
  std::string client = "ka-link-client";
  std::string version = "1.0";
  std::vector<std::string> caps = all_caps();
  std::vector<int> protocol = {kProtocolMajor, kProtocolMinor};
  int connect_timeout_ms = 2000;
  bool auto_ping = true;      // send ping every ping_interval_ms
  bool answer_ping = true;
  int ping_interval_ms = 2000;
  int idle_timeout_ms = 10000;
  bool tx_auto_credit = true; // grant ~0.5 s on open and re-grant what read_tx consumed
};

struct ClientEvent {
  int kind = 0;           // Kind (0 = JSON in .json, others in .data without the frame header)
  uint32_t channel = 0;
  Json json;
  std::vector<uint8_t> data;
};

class Client {
 public:
  explicit Client(ClientOptions o = {});
  ~Client();
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  // Reads the manifest folder (empty = OS default); skips files whose pid is not running.
  static std::vector<AppManifest> discover(const std::string& dir = "");

  bool connect(const AppManifest& app, std::string* error = nullptr);
  bool connect(int port, const std::string& token, std::string* error = nullptr);  // sends hello, waits for welcome
  void disconnect();
  bool connected() const;
  const Json& welcome() const { return welcome_; }
  const std::string& error_code() const { return error_code_; }  // last error from the app ("token", "protocol", ...)

  // Opens a channel; returns its id (>0) or 0 with *error set.
  int open(const std::string& mode, const std::string& dir, uint32_t rate, Format fmt = Format::cs16,
           double centre_hz = 0, std::string* error = nullptr);
  bool close_channel(int ch);
  bool set(int ch, const std::string& key, const Json& value);
  bool start(int ch);
  bool stop(int ch);
  bool show(const std::string& mode);

  // rx: send IQ. Samples beyond the credit the app gave are dropped and reported. Returns samples sent.
  size_t send_iq(int ch, const cf* iq, size_t n, double centre_hz = -1);
  uint64_t rx_credit(int ch) const;
  uint64_t rx_dropped(int ch) const;

  // tx: take n samples; what the app has not delivered is zero filled and counted as underrun.
  size_t read_tx(int ch, cf* out, size_t n);
  bool grant_tx(int ch, uint64_t samples);
  uint64_t tx_underruns(int ch) const;
  uint64_t tx_received(int ch) const;
  // tx live inputs: only within the credit the app gave. Returns false when no credit.
  bool send_tx_audio(int ch, const float* pcm, size_t frames, uint32_t rate, uint8_t channels = 1);
  bool send_tx_video_i420(int ch, uint16_t w, uint16_t h, uint64_t pts_us, const void* data, size_t n);
  bool send_data(int ch, bool is_text, const std::string& name, const void* data, size_t n);
  uint64_t audio_credit_ms(int ch) const;
  uint64_t video_credit_frames(int ch) const;

  // Events: everything that is not handled inside (ping, credit, tx IQ).
  bool next_event(ClientEvent& e, int timeout_ms);
  bool wait_json(const std::string& type, Json& out, int timeout_ms, int channel = -1);
  bool wait_kind(int kind, ClientEvent& out, int timeout_ms, int channel = -1);
  uint64_t frames_received(int kind) const;

  bool send_json(const Json& j, uint32_t channel = 0);

 private:
  struct Chan;
  void reader();
  bool handshake(const std::string& token, std::string* error);
  ClientOptions o_;
  std::unique_ptr<ClientConn> c_;
  Json welcome_;
  std::string error_code_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  std::deque<ClientEvent> q_;
  std::map<int, std::shared_ptr<Chan>> chans_;
  int next_channel_ = 1;
  std::thread th_;
  std::atomic<bool> stop_{false};
  std::atomic<uint64_t> kinds_[6]{};
};

}  // namespace kalink
