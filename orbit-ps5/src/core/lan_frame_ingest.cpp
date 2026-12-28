// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/lan_frame_ingest.hpp"

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace orbit {

namespace {

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

std::int64_t monotonic_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::int64_t wall_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string to_lower_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string trim_ows(std::string s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
    s.pop_back();
  }
  return s;
}

bool send_response(int fd,
                   int status_code,
                   const char* reason,
                   const std::string& json_body,
                   int retry_after_sec = 0) {
  std::ostringstream oss;
  oss << "HTTP/1.1 " << status_code << " " << reason << "\r\n"
      << "Content-Type: application/json\r\n"
      << "Content-Length: " << json_body.size() << "\r\n"
      << "X-Content-Type-Options: nosniff\r\n"
      << "Cache-Control: no-store\r\n";
  if (retry_after_sec > 0) {
    oss << "Retry-After: " << retry_after_sec << "\r\n";
  }
  oss << "Connection: close\r\n\r\n" << json_body;
  const std::string raw = oss.str();
  std::size_t sent = 0;
  while (sent < raw.size()) {
    const ssize_t n = send(fd, raw.data() + sent, raw.size() - sent, kSendFlags);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

bool has_prefix(const std::string& s, const char* p) {
  const std::size_t n = std::strlen(p);
  return s.size() >= n && s.compare(0, n, p) == 0;
}

bool is_canonical_child_of(const std::string& dir, const std::string& candidate) {
  if (dir.empty() || candidate.empty()) return false;
  const std::string prefix = (dir.back() == '/') ? dir : (dir + "/");
  return candidate.size() > prefix.size() && candidate.compare(0, prefix.size(), prefix) == 0;
}

bool extract_bearer_token(const std::string& auth_header, std::string& token_out) {
  token_out.clear();
  const std::string trimmed = trim_ows(auth_header);
  if (trimmed.size() < 8) return false;
  const std::string scheme = to_lower_copy(trimmed.substr(0, 7));
  if (scheme != "bearer ") return false;
  token_out = trim_ows(trimmed.substr(7));
  return !token_out.empty();
}

bool is_lan_managed_file(const std::string& name) {
  if (!is_safe_basename(name) || !has_prefix(name, "lan_")) return false;
  const std::string lower = to_lower_copy(name);
  const auto ends_with = [&](const char* ext) {
    const std::size_t n = std::strlen(ext);
    return lower.size() > n && lower.compare(lower.size() - n, n, ext) == 0;
  };
  return ends_with(".jpg") || ends_with(".png");
}

bool resolve_capture_dir(const std::string& raw_dir, std::string& canonical_out, std::string& err) {
  if (raw_dir.empty()) {
    err = "Capture directory is required";
    return false;
  }
  if (raw_dir.find('\0') != std::string::npos) {
    err = "Capture directory contains invalid character";
    return false;
  }
  struct stat st {};
  if (lstat(raw_dir.c_str(), &st) != 0) {
    if (mkdir(raw_dir.c_str(), 0700) != 0 && errno != EEXIST) {
      err = "Capture directory does not exist and could not be created";
      return false;
    }
    if (lstat(raw_dir.c_str(), &st) != 0) {
      err = "Capture directory is not accessible";
      return false;
    }
  }
  if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
    err = "Capture path must be a real directory (not a symlink or file)";
    return false;
  }
  char resolved[PATH_MAX];
  if (realpath(raw_dir.c_str(), resolved) == nullptr) {
    err = "Failed to resolve canonical capture directory path";
    return false;
  }
  canonical_out = resolved;
  return true;
}

std::string json_escape_simple(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    if (c == '\\' || c == '"') {
      out.push_back('\\');
      out.push_back(c);
    } else if (static_cast<unsigned char>(c) >= 0x20) {
      out.push_back(c);
    }
  }
  return out;
}

struct TempFileGuard {
  std::string path;
  bool active = false;
  ~TempFileGuard() {
    if (active && !path.empty()) {
      std::remove(path.c_str());
    }
  }
  void dismiss() { active = false; }
};

}  // namespace

LanFrameIngestServer::~LanFrameIngestServer() {
  stop();
  invalidate_auth_token();
}

