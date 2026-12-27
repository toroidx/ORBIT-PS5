// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/lan_frame_ingest.hpp"

#include <arpa/inet.h>
#include <dirent.h>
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
#include <limits>
#include <sstream>
#include <utility>
#include <vector>

namespace orbit {

namespace {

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
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
  return s;
}

bool send_response(int fd, int status_code, const char* reason, const std::string& json_body) {
  std::ostringstream oss;
  oss << "HTTP/1.1 " << status_code << " " << reason << "\r\n"
      << "Content-Type: application/json\r\n"
      << "Content-Length: " << json_body.size() << "\r\n"
      << "X-Content-Type-Options: nosniff\r\n"
      << "Cache-Control: no-store\r\n"
      << "Connection: close\r\n\r\n"
      << json_body;
  const std::string raw = oss.str();
  std::size_t sent = 0;
  while (sent < raw.size()) {
    const ssize_t n = send(fd, raw.data() + sent, raw.size() - sent, 0);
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
  if (stat(raw_dir.c_str(), &st) != 0) {
    if (mkdir(raw_dir.c_str(), 0700) != 0 && errno != EEXIST) {
      err = "Capture directory does not exist and could not be created";
      return false;
    }
    if (stat(raw_dir.c_str(), &st) != 0) {
      err = "Capture directory is not accessible";
      return false;
    }
  }
  if (!S_ISDIR(st.st_mode)) {
    err = "Capture path is not a directory";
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

}  // namespace

LanFrameIngestServer::~LanFrameIngestServer() {
  stop();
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
  if (config.bind_host.empty() || config.bind_host == "0.0.0.0") {
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
  } else if (inet_pton(AF_INET, config.bind_host.c_str(), &addr.sin_addr) != 1) {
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
  config_.validation.max_file_bytes =
      std::min(config_.validation.max_file_bytes, config_.max_upload_bytes);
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
  std::vector<std::thread> to_join;
  {
    std::lock_guard<std::mutex> lock(threads_mutex_);
    to_join.swap(worker_threads_);
  }
  for (auto& t : to_join) {
    if (t.joinable()) t.join();
  }
  running_.store(false);
  bound_port_.store(0);
}

LanFrameIngestStats LanFrameIngestServer::stats() const {
  LanFrameIngestStats s;
  s.running = running_.load();
  s.bound_port = bound_port_.load();
  s.active_uploads = active_uploads_.load();
  s.accepted_count = accepted_count_.load();
  s.rejected_auth_count = rejected_auth_count_.load();
  s.rejected_size_count = rejected_size_count_.load();
  s.rejected_format_count = rejected_format_count_.load();
  s.rejected_busy_count = rejected_busy_count_.load();
  s.rejected_other_count = rejected_other_count_.load();
  s.pruned_files_count = pruned_files_count_.load();
  return s;
}

void LanFrameIngestServer::accept_loop() {
  while (!stop_requested_.load()) {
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

    std::lock_guard<std::mutex> lock(threads_mutex_);
    // Reap completed thread slots opportunistically would require flags; cap vector via join on stop().
    if (worker_threads_.size() > 64) {
      for (auto& t : worker_threads_) {
        if (t.joinable()) t.join();
      }
      worker_threads_.clear();
    }
    worker_threads_.emplace_back([this, cfd]() {
      handle_client(cfd);
      active_uploads_.fetch_sub(1u);
    });
  }
}

void LanFrameIngestServer::handle_client(int client_fd) {
  struct FdGuard {
    int fd;
    ~FdGuard() {
      if (fd >= 0) close(fd);
    }
  } guard{client_fd};

  const int timeout_ms = std::max(500, config_.read_timeout_ms);
  const std::int64_t deadline = monotonic_ms() + timeout_ms;

  auto recv_some = [&](char* buf, std::size_t cap) -> ssize_t {
    const int rem = static_cast<int>(deadline - monotonic_ms());
    if (rem <= 0) return -2;  // timeout
    struct pollfd pfd {};
    pfd.fd = client_fd;
    pfd.events = POLLIN;
    const int pr = poll(&pfd, 1, rem);
    if (pr == 0) return -2;
    if (pr < 0) return (errno == EINTR) ? -3 : -1;
    return recv(client_fd, buf, cap, 0);
  };

  // 1) Read HTTP headers with strict cap.
  std::string raw;
  raw.reserve(1024);
  std::size_t hdr_end = std::string::npos;
  std::size_t sep_len = 4;
  char tmp[4096];

  while (hdr_end == std::string::npos) {
    const ssize_t n = recv_some(tmp, sizeof(tmp));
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

  // Strip query string strictly for route matching; query params are never used as paths.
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

  // 2) Authenticate EVERY route using constant-time Bearer token comparison.
  std::string presented_token;
  if (!extract_bearer_token(auth_header, presented_token) ||
      !constant_time_equals(presented_token, config_.auth_token)) {
    ++rejected_auth_count_;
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
        << ",\"inference_host\":\"ps5_only\"}";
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

  // 5) Read exact payload into a single buffer (no unnecessary copies).
  std::vector<std::uint8_t> payload;
  payload.reserve(expected_bytes);
  payload.insert(payload.end(),
                 reinterpret_cast<const std::uint8_t*>(initial_body.data()),
                 reinterpret_cast<const std::uint8_t*>(initial_body.data()) + initial_body.size());

  while (payload.size() < expected_bytes) {
    const std::size_t need = std::min(sizeof(tmp), expected_bytes - payload.size());
    const ssize_t n = recv_some(tmp, need);
    if (n == -3) continue;
    if (n == -2) {
      ++rejected_other_count_;
      send_response(client_fd, 408, "Request Timeout",
                    "{\"ok\":false,\"error\":\"upload timed out\"}");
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

  // 6) Validate real magic bytes, header structure, dimensions, and EOF marker.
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
        std::remove(tmp_path.c_str());
        ++rejected_other_count_;
        send_response(client_fd, 500, "Internal Server Error",
                      "{\"ok\":false,\"error\":\"failed writing frame to storage\"}");
        return;
      }
    }
    if (std::rename(tmp_path.c_str(), final_path.c_str()) != 0) {
      std::remove(tmp_path.c_str());
      ++rejected_other_count_;
      send_response(client_fd, 500, "Internal Server Error",
                    "{\"ok\":false,\"error\":\"failed finalizing uploaded frame\"}");
      return;
    }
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
    // Move single buffer into shared_ptr with zero extra copy.
    frame.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(payload));
    on_frame_(std::move(frame));
  }

  std::ostringstream resp;
  resp << "{\"ok\":true,\"id\":\"" << final_name << "\""
       << ",\"format\":\"" << to_string(validation.metadata.format) << "\""
       << ",\"width\":" << validation.metadata.width
       << ",\"height\":" << validation.metadata.height
       << ",\"bytes\":" << validation.metadata.size_bytes << "}";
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
