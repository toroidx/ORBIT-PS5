// ORBIT Phase 2.4B.1 hardened authenticated LAN frame-ingestion HTTP server.
//
// Security notes:
//   - Plain HTTP ONLY (no server-side TLS in orbit_core yet; build-mbedtls.sh
//     targets client-side HTTPS downloads only). Use strictly on a trusted
//     private LAN — never expose on public or shared networks.
//   - Fails closed if bind host is non-private (unless explicitly allowed) or
//     if auth_token is missing, shorter than 16 chars, or invalidated.
//   - Tokens are never hardcoded, logged, or returned in status/error output.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/visual_input.hpp"

namespace orbit {

struct LanFrameIngestConfig {
  // Default to loopback so the endpoint is never exposed unintentionally.
  // Pass a specific private LAN IPv4 address (e.g. 192.168.x.x) when enabling LAN upload.
  std::string bind_host = "127.0.0.1";
  bool allow_non_private_bind = false;
  std::uint16_t port = 0;  // 0 selects an ephemeral port (useful for host tests).
  std::string capture_dir;
  // Runtime Bearer token (never hardcoded in source). Fails closed if empty or < 16 chars.
  std::string auth_token;
  std::size_t max_upload_bytes = 4u * 1024u * 1024u;  // 4 MiB hard cap
  std::size_t max_header_bytes = 16u * 1024u;         // 16 KiB header cap
  std::uint32_t max_concurrent_uploads = 2;
  std::size_t max_stored_files = 16;
  std::size_t max_stored_bytes = 32u * 1024u * 1024u;  // 32 MiB directory quota
  int header_timeout_ms = 3000;
  int read_timeout_ms = 5000;
  int upload_deadline_ms = 8000;
  std::uint32_t rate_limit_max_requests = 30;
  int rate_limit_window_ms = 10000;
  std::uint32_t auth_fail_max_attempts = 10;
  int auth_fail_cooldown_ms = 30000;
  VisualValidationConfig validation;
};

struct LanFrameIngestStats {
  bool running = false;
  bool token_valid = false;
  std::uint16_t bound_port = 0;
  std::uint32_t active_uploads = 0;
  std::uint64_t accepted_count = 0;
  std::uint64_t rejected_auth_count = 0;
  std::uint64_t rejected_rate_limit_count = 0;
  std::uint64_t rejected_size_count = 0;
  std::uint64_t rejected_format_count = 0;
  std::uint64_t rejected_busy_count = 0;
  std::uint64_t rejected_other_count = 0;
  std::uint64_t pruned_files_count = 0;
  std::uint64_t token_rotations = 0;
  std::uint64_t token_invalidations = 0;
};

class LanFrameIngestServer {
 public:
  using FrameCallback = std::function<void(VisualFrame&& frame)>;

  LanFrameIngestServer() = default;
  ~LanFrameIngestServer();

  LanFrameIngestServer(const LanFrameIngestServer&) = delete;
  LanFrameIngestServer& operator=(const LanFrameIngestServer&) = delete;

  // Starts the authenticated HTTP upload server. Refuses to start (fail closed)
  // if auth_token is missing/too short, bind_host is non-private, or capture_dir
  // is empty, a symlink, or inaccessible.
  bool start(const LanFrameIngestConfig& config,
             FrameCallback on_frame_accepted,
             std::string& error_out);

  void stop();

  // Atomically swaps the active Bearer token without restarting the socket.
  // Fails if new_token is shorter than kMinAuthTokenLength.
  bool rotate_auth_token(const std::string& new_token, std::string& error_out);

  // Clears the active Bearer token immediately (all requests fail closed with 401/503).
  void invalidate_auth_token();

  bool has_valid_token() const;
  bool is_running() const { return running_.load(); }
  std::uint16_t bound_port() const { return bound_port_.load(); }
  LanFrameIngestStats stats() const;

  // Constant-time byte comparison helper (also unit-tested directly).
  static bool constant_time_equals(const std::string& a, const std::string& b);

  // Returns true for 127.0.0.0/8, 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 169.254.0.0/16.
  static bool is_private_or_loopback_ipv4(const std::string& ipv4);

  // Cryptographically strong runtime token generator (192 bits from OS CSPRNG).
  static bool generate_secure_auth_token(std::string& token_out, std::string& error_out);

  // Safe token persistence helpers (stored outside replaceable app dir, mode 0600, rejects symlinks).
  static bool save_auth_token_file(const std::string& path,
                                   const std::string& token,
                                   std::string& error_out);
  static bool load_auth_token_file(const std::string& path,
                                   std::string& token_out,
                                   std::string& error_out);

  static constexpr std::size_t kMinAuthTokenLength = 16;

 private:
  struct WorkerEntry {
    std::atomic<bool> done{false};
    std::thread thread;
  };

  struct RateState {
    std::int64_t req_window_start_ms = 0;
    std::uint32_t req_count = 0;
    std::int64_t auth_fail_window_start_ms = 0;
    std::uint32_t auth_fail_count = 0;
    std::int64_t cooldown_until_ms = 0;
    std::int64_t last_seen_ms = 0;
  };

  void accept_loop();
  void handle_client(int client_fd, const std::string& peer_ip);
  bool check_rate_limit(const std::string& peer_ip, int& retry_after_sec_out);
  void record_auth_failure(const std::string& peer_ip);
  void reap_finished_workers_locked(bool join_all);
  void prune_storage_locked(const std::string& dir,
                            std::size_t max_files,
                            std::size_t max_bytes);

  LanFrameIngestConfig config_;
  mutable std::mutex token_mutex_;
  std::string active_auth_token_;
  bool token_valid_ = false;
  std::string canonical_capture_dir_;
  FrameCallback on_frame_;
  int listen_fd_ = -1;
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::uint16_t> bound_port_{0};
  std::atomic<std::uint32_t> active_uploads_{0};
  std::atomic<std::uint64_t> accepted_count_{0};
  std::atomic<std::uint64_t> rejected_auth_count_{0};
  std::atomic<std::uint64_t> rejected_rate_limit_count_{0};
  std::atomic<std::uint64_t> rejected_size_count_{0};
  std::atomic<std::uint64_t> rejected_format_count_{0};
  std::atomic<std::uint64_t> rejected_busy_count_{0};
  std::atomic<std::uint64_t> rejected_other_count_{0};
  std::atomic<std::uint64_t> pruned_files_count_{0};
  std::atomic<std::uint64_t> token_rotations_{0};
  std::atomic<std::uint64_t> token_invalidations_{0};
  std::atomic<std::uint64_t> seq_{1};
  std::mutex rate_mutex_;
  std::map<std::string, RateState> rate_by_ip_;
  std::mutex storage_mutex_;
  std::mutex threads_mutex_;
  std::thread accept_thread_;
  std::vector<std::unique_ptr<WorkerEntry>> worker_threads_;
};

}  // namespace orbit