bool LanFrameIngestServer::constant_time_equals(const std::string& a, const std::string& b) {
  const std::size_t max_len = std::max(a.size(), b.size());
  unsigned char diff = (a.size() == b.size()) ? 0u : 1u;
  for (std::size_t i = 0; i < max_len; ++i) {
    const unsigned char ca = (i < a.size()) ? static_cast<unsigned char>(a[i]) : 0u;
    const unsigned char cb = (i < b.size()) ? static_cast<unsigned char>(b[i]) : 0u;
    diff |= static_cast<unsigned char>(ca ^ cb);
  }
  return diff == 0u;
}

bool LanFrameIngestServer::is_private_or_loopback_ipv4(const std::string& ipv4) {
  struct in_addr addr {};
  if (inet_pton(AF_INET, ipv4.c_str(), &addr) != 1) return false;
  const std::uint32_t ip = ntohl(addr.s_addr);
  const std::uint32_t b0 = (ip >> 24) & 0xFFu;
  const std::uint32_t b1 = (ip >> 16) & 0xFFu;
  if (b0 == 127u) return true;                                  // 127.0.0.0/8 loopback
  if (b0 == 10u) return true;                                   // 10.0.0.0/8 RFC1918
  if (b0 == 172u && b1 >= 16u && b1 <= 31u) return true;        // 172.16.0.0/12 RFC1918
  if (b0 == 192u && b1 == 168u) return true;                    // 192.168.0.0/16 RFC1918
  if (b0 == 169u && b1 == 254u) return true;                    // 169.254.0.0/16 link-local
  return false;
}

bool LanFrameIngestServer::generate_secure_auth_token(std::string& token_out,
                                                      std::string& error_out) {
  token_out.clear();
  unsigned char raw[24]{};  // 192 bits of entropy
  const int fd = open("/dev/urandom", O_RDONLY);
  if (fd < 0) {
    error_out = "Unable to open OS CSPRNG (/dev/urandom) for token generation";
    return false;
  }
  std::size_t got = 0;
  while (got < sizeof(raw)) {
    const ssize_t n = read(fd, raw + got, sizeof(raw) - got);
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      error_out = "Failed reading random bytes from OS CSPRNG";
      return false;
    }
    if (n == 0) {
      close(fd);
      error_out = "Unexpected EOF reading OS CSPRNG";
      return false;
    }
    got += static_cast<std::size_t>(n);
  }
  close(fd);

  static constexpr char kHex[] = "0123456789abcdef";
  token_out.reserve(sizeof(raw) * 2u);
  for (unsigned char b : raw) {
    token_out.push_back(kHex[(b >> 4) & 0x0Fu]);
    token_out.push_back(kHex[b & 0x0Fu]);
  }
  return true;
}

bool LanFrameIngestServer::save_auth_token_file(const std::string& path,
                                                const std::string& token,
                                                std::string& error_out) {
  if (path.empty() || path.find('\0') != std::string::npos) {
    error_out = "Invalid token file path";
    return false;
  }
  if (token.size() < kMinAuthTokenLength) {
    error_out = "Refusing to save weak auth token";
    return false;
  }
  struct stat st {};
  if (lstat(path.c_str(), &st) == 0 && !S_ISREG(st.st_mode)) {
    error_out = "Refusing to overwrite non-regular token file";
    return false;
  }
  const std::string tmp = path + ".tmp";
  struct stat tst {};
  if (lstat(tmp.c_str(), &tst) == 0 && !S_ISREG(tst.st_mode)) {
    error_out = "Refusing to write temp token file over symlink";
    return false;
  }
  TempFileGuard tg{tmp, true};
  const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0) {
    error_out = "Unable to open temp token file for writing";
    return false;
  }
  const std::string data = token + "\n";
  std::size_t off = 0;
  while (off < data.size()) {
    const ssize_t n = write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      error_out = "Failed writing token file";
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)chmod(tmp.c_str(), 0600);
  close(fd);
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    error_out = "Failed finalizing token file";
    return false;
  }
  tg.dismiss();
  return true;
}

bool LanFrameIngestServer::load_auth_token_file(const std::string& path,
                                                std::string& token_out,
                                                std::string& error_out) {
  token_out.clear();
  struct stat st {};
  if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    error_out = "Token file missing or not a regular file";
    return false;
  }
  if (st.st_size <= 0 || st.st_size > 1024) {
    error_out = "Token file has invalid size";
    return false;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    error_out = "Unable to open token file";
    return false;
  }
  std::string line;
  std::getline(in, line);
  line = trim_ows(line);
  if (line.size() < kMinAuthTokenLength) {
    error_out = "Stored token is shorter than minimum length";
    return false;
  }
  token_out = std::move(line);
  return true;
}

