// ORBIT Phase 2.4B authenticated LAN frame-ingestion HTTP server.
//
// Accepts validated JPEG/PNG uploads ONLY on POST /v1/frames with a valid
// Authorization: Bearer <token> header. Stores accepted files atomically using
// server-generated filenames strictly inside capture_dir (/data/ORBIT/captures/).
// Phone/laptop senders act solely as frame sources — the PS5 remains the sole
// AI inference host. No arbitrary file reads, directory listings, or CORS
// wildcards are exposed.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "core/visual_input.hpp"

namespace orbit {

struct LanFrameIngestConfig {
  std::string bind_host = "0.0.0.0";
  std::uint16_t port = 0;  // 0 selects an ephemeral port (useful for host tests).
  std::string capture_dir;
  // Runtime Bearer token (never hardcoded in source). Fails closed if empty or < 16 chars.
  std::string auth_token;
  std::size_t max_upload_bytes = 4u * 1024u * 1024u;  // 4 MiB hard cap
  std::size_t max_header_bytes = 16u * 1024u;         // 16 KiB header cap
  std::uint32_t max_concurrent_uploads = 2;
  std::size_t max_stored_files = 16;
  std::size_t max_stored_bytes = 32u * 1024u * 1024u;  // 32 MiB directory quota
  int read_timeout_ms = 5000;
  VisualValidationConfig validation;
};

struct LanFrameIngestStats {
  bool running = false;
  std::uint16_t bound_port = 0;
  std::uint32_t active_uploads = 0;
  std::uint64_t accepted_count = 0;
  std::uint64_t rejected_auth_count = 0;
  std::uint64_t rejected_size_count = 0;
  std::uint64_t rejected_format_count = 0;
  std::uint64_t rejected_busy_count = 0;
  std::uint64_t rejected_other_count = 0;
  std::uint64_t pruned_files_count = 0;
};

class LanFrameIngestServer {
 public:
  using FrameCallback = std::function<void(VisualFrame&& frame)>;

  LanFrameIngestServer() = default;
  ~LanFrameIngestServer();

  LanFrameIngestServer(const LanFrameIngestServer&) = delete;
  LanFrameIngestServer& operator=(const LanFrameIngestServer&) = delete;

  // Starts the authenticated HTTP upload server. Refuses to start (fail closed)
  // if auth_token is missing/too short or capture_dir is empty/inaccessible.
  bool start(const LanFrameIngestConfig& config,
             FrameCallback on_frame_accepted,
             std::string& error_out);

  void stop();

  bool is_running() const { return running_.load(); }
  std::uint16_t bound_port() const { return bound_port_.load(); }
  LanFrameIngestStats stats() const;

  // Constant-time byte comparison helper (also unit-tested directly).
  static bool constant_time_equals(const std::string& a, const std::string& b);

  static constexpr std::size_t kMinAuthTokenLength = 16;

 private:
  void accept_loop();
  void handle_client(int client_fd);
  void prune_storage_locked(const std::string& dir,
                            std::size_t max_files,
                            std::size_t max_bytes);

  LanFrameIngestConfig config_;
  std::string canonical_capture_dir_;
  FrameCallback on_frame_;
  int listen_fd_ = -1;
  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> running_{false};
  std::atomic<std::uint16_t> bound_port_{0};
  std::atomic<std::uint32_t> active_uploads_{0};
  std::atomic<std::uint64_t> accepted_count_{0};
  std::atomic<std::uint64_t> rejected_auth_count_{0};
  std::atomic<std::uint64_t> rejected_size_count_{0};
  std::atomic<std::uint64_t> rejected_format_count_{0};
  std::atomic<std::uint64_t> rejected_busy_count_{0};
  std::atomic<std::uint64_t> rejected_other_count_{0};
  std::atomic<std::uint64_t> pruned_files_count_{0};
  std::atomic<std::uint64_t> seq_{1};
  std::mutex storage_mutex_;
  std::mutex threads_mutex_;
  std::thread accept_thread_;
  std::vector<std::thread> worker_threads_;
};

}  // namespace orbit
