// CC0 1.0
#include "platform.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <process.h>   // _getpid
#include <bcrypt.h>
#include <direct.h>
#include <process.h>
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace kalink { namespace plat {

#ifdef _WIN32
static SOCKET S(Sock s) { return static_cast<SOCKET>(s); }
static Sock FromS(SOCKET s) { return s == INVALID_SOCKET ? kBad : static_cast<Sock>(s); }
#else
static int S(Sock s) { return static_cast<int>(s); }
static Sock FromS(int s) { return s < 0 ? kBad : static_cast<Sock>(s); }
#endif

void net_init() {
#ifdef _WIN32
  static bool done = [] { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); return true; }();
  (void)done;
#else
  static bool done = [] { signal(SIGPIPE, SIG_IGN); return true; }();
  (void)done;
#endif
}

static bool wait_fd(Sock s, bool write, int ms) {
#ifdef _WIN32
  WSAPOLLFD p; p.fd = S(s); p.events = write ? POLLWRNORM : POLLRDNORM; p.revents = 0;
  int r = WSAPoll(&p, 1, ms);
#else
  struct pollfd p; p.fd = S(s); p.events = write ? POLLOUT : POLLIN; p.revents = 0;
  int r = poll(&p, 1, ms);
#endif
  return r > 0;
}

static void set_nonblock(Sock s, bool on) {
#ifdef _WIN32
  u_long m = on ? 1 : 0; ioctlsocket(S(s), FIONBIO, &m);
#else
  int f = fcntl(S(s), F_GETFL, 0); fcntl(S(s), F_SETFL, on ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK));
#endif
}

