// ORBIT Phase 2.4C — Central Observation Controller, frame deduplication,
// basic coarse scene-change detection, lightweight event candidates, and
// cancellable background observation worker.
//
// Strict architectural boundaries:
//   - Uses ORBIT's existing single-slot InferenceScheduler & VisualContextBuffer.
//   - NEVER creates a second inference server or second model instance.
//   - NEVER performs direct retail-game framebuffer capture.
//   - NEVER logs image bytes, Bearer tokens, Authorization headers, or secrets.
//   - Basic scene-change event candidates are strictly signal-only metadata
//     (semantic_verified = false); they are NOT claimed as semantic gameplay events.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/inference_scheduler.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"

namespace orbit {

enum class ObservationState {
  Disabled,
  Paused,
  Observing,
  Processing,
  MemoryLimited,
  Unavailable,
};

const char* to_string(ObservationState state);

// Compact structural signature for exact deduplication and basic coarse
// scene-change signaling. Holds zero image payload bytes.
struct FrameSignature {
  bool valid = false;
  std::uint64_t content_hash = 0;  // FNV-1a 64-bit exact hash
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::size_t size_bytes = 0;
  std::array<std::uint8_t, 16> slice_energy{};
};

// Computes a streaming single-pass signature without copying or decoding pixels.
FrameSignature compute_frame_signature(const std::uint8_t* data,
                                       std::size_t size,
                                       const ImageMetadata& meta);

// Returns normalized coarse delta in [0.0, 1.0] (0.0 = identical, 1.0 = max change).
// Note: this is a lightweight signal only, not semantic visual understanding.
float compute_scene_delta(const FrameSignature& prev, const FrameSignature& next);

// Lightweight metadata-only event candidate stored separately from image buffers.
struct EventCandidate {
  std::uint64_t id = 0;
  std::int64_t timestamp_ms = 0;
  VisualSource source = VisualSource::None;
  std::string kind = "scene_change_signal";
  float change_score = 0.0f;
  std::uint64_t frame_id = 0;
  std::string frame_label;  // Safe basename only.
  bool semantic_verified = false;
  std::string note;
};

// Structured diagnostic record (metadata only; never image bytes or secrets).
struct ObservationDiagnostic {
  std::int64_t timestamp_ms = 0;
  std::string category;
  std::string message;
};

struct ObservationConfig {
  // Experimental 1-2 FPS defaults (configurable until PS5 FW 14.42 measurements).
  std::uint32_t sample_interval_ms = 1000;
  std::uint32_t elevated_interval_multiplier = 2;
  float scene_change_threshold = 0.08f;
  std::size_t max_event_candidates = 64;
  std::size_t max_diagnostics = 128;
  bool require_vision_model = true;
  bool requires_gpu_slot = true;
  int idle_wait_ms = 250;
};

struct ObservationStats {
  ObservationState state = ObservationState::Disabled;
  bool memory_limited = false;
  bool elevated_pressure = false;
  bool source_available = false;
  bool vision_model_ready = false;
  std::uint32_t configured_interval_ms = 1000;
  std::uint32_t effective_interval_ms = 1000;
  std::uint64_t frames_received = 0;
  std::uint64_t frames_rejected = 0;
  std::uint64_t frames_deduplicated = 0;
  std::uint64_t frames_skipped_interval = 0;
  std::uint64_t frames_processed = 0;
  std::uint64_t frames_failed = 0;
  std::uint64_t frames_cancelled = 0;
  std::uint64_t frames_deferred_busy = 0;
  std::uint64_t frames_deferred_pressure = 0;
  std::uint64_t scene_changes_detected = 0;
  std::uint64_t event_candidates_count = 0;
  std::uint64_t buffer_frame_count = 0;
  std::size_t buffer_total_bytes = 0;
  std::int64_t last_received_timestamp_ms = 0;
  std::int64_t last_processed_timestamp_ms = 0;
  std::int64_t last_frame_age_ms = 0;
  float last_scene_delta = 0.0f;
  std::string status_reason;
};

class ObservationController {
 public:
  // Invoked on the background worker thread ONLY after acquiring the single
  // inference slot via InferenceScheduler::try_acquire_background().
  // Must respect cancel_flag cooperatively and never hold internal locks.
  using AnalyzeCallback = std::function<bool(const VisualFrame& frame,
                                             const std::shared_ptr<std::atomic<bool>>& cancel_flag,
                                             std::string& summary_out,
                                             std::string& error_out)>;
  using LogCallback = std::function<void(const std::string& category, const std::string& message)>;

