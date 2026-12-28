// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/observation_controller.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>

namespace orbit {

namespace {

std::int64_t now_epoch_ms() {
  const auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::int64_t now_monotonic_ms() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

std::uint32_t clamp_interval(std::uint32_t ms) {
  return std::clamp(ms, ObservationController::kMinSampleIntervalMs,
                    ObservationController::kMaxSampleIntervalMs);
}

std::string sanitize_log_text(const std::string& text, std::size_t max_len = 160) {
  std::string out;
  out.reserve(std::min(text.size(), max_len));
  for (char c : text) {
    if (out.size() >= max_len) break;
    const unsigned char uc = static_cast<unsigned char>(c);
    if (c == '\n' || c == '\r' || c == '\t') {
      out.push_back(' ');
    } else if (uc >= 0x20 && uc < 0x7f) {
      out.push_back(c);
    }
  }
  return out;
}

}  // namespace

const char* to_string(ObservationState state) {
  switch (state) {
    case ObservationState::Disabled:      return "Disabled";
    case ObservationState::Paused:        return "Paused";
    case ObservationState::Observing:     return "Observing";
    case ObservationState::Processing:    return "Processing";
    case ObservationState::MemoryLimited: return "Memory Limited";
    case ObservationState::Unavailable:   return "Unavailable";
  }
  return "Disabled";
}

FrameSignature compute_frame_signature(const std::uint8_t* data,
                                       std::size_t size,
                                       const ImageMetadata& meta) {
  FrameSignature sig;
  if (!data || size == 0) return sig;

  // Streaming single-pass FNV-1a 64-bit hash + 16-slice mean energy fingerprint.
  // Avoids any allocation or image copy.
  std::uint64_t hash = 14695981039346656037ull;
  std::array<std::uint64_t, 16> sums{};
  std::array<std::size_t, 16> counts{};
  constexpr std::size_t kMaxSampled = 16384;
  const std::size_t hash_step = size > kMaxSampled ? (size / kMaxSampled) : 1;

  for (std::size_t i = 0; i < size; ++i) {
    const std::uint8_t b = data[i];
    if (i % hash_step == 0 || i + 1 == size) {
      hash ^= static_cast<std::uint64_t>(b);
      hash *= 1099511628211ull;
    }
    const std::size_t bucket = (i * 16u) / size;
    if (bucket < 16u) {
      sums[bucket] += b;
      ++counts[bucket];
    }
  }

  // Mix exact length & dimensions into hash so size/dim differences never collide easily.
  hash ^= static_cast<std::uint64_t>(size);
  hash *= 1099511628211ull;
  hash ^= static_cast<std::uint64_t>(meta.width);
  hash *= 1099511628211ull;
  hash ^= static_cast<std::uint64_t>(meta.height);
  hash *= 1099511628211ull;

  sig.valid = true;
  sig.content_hash = hash;
  sig.width = meta.width;
  sig.height = meta.height;
  sig.size_bytes = size;
  for (std::size_t b = 0; b < 16u; ++b) {
    sig.slice_energy[b] = counts[b] > 0
                              ? static_cast<std::uint8_t>(sums[b] / counts[b])
                              : 0u;
  }
  return sig;
}

float compute_scene_delta(const FrameSignature& prev, const FrameSignature& next) {
  if (!prev.valid || !next.valid) return 1.0f;
  if (prev.content_hash == next.content_hash && prev.size_bytes == next.size_bytes &&
      prev.width == next.width && prev.height == next.height) {
    return 0.0f;
  }
  double slice_diff = 0.0;
  for (std::size_t b = 0; b < 16u; ++b) {
    const double d = std::abs(static_cast<double>(prev.slice_energy[b]) -
                              static_cast<double>(next.slice_energy[b])) /
                     255.0;
    slice_diff += d;
  }
  slice_diff /= 16.0;

  double size_diff = 0.0;
  const std::size_t max_sz = std::max(prev.size_bytes, next.size_bytes);
  if (max_sz > 0) {
    size_diff = static_cast<double>(max_sz - std::min(prev.size_bytes, next.size_bytes)) /
                static_cast<double>(max_sz);
  }
  const double dim_penalty = (prev.width != next.width || prev.height != next.height) ? 0.5 : 0.0;
  const double combined = std::min(1.0, slice_diff * 0.7 + size_diff * 0.3 + dim_penalty);
  return static_cast<float>(combined);
}

ObservationController::ObservationController(ResourceManager& resources,
                                             InferenceScheduler& scheduler,
                                             VisualContextBuffer& buffer,
                                             ObservationConfig config)
    : resources_(resources), scheduler_(scheduler), buffer_(buffer), config_(std::move(config)) {
  config_.sample_interval_ms = clamp_interval(config_.sample_interval_ms);
  if (config_.elevated_interval_multiplier < 1) config_.elevated_interval_multiplier = 1;
  if (config_.scene_change_threshold < 0.0f) config_.scene_change_threshold = 0.0f;
  if (config_.scene_change_threshold > 1.0f) config_.scene_change_threshold = 1.0f;
  if (config_.max_event_candidates == 0) config_.max_event_candidates = 1;
  if (config_.max_diagnostics == 0) config_.max_diagnostics = 1;
  if (config_.idle_wait_ms < 20) config_.idle_wait_ms = 20;
  if (config_.idle_wait_ms > 2000) config_.idle_wait_ms = 2000;
}

ObservationController::~ObservationController() {
  stop();
}

void ObservationController::set_analyze_callback(AnalyzeCallback cb) {
  std::lock_guard<std::mutex> lock(mutex_);
  analyze_cb_ = std::move(cb);
}

void ObservationController::set_log_callback(LogCallback cb) {
  std::lock_guard<std::mutex> lock(mutex_);
  log_cb_ = std::move(cb);
}

void ObservationController::emit_diag_locked(const std::string& category,
                                             const std::string& message) {
  const std::string clean_msg = sanitize_log_text(message);
  ObservationDiagnostic entry;
  entry.timestamp_ms = now_epoch_ms();
  entry.category = category;
  entry.message = clean_msg;
  diagnostics_.push_back(std::move(entry));
  while (diagnostics_.size() > config_.max_diagnostics) {
    diagnostics_.pop_front();
  }
  if (log_cb_) {
    pending_logs_.emplace_back(category, clean_msg);
  }
}

void ObservationController::flush_log_queue(
    std::vector<std::pair<std::string, std::string>>& pending_logs) {
  LogCallback cb;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cb = log_cb_;
    if (!cb || pending_logs_.empty()) return;
    pending_logs.swap(pending_logs_);
  }
  for (const auto& kv : pending_logs) {
    cb(kv.first, kv.second);
  }
  pending_logs.clear();
}

std::uint32_t ObservationController::effective_interval_locked() const {
  const std::uint32_t mult = elevated_pressure_ ? config_.elevated_interval_multiplier : 1u;
  const std::uint64_t scaled = static_cast<std::uint64_t>(config_.sample_interval_ms) * mult;
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(scaled, kMaxSampleIntervalMs));
}