Sock listen_local(int port, int* actual, std::string* err) {
  net_init();
  Sock s = FromS(::socket(AF_INET, SOCK_STREAM, 0));
  if (s == kBad) { if (err) *err = "socket failed"; return kBad; }
  int one = 1;
#ifndef _WIN32
  setsockopt(S(s), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#endif
  sockaddr_in a; std::memset(&a, 0, sizeof a);
  a.sin_family = AF_INET; a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (::bind(S(s), reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(S(s), 16) != 0) {
    if (err) *err = "cannot listen on 127.0.0.1:" + std::to_string(port);
    close_sock(s); return kBad;
  }
  socklen_t l = sizeof a;
  getsockname(S(s), reinterpret_cast<sockaddr*>(&a), &l);
  if (actual) *actual = ntohs(a.sin_port);
  set_nonblock(s, true);
  return s;
}

Sock accept_timeout(Sock l, int ms) {
  if (!wait_fd(l, false, ms)) return kBad;
  Sock c = FromS(::accept(S(l), nullptr, nullptr));
  if (c != kBad) {
    set_nonblock(c, true);
    int one = 1; setsockopt(S(c), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
  }
  return c;
}

Sock connect_local(int port, int timeout_ms, std::string* err) {
  net_init();
  Sock s = FromS(::socket(AF_INET, SOCK_STREAM, 0));
  if (s == kBad) { if (err) *err = "socket failed"; return kBad; }
  set_nonblock(s, true);
  sockaddr_in a; std::memset(&a, 0, sizeof a);
  a.sin_family = AF_INET; a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int r = ::connect(S(s), reinterpret_cast<sockaddr*>(&a), sizeof a);
  bool ok = (r == 0);
  if (!ok) {
    if (wait_fd(s, true, timeout_ms)) {
      int e = 0; socklen_t el = sizeof e;
      getsockopt(S(s), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&e), &el);
      ok = (e == 0);
    }
  }
  if (!ok) { if (err) *err = "cannot connect to 127.0.0.1:" + std::to_string(port); close_sock(s); return kBad; }
  int one = 1; setsockopt(S(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
  return s;
}

void shutdown_sock(Sock s) {
#ifdef _WIN32
  ::shutdown(S(s), SD_BOTH);
#else
  ::shutdown(S(s), SHUT_RDWR);
#endif
}
void close_sock(Sock s) {
#ifdef _WIN32
  ::closesocket(S(s));
#else
  ::close(S(s));
#endif
}

long recv_timeout(Sock s, void* buf, size_t n, int ms) {
  if (!wait_fd(s, false, ms)) return 0;
  long r = static_cast<long>(::recv(S(s), static_cast<char*>(buf), static_cast<int>(n > 1u << 20 ? 1u << 20 : n), 0));
  if (r > 0) return r;
  if (r == 0) return -1;
#ifdef _WIN32
  int e = WSAGetLastError(); return e == WSAEWOULDBLOCK ? 0 : -1;
#else
  return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
#endif
}

bool send_all(Sock s, const void* buf, size_t n, int timeout_ms) {
  const char* p = static_cast<const char*>(buf);
  int64_t deadline = now_ms() + timeout_ms;
  while (n) {
    long r = static_cast<long>(::send(S(s), p, static_cast<int>(n > 1u << 20 ? 1u << 20 : n), 0));
    if (r > 0) { p += r; n -= static_cast<size_t>(r); continue; }
    bool again;
#ifdef _WIN32
    again = (r < 0 && WSAGetLastError() == WSAEWOULDBLOCK);
#else
    again = (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR));
#endif
    if (!again) return false;
    int64_t left = deadline - now_ms();
    if (left <= 0 || !wait_fd(s, true, static_cast<int>(left > 200 ? 200 : left))) { if (now_ms() >= deadline) return false; }
  }
  return true;
}

std::string default_manifest_dir() {
#ifdef _WIN32
  const char* l = std::getenv("LOCALAPPDATA");
  return std::string(l ? l : ".") + "\\KA Link\\apps";
#elif defined(__APPLE__)
  const char* h = std::getenv("HOME");
  if (!h) { struct passwd* pw = getpwuid(getuid()); h = pw ? pw->pw_dir : "."; }
  return std::string(h) + "/Library/Application Support/KA Link/apps";
#else
  const char* x = std::getenv("XDG_RUNTIME_DIR");
  if (x && *x) return std::string(x) + "/ka-link/apps";
  const char* h = std::getenv("HOME");
  if (!h) { struct passwd* pw = getpwuid(getuid()); h = pw ? pw->pw_dir : "."; }
  return std::string(h) + "/.local/state/ka-link/apps";
#endif
}

bool make_dirs(const std::string& path) {
  for (size_t i = 1; i <= path.size(); i++) {
    if (i == path.size() || path[i] == '/' || path[i] == '\\') {
      std::string d = path.substr(0, i);
      if (d.empty() || d.back() == ':') continue;
#ifdef _WIN32
      _mkdir(d.c_str());
#else
      mkdir(d.c_str(), 0700);
#endif
    }
  }
#ifdef _WIN32
  DWORD a = GetFileAttributesA(path.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
  struct stat st; return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

bool write_private_atomic(const std::string& path, const std::string& data) {
  std::string tmp = path + ".tmp" + std::to_string(self_pid());
#ifdef _WIN32
  FILE* f = std::fopen(tmp.c_str(), "wb");   // %LOCALAPPDATA% is already per-user
  if (!f) return false;
  bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
  ok = (std::fclose(f) == 0) && ok;
  if (!ok) { DeleteFileA(tmp.c_str()); return false; }
  if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileA(tmp.c_str()); return false; }
  return true;
#else
  int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) return false;
  fchmod(fd, 0600);
  size_t off = 0;
  while (off < data.size()) {
    ssize_t w = ::write(fd, data.data() + off, data.size() - off);
    if (w <= 0) { ::close(fd); ::unlink(tmp.c_str()); return false; }
    off += static_cast<size_t>(w);
  }
  ::close(fd);
  if (::rename(tmp.c_str(), path.c_str()) != 0) { ::unlink(tmp.c_str()); return false; }
  return true;
#endif
}

bool remove_file(const std::string& path) { return std::remove(path.c_str()) == 0; }

bool read_file(const std::string& path, std::string& out) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  char b[4096]; size_t n; out.clear();
  while ((n = std::fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  std::fclose(f);
  return true;
}

std::vector<std::string> list_json_files(const std::string& dir) {
  std::vector<std::string> v;
#ifdef _WIN32
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA((dir + "\\*.json").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return v;
  do { v.push_back(dir + "\\" + fd.cFileName); } while (FindNextFileA(h, &fd));
  FindClose(h);
#else
  DIR* d = opendir(dir.c_str());
  if (!d) return v;
  while (struct dirent* e = readdir(d)) {
    std::string n = e->d_name;
    if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0) v.push_back(dir + "/" + n);
  }
  closedir(d);
#endif
  return v;
}

unsigned file_mode_bits(const std::string& path) {
#ifdef _WIN32
  (void)path; return 0;
#else
  struct stat st; if (stat(path.c_str(), &st) != 0) return 0;
  return st.st_mode & 0777;
#endif
}

bool pid_alive(long pid) {
  if (pid <= 0) return false;
#ifdef _WIN32
  HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
  if (!h) return false;
  DWORD code = 0; bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
  CloseHandle(h);
  return alive;
#else
  return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM;
#endif
}

long self_pid() {
#ifdef _WIN32
  return static_cast<long>(_getpid());
#else
  return static_cast<long>(getpid());
#endif
}

void random_bytes(void* p, size_t n) {
#ifdef _WIN32
  BCryptGenRandom(nullptr, static_cast<PUCHAR>(p), static_cast<ULONG>(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
#else
  FILE* f = std::fopen("/dev/urandom", "rb");
  size_t got = f ? std::fread(p, 1, n, f) : 0;
  if (f) std::fclose(f);
  if (got != n) std::abort();  // never fall back to a weak token
#endif
}

int64_t now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

}}  // namespace kalink::plat