  ObservationController(ResourceManager& resources,
                        InferenceScheduler& scheduler,
                        VisualContextBuffer& buffer,
                        ObservationConfig config = {});
  ~ObservationController();

  ObservationController(const ObservationController&) = delete;
  ObservationController& operator=(const ObservationController&) = delete;

  void set_analyze_callback(AnalyzeCallback cb);
  void set_log_callback(LogCallback cb);

  // Lifecycle controls (thread-safe, idempotent).
  // Stopping prevents new background inference and releases observation-owned
  // buffers immediately without interrupting normal user chat.
  bool start(std::string* reason_out = nullptr);
  void pause();
  bool resume(std::string* reason_out = nullptr);
  void stop();

  // Configuration and live environment updates.
  void set_sample_interval_ms(std::uint32_t interval_ms);
  std::uint32_t sample_interval_ms() const;
  std::uint32_t effective_sample_interval_ms() const;

  void set_scene_change_threshold(float threshold);
  void set_require_vision_model(bool required);
  void set_source_available(bool available, const std::string& reason = {});
  void set_vision_ready(bool ready, const std::string& reason = {});
  void on_pressure_level(PressureLevel level);

  // Records a rejected frame attempt (e.g. validation/extension failure) in diagnostics.
  void record_frame_rejected(const std::string& reason);

  // Submits a validated frame (move ownership, zero payload copy).
  // Returns true if accepted into the buffer/pending queue, false if dropped,
  // paused, disabled, memory-limited, or deduplicated.
  bool notify_frame_received(VisualFrame&& frame, std::string* reason_out = nullptr);

  // Read-only snapshots (never block on inference).
  ObservationState state() const;
  ObservationStats stats() const;
  std::vector<EventCandidate> recent_events(std::size_t max_count = 16) const;
  std::vector<ObservationDiagnostic> recent_diagnostics(std::size_t max_count = 32) const;
  void clear_events();

  static constexpr std::uint32_t kMinSampleIntervalMs = 100;
  static constexpr std::uint32_t kMaxSampleIntervalMs = 60000;

 private:
  void worker_loop();
  void ensure_worker_started_locked();
  void join_worker_unlocked(std::thread& t);
  ObservationState compute_target_state_locked(std::string* reason_out) const;
  void set_state_locked(ObservationState next, const std::string& reason);
  void emit_diag_locked(const std::string& category, const std::string& message);
  void flush_log_queue(std::vector<std::pair<std::string, std::string>>& pending_logs);
  std::uint32_t effective_interval_locked() const;
  bool should_accept_frames_locked() const;

  ResourceManager& resources_;
  InferenceScheduler& scheduler_;
  VisualContextBuffer& buffer_;

  mutable std::mutex mutex_;
  std::condition_variable cv_;
  std::vector<std::pair<std::string, std::string>> pending_logs_;

  ObservationConfig config_;
  ObservationState state_ = ObservationState::Disabled;
  bool desired_active_ = false;
  bool user_paused_ = false;
  bool memory_limited_ = false;
  bool elevated_pressure_ = false;
  bool source_available_ = false;
  bool vision_ready_ = false;
  bool processing_active_ = false;
  bool stop_requested_ = false;
  std::string status_reason_ = "Observation disabled";

  AnalyzeCallback analyze_cb_;
  LogCallback log_cb_;

  // Single pending frame slot holding immutable shared_ptr (zero byte copy).
  bool has_pending_frame_ = false;
  VisualFrame pending_frame_;
  FrameSignature last_signature_;
  std::int64_t last_dispatch_monotonic_ms_ = 0;

  // Counters (received vs processed are strictly separated).
  std::uint64_t frames_received_ = 0;
  std::uint64_t frames_rejected_ = 0;
  std::uint64_t frames_deduplicated_ = 0;
  std::uint64_t frames_skipped_interval_ = 0;
  std::uint64_t frames_processed_ = 0;
  std::uint64_t frames_failed_ = 0;
  std::uint64_t frames_cancelled_ = 0;
  std::uint64_t frames_deferred_busy_ = 0;
  std::uint64_t frames_deferred_pressure_ = 0;
  std::uint64_t scene_changes_detected_ = 0;
  std::int64_t last_received_ts_ms_ = 0;
  std::int64_t last_processed_ts_ms_ = 0;
  std::int64_t last_frame_age_ms_ = 0;
  float last_scene_delta_ = 0.0f;

  // Separate metadata-only event candidates and bounded diagnostic ring.
  std::uint64_t next_event_id_ = 1;
  std::deque<EventCandidate> events_;
  std::deque<ObservationDiagnostic> diagnostics_;

  std::thread worker_;
  bool worker_running_ = false;
};

}  // namespace orbit