bool ObservationController::should_accept_frames_locked() const {
  return desired_active_ && !user_paused_ && !memory_limited_ && !stop_requested_ &&
         (state_ == ObservationState::Observing || state_ == ObservationState::Processing);
}

ObservationState ObservationController::compute_target_state_locked(std::string* reason_out) const {
  if (!desired_active_) {
    if (reason_out) *reason_out = "Observation disabled";
    return ObservationState::Disabled;
  }
  if (user_paused_) {
    if (reason_out) *reason_out = "Observation paused by user";
    return ObservationState::Paused;
  }
  if (memory_limited_ || resources_.pressure_level() == PressureLevel::Critical) {
    if (reason_out) *reason_out = "Critical memory pressure: background observation suspended";
    return ObservationState::MemoryLimited;
  }
  if (!source_available_) {
    if (reason_out) *reason_out = "No visual input source available";
    return ObservationState::Unavailable;
  }
  if (config_.require_vision_model && !vision_ready_) {
    if (reason_out) *reason_out = "No compatible vision model/projector (mmproj) ready";
    return ObservationState::Unavailable;
  }
  if (reason_out) {
    *reason_out = elevated_pressure_ ? "Observing (Elevated memory: reduced sampling)"
                                     : "Observing validated frames";
  }
  return processing_active_ ? ObservationState::Processing : ObservationState::Observing;
}