bool LanFrameIngestServer::rotate_auth_token(const std::string& new_token, std::string& error_out) {
  if (new_token.size() < kMinAuthTokenLength) {
    error_out = "New auth token must be at least 16 characters";
    return false;
  }
  {
    std::lock_guard<std::mutex> lock(token_mutex_);
    active_auth_token_ = new_token;
    token_valid_ = true;
  }
  ++token_rotations_;
  return true;
}

void LanFrameIngestServer::invalidate_auth_token() {
  std::lock_guard<std::mutex> lock(token_mutex_);
  std::fill(active_auth_token_.begin(), active_auth_token_.end(), '\0');
  active_auth_token_.clear();
  if (token_valid_) {
    token_valid_ = false;
    ++token_invalidations_;
  }
}

bool LanFrameIngestServer::has_valid_token() const {
  std::lock_guard<std::mutex> lock(token_mutex_);
  return token_valid_ && active_auth_token_.size() >= kMinAuthTokenLength;
}

bool LanFrameIngestServer::start(const LanFrameIngestConfig& config,
                                 FrameCallback on_frame_accepted,
                                 std::string& error_out) {
  stop();

  // Fail closed when authentication is missing or weak.
  if (config.auth_token.size() < kMinAuthTokenLength) {
    error_out = "LAN frame ingest requires an auth token of at least 16 characters";
    return false;
  }
  if (config.max_upload_bytes == 0 || config.max_concurrent_uploads == 0) {
    error_out = "Invalid upload size or concurrency limit";
    return false;
  }
  const std::string bind_host = config.bind_host.empty() ? "127.0.0.1" : config.bind_host;
  if (!config.allow_non_private_bind && bind_host != "0.0.0.0" &&
      !is_private_or_loopback_ipv4(bind_host)) {
    error_out = "Refusing to bind LAN frame ingest to a non-private IP address";
    return false;
  }
  if (!config.allow_non_private_bind && bind_host == "0.0.0.0") {
    error_out = "Wildcard bind (0.0.0.0) disabled by default; specify a private LAN/loopback IPv4";
    return false;
  }

  std::string canonical_dir;
  if (!resolve_capture_dir(config.capture_dir, canonical_dir, error_out)) {
    return false;
  }

  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    error_out = "Failed to create ingest socket";
    return false;
  }

  int reuse = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(config.port);
  if (bind_host == "0.0.0.0") {
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
  } else if (inet_pton(AF_INET, bind_host.c_str(), &addr.sin_addr) != 1) {
    close(fd);
    error_out = "Invalid IPv4 bind host for LAN frame ingest";
    return false;
  }

  if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    const int e = errno;
    close(fd);
    error_out = std::string("Failed to bind LAN frame ingest socket: ") + std::strerror(e);
    return false;
  }

  if (listen(fd, 8) != 0) {
    const int e = errno;
    close(fd);
    error_out = std::string("Failed to listen on LAN frame ingest socket: ") + std::strerror(e);
    return false;
  }

  struct sockaddr_in bound {};
  socklen_t blen = sizeof(bound);
  if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&bound), &blen) != 0) {
    close(fd);
    error_out = "Failed to determine bound LAN ingest port";
    return false;
  }

  config_ = config;
  config_.bind_host = bind_host;
  config_.auth_token.clear();  // Store only in token_mutex_-guarded active_auth_token_.
  config_.validation.max_file_bytes =
      std::min(config_.validation.max_file_bytes, config_.max_upload_bytes);
  {
    std::lock_guard<std::mutex> lock(token_mutex_);
    active_auth_token_ = config.auth_token;
    token_valid_ = true;
  }
  {
    std::lock_guard<std::mutex> rlock(rate_mutex_);
    rate_by_ip_.clear();
  }
  canonical_capture_dir_ = std::move(canonical_dir);
  on_frame_ = std::move(on_frame_accepted);
  listen_fd_ = fd;
  bound_port_.store(ntohs(bound.sin_port));
  stop_requested_.store(false);
  running_.store(true);

  accept_thread_ = std::thread(&LanFrameIngestServer::accept_loop, this);
  return true;
}

