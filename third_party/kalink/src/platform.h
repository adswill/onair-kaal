// KA Link: all OS-specific code lives in platform.cpp. CC0 1.0.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace kalink { namespace plat {

using Sock = intptr_t;
constexpr Sock kBad = -1;

void net_init();
Sock listen_local(int port, int* actual, std::string* err);   // 127.0.0.1 only; port 0 = pick one
Sock accept_timeout(Sock listener, int ms);                    // kBad on timeout/error
Sock connect_local(int port, int timeout_ms, std::string* err);
void shutdown_sock(Sock s);                                    // wakes blocked readers
void close_sock(Sock s);
long recv_timeout(Sock s, void* buf, size_t n, int ms);        // >0 bytes, 0 timeout, -1 closed/error
bool send_all(Sock s, const void* buf, size_t n, int timeout_ms);

std::string default_manifest_dir();
bool make_dirs(const std::string& path);
bool write_private_atomic(const std::string& path, const std::string& data);  // user-only, tmp + rename
bool remove_file(const std::string& path);
bool read_file(const std::string& path, std::string& out);
std::vector<std::string> list_json_files(const std::string& dir);  // full paths
unsigned file_mode_bits(const std::string& path);                  // POSIX permission bits, 0 on Windows/error
bool pid_alive(long pid);
long self_pid();
void random_bytes(void* p, size_t n);
int64_t now_ms();
void sleep_ms(int ms);

}}  // namespace kalink::plat