void ObservationController::set_state_locked(ObservationState next, const std::string& reason) {
  const bool changed = (next != state_);
  state_ = next;
  status_reason_ = reason;
  if (changed) {
    emit_diag_locked("state_transition",
                     std::string("state=") + to_string(next) + " reason=" + reason);
  }
}

void ObservationController::ensure_worker_started_locked() {
  if (worker_running_) return;
  stop_requested_ = false;
  worker_running_ = true;
  worker_ = std::thread([this]() { worker_loop(); });
}

void ObservationController::join_worker_unlocked(std::thread& t) {
  if (t.joinable()) {
    t.join();
  }
}

bool ObservationController::start(std::string* reason_out) {
  std::vector<std::pair<std::string, std::string>> logs;
  std::thread stale_worker;
  bool ok = false;
  std::string reason;
  ObservationState next_state = ObservationState::Disabled;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_running_ && stop_requested_) {
      stale_worker = std::move(worker_);
      worker_running_ = false;
    }
  }
  join_worker_unlocked(stale_worker);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    desired_active_ = true;
    user_paused_ = false;
    stop_requested_ = false;
    memory_limited_ = (resources_.pressure_level() == PressureLevel::Critical);
    elevated_pressure_ = (resources_.pressure_level() == PressureLevel::Elevated);
    next_state = compute_target_state_locked(&reason);
    set_state_locked(next_state, reason);
    ensure_worker_started_locked();
    if (next_state == ObservationState::Observing || next_state == ObservationState::Processing) {
      ok = true;
    } else if (next_state == ObservationState::MemoryLimited ||
               next_state == ObservationState::Unavailable) {
      // Controller stays armed so recovery/model load can transition automatically.
      ok = false;
    }
  }

  if (next_state == ObservationState::MemoryLimited) {
    buffer_.on_pressure_level(PressureLevel::Critical);
  } else if (next_state == ObservationState::Observing ||
             next_state == ObservationState::Processing) {
    buffer_.enable();
    if (elevated_pressure_) buffer_.on_pressure_level(PressureLevel::Elevated);
  } else {
    buffer_.enable();
  }

  cv_.notify_all();
  flush_log_queue(logs);
  if (reason_out) *reason_out = reason;
  return ok;
}

void ObservationController::pause() {
  std::vector<std::pair<std::string, std::string>> logs;
  bool cancel_bg = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!desired_active_ || user_paused_) return;
    user_paused_ = true;
    has_pending_frame_ = false;
    pending_frame_.release_payload();
    cancel_bg = processing_active_;
    set_state_locked(ObservationState::Paused, "Observation paused by user");
  }
  if (cancel_bg) {
    scheduler_.cancel_active_background("observation_paused");
  }
  buffer_.pause();
  cv_.notify_all();
  flush_log_queue(logs);
}

bool ObservationController::resume(std::string* reason_out) {
  std::vector<std::pair<std::string, std::string>> logs;
  std::string reason;
  ObservationState next_state = ObservationState::Disabled;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!desired_active_) {
      reason = "Observation is stopped; call start() first";
      if (reason_out) *reason_out = reason;
      return false;
    }
    user_paused_ = false;
    memory_limited_ = (resources_.pressure_level() == PressureLevel::Critical);
    next_state = compute_target_state_locked(&reason);
    set_state_locked(next_state, reason);
  }
  if (next_state == ObservationState::MemoryLimited) {
    buffer_.on_pressure_level(PressureLevel::Critical);
  } else {
    buffer_.resume();
    if (elevated_pressure_) buffer_.on_pressure_level(PressureLevel::Elevated);
  }
  cv_.notify_all();
  flush_log_queue(logs);
  if (reason_out) *reason_out = reason;
  return next_state == ObservationState::Observing || next_state == ObservationState::Processing;
}