void LanFrameIngestServer::stop() {
  stop_requested_.store(true);
  if (listen_fd_ >= 0) {
    const int fd = listen_fd_;
    listen_fd_ = -1;
    shutdown(fd, SHUT_RDWR);
    close(fd);
  }
  if (accept_thread_.joinable()) {
    accept_thread_.join();
  }
  {
    std::lock_guard<std::mutex> lock(threads_mutex_);
    reap_finished_workers_locked(true);
  }
  running_.store(false);
  bound_port_.store(0);
}

void LanFrameIngestServer::reap_finished_workers_locked(bool join_all) {
  auto it = worker_threads_.begin();
  while (it != worker_threads_.end()) {
    if (join_all || (*it)->done.load()) {
      if ((*it)->thread.joinable()) {
        (*it)->thread.join();
      }
      it = worker_threads_.erase(it);
    } else {
      ++it;
    }
  }
}

LanFrameIngestStats LanFrameIngestServer::stats() const {
  LanFrameIngestStats s;
  s.running = running_.load();
  s.token_valid = has_valid_token();
  s.bound_port = bound_port_.load();
  s.active_uploads = active_uploads_.load();
  s.accepted_count = accepted_count_.load();
  s.rejected_auth_count = rejected_auth_count_.load();
  s.rejected_rate_limit_count = rejected_rate_limit_count_.load();
  s.rejected_size_count = rejected_size_count_.load();
  s.rejected_format_count = rejected_format_count_.load();
  s.rejected_busy_count = rejected_busy_count_.load();
  s.rejected_other_count = rejected_other_count_.load();
  s.pruned_files_count = pruned_files_count_.load();
  s.token_rotations = token_rotations_.load();
  s.token_invalidations = token_invalidations_.load();
  return s;
}

bool LanFrameIngestServer::check_rate_limit(const std::string& peer_ip, int& retry_after_sec_out) {
  retry_after_sec_out = 0;
  const std::int64_t now = monotonic_ms();
  std::lock_guard<std::mutex> lock(rate_mutex_);

  if (rate_by_ip_.size() >= 64u && rate_by_ip_.find(peer_ip) == rate_by_ip_.end()) {
    auto oldest = rate_by_ip_.begin();
    for (auto it = rate_by_ip_.begin(); it != rate_by_ip_.end(); ++it) {
      if (it->second.last_seen_ms < oldest->second.last_seen_ms) oldest = it;
    }
    rate_by_ip_.erase(oldest);
  }

  auto& st = rate_by_ip_[peer_ip];
  st.last_seen_ms = now;

  if (st.cooldown_until_ms > now) {
    retry_after_sec_out = static_cast<int>((st.cooldown_until_ms - now + 999) / 1000);
    return false;
  }
  if (st.req_window_start_ms == 0 || (now - st.req_window_start_ms) >= config_.rate_limit_window_ms) {
    st.req_window_start_ms = now;
    st.req_count = 0;
  }
  if (config_.rate_limit_max_requests > 0 && st.req_count >= config_.rate_limit_max_requests) {
    const std::int64_t rem =
        std::max<std::int64_t>(1000, config_.rate_limit_window_ms - (now - st.req_window_start_ms));
    retry_after_sec_out = static_cast<int>((rem + 999) / 1000);
    return false;
  }
  ++st.req_count;
  return true;
}

void LanFrameIngestServer::record_auth_failure(const std::string& peer_ip) {
  const std::int64_t now = monotonic_ms();
  std::lock_guard<std::mutex> lock(rate_mutex_);
  auto& st = rate_by_ip_[peer_ip];
  st.last_seen_ms = now;
  if (st.auth_fail_window_start_ms == 0 ||
      (now - st.auth_fail_window_start_ms) >= config_.auth_fail_cooldown_ms) {
    st.auth_fail_window_start_ms = now;
    st.auth_fail_count = 0;
  }
  ++st.auth_fail_count;
  if (config_.auth_fail_max_attempts > 0 && st.auth_fail_count >= config_.auth_fail_max_attempts) {
    st.cooldown_until_ms = now + config_.auth_fail_cooldown_ms;
  }
}

void LanFrameIngestServer::accept_loop() {
  while (!stop_requested_.load()) {
    {
      std::lock_guard<std::mutex> lock(threads_mutex_);
      reap_finished_workers_locked(false);
    }

    const int lfd = listen_fd_;
    if (lfd < 0) break;

    struct pollfd pfd {};
    pfd.fd = lfd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, 100);
    if (pr <= 0) {
      if (pr < 0 && errno != EINTR && !stop_requested_.load()) break;
      continue;
    }

    struct sockaddr_in peer {};
    socklen_t plen = sizeof(peer);
    const int cfd = accept(lfd, reinterpret_cast<struct sockaddr*>(&peer), &plen);
    if (cfd < 0) {
      if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
      if (stop_requested_.load()) break;
      continue;
    }

    char ip_buf[INET_ADDRSTRLEN]{};
    const char* ip_str = inet_ntop(AF_INET, &peer.sin_addr, ip_buf, sizeof(ip_buf));
    const std::string peer_ip = ip_str ? ip_str : "unknown";

    int retry_after = 0;
    if (!check_rate_limit(peer_ip, retry_after)) {
      ++rejected_rate_limit_count_;
      send_response(cfd, 429, "Too Many Requests",
                    "{\"ok\":false,\"error\":\"rate limit exceeded\"}", retry_after);
      close(cfd);
      continue;
    }

    // Enforce strict concurrency limit BEFORE allocating request buffers or spawning threads.
    std::uint32_t cur = active_uploads_.load();
    bool slot_taken = false;
    while (cur < config_.max_concurrent_uploads) {
      if (active_uploads_.compare_exchange_weak(cur, cur + 1u)) {
        slot_taken = true;
        break;
      }
    }
    if (!slot_taken) {
      ++rejected_busy_count_;
      send_response(cfd, 503, "Service Unavailable",
                    "{\"ok\":false,\"error\":\"upload concurrency limit reached\"}");
      close(cfd);
      continue;
    }

    auto entry = std::make_unique<WorkerEntry>();
    WorkerEntry* raw_entry = entry.get();
    entry->thread = std::thread([this, cfd, peer_ip, raw_entry]() {
      handle_client(cfd, peer_ip);
      active_uploads_.fetch_sub(1u);
      raw_entry->done.store(true);
    });
    std::lock_guard<std::mutex> lock(threads_mutex_);
    worker_threads_.push_back(std::move(entry));
  }
}