void ObservationController::stop() {
  std::vector<std::pair<std::string, std::string>> logs;
  std::thread to_join;
  bool had_activity = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    had_activity = desired_active_ || worker_running_ || has_pending_frame_ ||
                   state_ != ObservationState::Disabled;
    desired_active_ = false;
    user_paused_ = false;
    stop_requested_ = true;
    has_pending_frame_ = false;
    pending_frame_.release_payload();
    last_signature_ = FrameSignature{};
    last_dispatch_monotonic_ms_ = 0;
    if (worker_running_) {
      to_join = std::move(worker_);
      worker_running_ = false;
    }
    if (had_activity) {
      emit_diag_locked("shutdown_cleanup",
                       "stopping observation worker and releasing observation buffers");
    }
  }

  // Cancel active background inference outside mutex_ so worker unwinds promptly.
  scheduler_.cancel_active_background("observation_stopped");
  cv_.notify_all();
  join_worker_unlocked(to_join);

  // Release all observation-owned image frames immediately without affecting user chat.
  buffer_.disable();

  {
    std::lock_guard<std::mutex> lock(mutex_);
    processing_active_ = false;
    has_pending_frame_ = false;
    pending_frame_.release_payload();
    set_state_locked(ObservationState::Disabled, "Observation stopped");
  }
  flush_log_queue(logs);
}

void ObservationController::set_sample_interval_ms(std::uint32_t interval_ms) {
  std::vector<std::pair<std::string, std::string>> logs;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.sample_interval_ms = clamp_interval(interval_ms);
    emit_diag_locked("config", "sample_interval_ms=" + std::to_string(config_.sample_interval_ms));
  }
  cv_.notify_all();
  flush_log_queue(logs);
}

std::uint32_t ObservationController::sample_interval_ms() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.sample_interval_ms;
}

std::uint32_t ObservationController::effective_sample_interval_ms() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return effective_interval_locked();
}

void ObservationController::set_scene_change_threshold(float threshold) {
  std::lock_guard<std::mutex> lock(mutex_);
  config_.scene_change_threshold = std::clamp(threshold, 0.0f, 1.0f);
}

void ObservationController::set_require_vision_model(bool required) {
  std::vector<std::pair<std::string, std::string>> logs;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    config_.require_vision_model = required;
    if (desired_active_ && !user_paused_) {
      std::string reason;
      set_state_locked(compute_target_state_locked(&reason), reason);
    }
  }
  cv_.notify_all();
  flush_log_queue(logs);
}

void ObservationController::set_source_available(bool available, const std::string& reason_hint) {
  std::vector<std::pair<std::string, std::string>> logs;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    source_available_ = available;
    if (desired_active_ && !user_paused_) {
      std::string reason;
      const auto next = compute_target_state_locked(&reason);
      if (!available && !reason_hint.empty() && next == ObservationState::Unavailable) {
        reason = reason_hint;
      }
      set_state_locked(next, reason);
    }
  }
  cv_.notify_all();
  flush_log_queue(logs);
}

void ObservationController::set_vision_ready(bool ready, const std::string& reason_hint) {
  std::vector<std::pair<std::string, std::string>> logs;
  bool cancel_bg = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vision_ready_ = ready;
    if (!ready && config_.require_vision_model && processing_active_) {
      cancel_bg = true;
    }
    if (desired_active_ && !user_paused_) {
      std::string reason;
      const auto next = compute_target_state_locked(&reason);
      if (!ready && !reason_hint.empty() && next == ObservationState::Unavailable) {
        reason = reason_hint;
      }
      set_state_locked(next, reason);
    }
  }
  if (cancel_bg) {
    scheduler_.cancel_active_background("vision_model_unavailable");
  }
  cv_.notify_all();
  flush_log_queue(logs);
}