void LanFrameIngestServer::handle_client(int client_fd, const std::string& peer_ip) {
  struct FdGuard {
    int fd;
    ~FdGuard() {
      if (fd >= 0) close(fd);
    }
  } guard{client_fd};

  const std::int64_t started_ms = monotonic_ms();
  const std::int64_t hdr_deadline = started_ms + std::max(500, config_.header_timeout_ms);
  const std::int64_t total_deadline = started_ms + std::max(1000, config_.upload_deadline_ms);

  auto recv_some = [&](char* buf, std::size_t cap, std::int64_t phase_deadline) -> ssize_t {
    const std::int64_t now = monotonic_ms();
    const std::int64_t effective = std::min(phase_deadline, total_deadline);
    const int rem = static_cast<int>(effective - now);
    if (rem <= 0) return -2;
    const int wait_ms = std::min(rem, std::max(250, config_.read_timeout_ms));
    struct pollfd pfd {};
    pfd.fd = client_fd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, wait_ms);
    if (pr == 0) return -2;
    if (pr < 0) return (errno == EINTR) ? -3 : -1;
    return recv(client_fd, buf, cap, 0);
  };

  // 1) Read HTTP headers with strict cap and dedicated header timeout.
  std::string raw;
  raw.reserve(1024);
  std::size_t hdr_end = std::string::npos;
  std::size_t sep_len = 4;
  char tmp[4096];

  while (hdr_end == std::string::npos) {
    const ssize_t n = recv_some(tmp, sizeof(tmp), hdr_deadline);
    if (n == -3) continue;
    if (n == -2) {
      ++rejected_other_count_;
      send_response(client_fd, 408, "Request Timeout", "{\"ok\":false,\"error\":\"request timeout\"}");
      return;
    }
    if (n <= 0) {
      ++rejected_other_count_;
      send_response(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"incomplete request\"}");
      return;
    }
    raw.append(tmp, static_cast<std::size_t>(n));
    hdr_end = raw.find("\r\n\r\n");
    sep_len = 4;
    if (hdr_end == std::string::npos) {
      hdr_end = raw.find("\n\n");
      sep_len = 2;
    }
    if (hdr_end == std::string::npos && raw.size() > config_.max_header_bytes) {
      ++rejected_size_count_;
      send_response(client_fd, 431, "Request Header Fields Too Large",
                    "{\"ok\":false,\"error\":\"headers too large\"}");
      return;
    }
  }

  const std::string header_block = raw.substr(0, hdr_end);
  const std::string initial_body = raw.substr(hdr_end + sep_len);
  raw.clear();

  std::istringstream hss(header_block);
  std::string request_line;
  if (!std::getline(hss, request_line)) {
    ++rejected_other_count_;
    send_response(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"missing request line\"}");
    return;
  }
  if (!request_line.empty() && request_line.back() == '\r') request_line.pop_back();

  std::istringstream rls(request_line);
  std::string method, target, version;
  rls >> method >> target >> version;
  if (method.empty() || target.empty() || !has_prefix(version, "HTTP/1.")) {
    ++rejected_other_count_;
    send_response(client_fd, 400, "Bad Request", "{\"ok\":false,\"error\":\"malformed request line\"}");
    return;
  }

  const std::size_t qpos = target.find('?');
  const std::string route = (qpos == std::string::npos) ? target : target.substr(0, qpos);

  std::string auth_header;
  std::string content_type;
  std::string content_length_str;
  bool has_content_length = false;
  bool is_chunked = false;
  bool duplicate_cl = false;

  std::string hline;
  while (std::getline(hss, hline)) {
    if (!hline.empty() && hline.back() == '\r') hline.pop_back();
    const std::size_t colon = hline.find(':');
    if (colon == std::string::npos) continue;
    const std::string key = to_lower_copy(trim_ows(hline.substr(0, colon)));
    const std::string val = trim_ows(hline.substr(colon + 1));
    if (key == "authorization") {
      auth_header = val;
    } else if (key == "content-type") {
      content_type = val;
    } else if (key == "content-length") {
      if (has_content_length) duplicate_cl = true;
      has_content_length = true;
      content_length_str = val;
    } else if (key == "transfer-encoding" && to_lower_copy(val).find("chunked") != std::string::npos) {
      is_chunked = true;
    }
  }

  // 2) Authenticate EVERY route using constant-time comparison against active runtime token.
  std::string expected_token;
  bool token_active = false;
  {
    std::lock_guard<std::mutex> lock(token_mutex_);
    token_active = token_valid_ && active_auth_token_.size() >= kMinAuthTokenLength;
    if (token_active) expected_token = active_auth_token_;
  }
  if (!token_active) {
    ++rejected_auth_count_;
    send_response(client_fd, 503, "Service Unavailable",
                  "{\"ok\":false,\"error\":\"ingest token unavailable or invalidated\"}");
    return;
  }

  std::string presented_token;
  const bool auth_ok =
      extract_bearer_token(auth_header, presented_token) &&
      constant_time_equals(presented_token, expected_token);
  std::fill(expected_token.begin(), expected_token.end(), '\0');
  std::fill(presented_token.begin(), presented_token.end(), '\0');
  std::fill(auth_header.begin(), auth_header.end(), '\0');

  if (!auth_ok) {
    ++rejected_auth_count_;
    record_auth_failure(peer_ip);
    send_response(client_fd, 401, "Unauthorized",
                  "{\"ok\":false,\"error\":\"valid Bearer token required\"}");
    return;
  }

  // 3) Strict route allowlist (no arbitrary file reads or directory listings).
  if (method == "GET" && route == "/v1/frames/status") {
    const auto st = stats();
    std::ostringstream oss;
    oss << "{\"ok\":true,\"accepted\":" << st.accepted_count
        << ",\"active_uploads\":" << st.active_uploads
        << ",\"max_upload_bytes\":" << config_.max_upload_bytes
        << ",\"max_concurrent_uploads\":" << config_.max_concurrent_uploads
        << ",\"inference_host\":\"ps5_only\""
        << ",\"transport\":\"http_trusted_lan_only\"}";
    send_response(client_fd, 200, "OK", oss.str());
    return;
  }

  if (method != "POST" || route != "/v1/frames") {
    ++rejected_other_count_;
    send_response(client_fd, 404, "Not Found", "{\"ok\":false,\"error\":\"endpoint not found\"}");
    return;
  }

  // 4) Validate framing & Content-Length strictly before allocating upload buffer.
  if (is_chunked || duplicate_cl) {
    ++rejected_other_count_;
    send_response(client_fd, 400, "Bad Request",
                  "{\"ok\":false,\"error\":\"chunked or ambiguous Content-Length not supported\"}");
    return;
  }
  if (!has_content_length || content_length_str.empty()) {
    ++rejected_size_count_;
    send_response(client_fd, 411, "Length Required",
                  "{\"ok\":false,\"error\":\"Content-Length header is required\"}");
    return;
  }
  for (unsigned char c : content_length_str) {
    if (!std::isdigit(c)) {
      ++rejected_other_count_;
      send_response(client_fd, 400, "Bad Request",
                    "{\"ok\":false,\"error\":\"invalid Content-Length header\"}");
      return;
    }
  }
  errno = 0;
  char* endp = nullptr;
  const unsigned long long declared_len = std::strtoull(content_length_str.c_str(), &endp, 10);
  if (errno == ERANGE || endp == nullptr || *endp != '\0' || declared_len == 0) {
    ++rejected_size_count_;
    send_response(client_fd, 400, "Bad Request",
                  "{\"ok\":false,\"error\":\"upload body must be non-empty\"}");
    return;
  }
  if (declared_len > config_.max_upload_bytes) {
    ++rejected_size_count_;
    send_response(client_fd, 413, "Payload Too Large",
                  "{\"ok\":false,\"error\":\"upload exceeds maximum allowed size\"}");
    return;
  }

  const ImageFormat declared_fmt = parse_image_mime_type(content_type);
  if (declared_fmt == ImageFormat::Unknown) {
    ++rejected_format_count_;
    send_response(client_fd, 415, "Unsupported Media Type",
                  "{\"ok\":false,\"error\":\"only image/jpeg and image/png are accepted\"}");
    return;
  }

  const std::size_t expected_bytes = static_cast<std::size_t>(declared_len);
  if (initial_body.size() > expected_bytes) {
    ++rejected_other_count_;
    send_response(client_fd, 400, "Bad Request",
                  "{\"ok\":false,\"error\":\"unexpected extra bytes beyond Content-Length\"}");
    return;
  }

  // 5) Read exact payload into a single buffer under hard upload deadline.
  std::vector<std::uint8_t> payload;
  payload.reserve(expected_bytes);
  payload.insert(payload.end(),
                 reinterpret_cast<const std::uint8_t*>(initial_body.data()),
                 reinterpret_cast<const std::uint8_t*>(initial_body.data()) + initial_body.size());

  while (payload.size() < expected_bytes) {
    const std::size_t need = std::min(sizeof(tmp), expected_bytes - payload.size());
    const ssize_t n = recv_some(tmp, need, total_deadline);
    if (n == -3) continue;
    if (n == -2) {
      ++rejected_other_count_;
      send_response(client_fd, 408, "Request Timeout",
                    "{\"ok\":false,\"error\":\"upload deadline exceeded\"}");
      return;
    }
    if (n <= 0) {
      ++rejected_other_count_;
      send_response(client_fd, 400, "Bad Request",
                    "{\"ok\":false,\"error\":\"incomplete upload body\"}");
      return;
    }
    payload.insert(payload.end(),
                   reinterpret_cast<const std::uint8_t*>(tmp),
                   reinterpret_cast<const std::uint8_t*>(tmp) + static_cast<std::size_t>(n));
  }

  // 6) Validate complete binary structure / CRC-32 / DEFLATE stream / dimensions / bomb caps.
  const auto validation = validate_image_bytes(payload.data(), payload.size(), config_.validation);
  if (!validation.ok) {
    ++rejected_format_count_;
    send_response(client_fd, 422, "Unprocessable Entity",
                  "{\"ok\":false,\"error\":\"" + json_escape_simple(validation.error) + "\"}");
    return;
  }
  if (validation.metadata.format != declared_fmt) {
    ++rejected_format_count_;
    send_response(client_fd, 415, "Unsupported Media Type",
                  "{\"ok\":false,\"error\":\"Content-Type does not match image binary header\"}");
    return;
  }

  // 7) Write atomically to a server-generated safe filename strictly inside capture_dir.
  const std::uint64_t id = seq_.fetch_add(1u);
  const std::int64_t now_ms = wall_now_ms();
  const std::string final_name =
      "lan_" + std::to_string(now_ms) + "_" + std::to_string(id) + "." + validation.metadata.extension;
  if (!is_safe_basename(final_name)) {
    ++rejected_other_count_;
    send_response(client_fd, 500, "Internal Server Error",
                  "{\"ok\":false,\"error\":\"internal filename validation failed\"}");
    return;
  }
  const std::string tmp_path = canonical_capture_dir_ + "/.upload_" + std::to_string(id) + ".tmp";
  const std::string final_path = canonical_capture_dir_ + "/" + final_name;
  if (!is_canonical_child_of(canonical_capture_dir_, tmp_path) ||
      !is_canonical_child_of(canonical_capture_dir_, final_path)) {
    ++rejected_other_count_;
    send_response(client_fd, 500, "Internal Server Error",
                  "{\"ok\":false,\"error\":\"capture path confinement check failed\"}");
    return;
  }

  {
    std::lock_guard<std::mutex> lock(storage_mutex_);
    TempFileGuard tg{tmp_path, true};
    {
      std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
      if (!out) {
        ++rejected_other_count_;
        send_response(client_fd, 500, "Internal Server Error",
                      "{\"ok\":false,\"error\":\"failed to store frame\"}");
        return;
      }
      out.write(reinterpret_cast<const char*>(payload.data()),
                static_cast<std::streamsize>(payload.size()));
      out.flush();
      if (!out) {
        ++rejected_other_count_;
        send_response(client_fd, 500, "Internal Server Error",
                      "{\"ok\":false,\"error\":\"failed writing frame to storage\"}");
        return;
      }
    }
    if (std::rename(tmp_path.c_str(), final_path.c_str()) != 0) {
      ++rejected_other_count_;
      send_response(client_fd, 500, "Internal Server Error",
                    "{\"ok\":false,\"error\":\"failed finalizing uploaded frame\"}");
      return;
    }
    tg.dismiss();
    prune_storage_locked(canonical_capture_dir_, config_.max_stored_files, config_.max_stored_bytes);
  }

  ++accepted_count_;

  if (on_frame_) {
    VisualFrame frame;
    frame.id = id;
    frame.source = VisualSource::LanUpload;
    frame.timestamp_ms = now_ms;
    frame.metadata = validation.metadata;
    frame.label = final_name;
    frame.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(payload));
    on_frame_(std::move(frame));
  }

  std::ostringstream resp;
  resp << "{\"ok\":true,\"id\":\"" << final_name << "\""
       << ",\"format\":\"" << to_string(validation.metadata.format) << "\""
       << ",\"width\":" << validation.metadata.width
       << ",\"height\":" << validation.metadata.height
       << ",\"bytes\":" << validation.metadata.size_bytes
       << ",\"validator\":\"" << json_escape_simple(validation.validator_name) << "\"}";
  send_response(client_fd, 201, "Created", resp.str());
}

void LanFrameIngestServer::prune_storage_locked(const std::string& dir,
                                                std::size_t max_files,
                                                std::size_t max_bytes) {
  DIR* dp = opendir(dir.c_str());
  if (!dp) return;

  struct Entry {
    std::string full_path;
    std::int64_t mtime = 0;
    std::size_t size = 0;
  };
  std::vector<Entry> entries;
  std::size_t total = 0;

  while (struct dirent* ent = readdir(dp)) {
    const std::string name = ent->d_name;
    if (!is_lan_managed_file(name)) continue;
    const std::string full = dir + "/" + name;
    if (!is_canonical_child_of(dir, full)) continue;
    struct stat st {};
    if (lstat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
    const std::size_t sz = st.st_size > 0 ? static_cast<std::size_t>(st.st_size) : 0u;
    entries.push_back(Entry{full, static_cast<std::int64_t>(st.st_mtime), sz});
    total += sz;
  }
  closedir(dp);

  std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
    if (a.mtime != b.mtime) return a.mtime < b.mtime;
    return a.full_path < b.full_path;
  });

  std::size_t remaining_files = entries.size();
  for (const auto& e : entries) {
    if (remaining_files <= max_files && total <= max_bytes) break;
    if (std::remove(e.full_path.c_str()) == 0) {
      --remaining_files;
      total = (e.size <= total) ? (total - e.size) : 0u;
      ++pruned_files_count_;
    }
  }
}

}  // namespace orbit