void ObservationController::on_pressure_level(PressureLevel level) {
  std::vector<std::pair<std::string, std::string>> logs;
  bool cancel_bg = false;
  bool release_buf = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (level == PressureLevel::Critical) {
      const bool was_limited = memory_limited_;
      memory_limited_ = true;
      elevated_pressure_ = true;
      has_pending_frame_ = false;
      pending_frame_.release_payload();
      cancel_bg = true;
      release_buf = true;
      if (!was_limited) {
        emit_diag_locked("pressure_degradation",
                         "level=Critical action=stop_background_and_release_buffers");
      }
      if (desired_active_ && !user_paused_) {
        set_state_locked(ObservationState::MemoryLimited,
                         "Critical memory pressure: background observation suspended");
      }
    } else if (level == PressureLevel::Elevated) {
      const bool was_elev = elevated_pressure_;
      memory_limited_ = false;
      elevated_pressure_ = true;
      if (!was_elev) {
        emit_diag_locked("pressure_degradation",
                         "level=Elevated effective_interval_ms=" +
                             std::to_string(effective_interval_locked()));
      }
      if (desired_active_ && !user_paused_) {
        std::string reason;
        set_state_locked(compute_target_state_locked(&reason), reason);
      }
    } else {
      const bool changed = memory_limited_ || elevated_pressure_;
      memory_limited_ = false;
      elevated_pressure_ = false;
      if (changed) {
        emit_diag_locked("pressure_degradation",
                         "level=" + std::string(to_string(level)) + " action=restored_defaults");
      }
      if (desired_active_ && !user_paused_) {
        std::string reason;
        set_state_locked(compute_target_state_locked(&reason), reason);
      }
    }
  }
  if (cancel_bg) {
    scheduler_.cancel_active_background("critical_memory_pressure");
  }
  buffer_.on_pressure_level(level);
  if (release_buf) {
    buffer_.clear();
  }
  cv_.notify_all();
  flush_log_queue(logs);
}

void ObservationController::record_frame_rejected(const std::string& reason) {
  std::vector<std::pair<std::string, std::string>> logs;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++frames_rejected_;
    emit_diag_locked("frame_rejected", "reason=" + sanitize_log_text(reason, 120));
  }
  flush_log_queue(logs);
}

bool ObservationController::notify_frame_received(VisualFrame&& frame, std::string* reason_out) {
  std::vector<std::pair<std::string, std::string>> logs;
  if (!frame.encoded_bytes || frame.encoded_bytes->empty()) {
    record_frame_rejected("empty frame payload");
    if (reason_out) *reason_out = "Empty frame payload";
    return false;
  }

  const std::int64_t now_ms = now_epoch_ms();
  if (frame.timestamp_ms <= 0) {
    frame.timestamp_ms = now_ms;
  }
  const std::int64_t age_ms = std::max<std::int64_t>(0, now_ms - frame.timestamp_ms);

  // Compute streaming signature outside mutex_ (zero image copy).
  const FrameSignature sig = compute_frame_signature(
      frame.encoded_bytes->data(), frame.encoded_bytes->size(), frame.metadata);

  VisualFrame for_buffer;
  bool should_push_buffer = false;
  bool accepted = false;
  std::string reason;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++frames_received_;
    last_received_ts_ms_ = frame.timestamp_ms;
    last_frame_age_ms_ = age_ms;
    emit_diag_locked("frame_received",
                     "id=" + std::to_string(frame.id) + " src=" + to_string(frame.source) +
                         " bytes=" + std::to_string(frame.encoded_bytes->size()) +
                         " age_ms=" + std::to_string(age_ms));

    if (!should_accept_frames_locked()) {
      ++frames_rejected_;
      reason = std::string("Frame ignored while observation state is ") + to_string(state_);
      emit_diag_locked("frame_rejected", "state=" + std::string(to_string(state_)));
    } else if (last_signature_.valid && sig.valid &&
               sig.content_hash == last_signature_.content_hash &&
               sig.size_bytes == last_signature_.size_bytes &&
               sig.width == last_signature_.width && sig.height == last_signature_.height) {
      ++frames_deduplicated_;
      last_scene_delta_ = 0.0f;
      reason = "Duplicate frame skipped (identical signature)";
      emit_diag_locked("frame_deduplicated", "id=" + std::to_string(frame.id));
    } else {
      const bool has_prev = last_signature_.valid;
      const float delta = has_prev ? compute_scene_delta(last_signature_, sig) : 1.0f;
      last_scene_delta_ = delta;
      last_signature_ = sig;

      if (has_prev && delta >= config_.scene_change_threshold) {
        ++scene_changes_detected_;
        EventCandidate ev;
        ev.id = next_event_id_++;
        ev.timestamp_ms = frame.timestamp_ms;
        ev.source = frame.source;
        ev.kind = "scene_change_signal";
        ev.change_score = delta;
        ev.frame_id = frame.id;
        ev.frame_label = sanitize_log_text(frame.label, 64);
        ev.semantic_verified = false;
        ev.note = "Coarse frame-change signal; not a semantic gameplay event";
        events_.push_back(std::move(ev));
        while (events_.size() > config_.max_event_candidates) {
          events_.pop_front();
        }
        std::ostringstream oss;
        oss.setf(std::ios::fixed);
        oss.precision(3);
        oss << "delta=" << delta << " frame_id=" << frame.id;
        emit_diag_locked("scene_change", oss.str());
      }

      // Share immutable encoded_bytes via shared_ptr (zero payload byte copy).
      pending_frame_ = frame;
      has_pending_frame_ = true;
      for_buffer = std::move(frame);
      should_push_buffer = true;
      accepted = true;
      reason = "Frame accepted for rolling buffer and background sampling";
    }
  }

  if (should_push_buffer) {
    std::string buf_reason;
    if (!buffer_.push(std::move(for_buffer), &buf_reason)) {
      std::lock_guard<std::mutex> lock(mutex_);
      has_pending_frame_ = false;
      pending_frame_.release_payload();
      ++frames_rejected_;
      accepted = false;
      reason = buf_reason;
      emit_diag_locked("frame_rejected", "buffer_reject=" + sanitize_log_text(buf_reason, 96));
    }
  }

  if (accepted) {
    cv_.notify_all();
  }
  flush_log_queue(logs);
  if (reason_out) *reason_out = reason;
  return accepted;
}

void ObservationController::worker_loop() {
  std::vector<std::pair<std::string, std::string>> logs;
  for (;;) {
    VisualFrame job_frame;
    AnalyzeCallback cb;
    bool requires_gpu = true;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (stop_requested_ || !desired_active_) {
        break;
      }

      const bool ready_to_run = should_accept_frames_locked() && has_pending_frame_ &&
                                analyze_cb_ != nullptr;
      if (!ready_to_run) {
        cv_.wait_for(lock, std::chrono::milliseconds(config_.idle_wait_ms));
        continue;
      }

      const std::int64_t mono_now = now_monotonic_ms();
      const std::int64_t eff_interval = static_cast<std::int64_t>(effective_interval_locked());
      const std::int64_t elapsed =
          last_dispatch_monotonic_ms_ > 0 ? (mono_now - last_dispatch_monotonic_ms_) : eff_interval;
      if (elapsed < eff_interval) {
        const std::int64_t wait_ms = std::min<std::int64_t>(eff_interval - elapsed, config_.idle_wait_ms);
        cv_.wait_for(lock, std::chrono::milliseconds(std::max<std::int64_t>(1, wait_ms)));
        continue;
      }

      job_frame = std::move(pending_frame_);
      has_pending_frame_ = false;
      cb = analyze_cb_;
      requires_gpu = config_.requires_gpu_slot;
    }

    // Attempt non-blocking acquisition of the single inference slot.
    auto ticket = scheduler_.try_acquire_background("bg_observation", requires_gpu);
    if (!ticket.allowed()) {
      std::lock_guard<std::mutex> lock(mutex_);
      if (ticket.decision == SchedulerDecision::RejectedMemoryPressure) {
        ++frames_deferred_pressure_;
        emit_diag_locked("bg_deferred", "reason=memory_pressure");
        // Drop pending payload under critical pressure so memory releases immediately.
        job_frame.release_payload();
        has_pending_frame_ = false;
        pending_frame_.release_payload();
      } else {
        ++frames_deferred_busy_;
        emit_diag_locked("bg_deferred", "reason=slot_busy_or_user_waiting");
        // Preserve latest frame if nothing newer arrived while waiting.
        if (!has_pending_frame_ && should_accept_frames_locked()) {
          pending_frame_ = std::move(job_frame);
          has_pending_frame_ = true;
        }
      }
      flush_log_queue(logs);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (stop_requested_ || !should_accept_frames_locked()) {
        scheduler_.release(ticket);
        job_frame.release_payload();
        ++frames_cancelled_;
        emit_diag_locked("bg_cancelled", "reason=state_changed_before_dispatch");
        continue;
      }
      processing_active_ = true;
      last_dispatch_monotonic_ms_ = now_monotonic_ms();
      set_state_locked(ObservationState::Processing,
                       "Analyzing frame " + std::to_string(job_frame.id));
      emit_diag_locked("bg_scheduled",
                       "frame_id=" + std::to_string(job_frame.id) +
                           " bytes=" + std::to_string(job_frame.byte_size()));
    }
    flush_log_queue(logs);

    // Run inference OUTSIDE internal mutexes so user preemption/stop never deadlocks.
    const auto preemptions_before = scheduler_.stats().interactive_preemptions;
    std::string summary;
    std::string err;
    const bool ok = cb(job_frame, ticket.cancel_flag, summary, err);
    const bool was_cancelled = ticket.is_cancelled();
    const bool preempted_by_user =
        scheduler_.stats().interactive_preemptions > preemptions_before;
    scheduler_.release(ticket);
    job_frame.release_payload();

    {
      std::lock_guard<std::mutex> lock(mutex_);
      processing_active_ = false;
      if (was_cancelled) {
        ++frames_cancelled_;
        const std::string cat = preempted_by_user ? "user_preemption" : "bg_cancelled";
        emit_diag_locked(cat, "frame_id=" + std::to_string(job_frame.id));
      } else if (ok) {
        ++frames_processed_;
        last_processed_ts_ms_ = now_epoch_ms();
        emit_diag_locked("frame_processed",
                         "frame_id=" + std::to_string(job_frame.id) +
                             (summary.empty() ? "" : " ok"));
      } else {
        ++frames_failed_;
        emit_diag_locked("frame_failed",
                         "frame_id=" + std::to_string(job_frame.id) +
                             " err=" + sanitize_log_text(err, 96));
      }

      if (!stop_requested_) {
        std::string reason;
        set_state_locked(compute_target_state_locked(&reason), reason);
      }
    }
    flush_log_queue(logs);
  }
}

ObservationState ObservationController::state() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return state_;
}

ObservationStats ObservationController::stats() const {
  const auto vst = buffer_.stats();
  std::lock_guard<std::mutex> lock(mutex_);
  ObservationStats s;
  s.state = state_;
  s.memory_limited = memory_limited_;
  s.elevated_pressure = elevated_pressure_;
  s.source_available = source_available_;
  s.vision_model_ready = vision_ready_;
  s.configured_interval_ms = config_.sample_interval_ms;
  s.effective_interval_ms = effective_interval_locked();
  s.frames_received = frames_received_;
  s.frames_rejected = frames_rejected_;
  s.frames_deduplicated = frames_deduplicated_;
  s.frames_skipped_interval = frames_skipped_interval_;
  s.frames_processed = frames_processed_;
  s.frames_failed = frames_failed_;
  s.frames_cancelled = frames_cancelled_;
  s.frames_deferred_busy = frames_deferred_busy_;
  s.frames_deferred_pressure = frames_deferred_pressure_;
  s.scene_changes_detected = scene_changes_detected_;
  s.event_candidates_count = events_.size();
  s.buffer_frame_count = vst.frame_count;
  s.buffer_total_bytes = vst.total_bytes;
  s.last_received_timestamp_ms = last_received_ts_ms_;
  s.last_processed_timestamp_ms = last_processed_ts_ms_;
  s.last_frame_age_ms = last_frame_age_ms_;
  s.last_scene_delta = last_scene_delta_;
  s.status_reason = status_reason_;
  return s;
}

std::vector<EventCandidate> ObservationController::recent_events(std::size_t max_count) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<EventCandidate> out;
  if (events_.empty() || max_count == 0) return out;
  const std::size_t take = std::min(max_count, events_.size());
  const std::size_t start = events_.size() - take;
  out.assign(events_.begin() + static_cast<std::ptrdiff_t>(start), events_.end());
  return out;
}

std::vector<ObservationDiagnostic> ObservationController::recent_diagnostics(
    std::size_t max_count) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<ObservationDiagnostic> out;
  if (diagnostics_.empty() || max_count == 0) return out;
  const std::size_t take = std::min(max_count, diagnostics_.size());
  const std::size_t start = diagnostics_.size() - take;
  out.assign(diagnostics_.begin() + static_cast<std::ptrdiff_t>(start), diagnostics_.end());
  return out;
}

void ObservationController::clear_events() {
  std::lock_guard<std::mutex> lock(mutex_);
  events_.clear();
}

}  // namespace orbit
