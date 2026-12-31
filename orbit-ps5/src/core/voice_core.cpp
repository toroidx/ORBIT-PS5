// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/voice_core.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <utility>

namespace orbit::voice {

namespace {

std::uint32_t frames_to_ms(std::size_t frames, std::uint32_t sample_rate_hz) {
  if (sample_rate_hz == 0 || frames == 0) {
    return 0;
  }
  const std::uint64_t ms =
      (static_cast<std::uint64_t>(frames) * 1000ull) / static_cast<std::uint64_t>(sample_rate_hz);
  return static_cast<std::uint32_t>(std::min<std::uint64_t>(ms, 0xFFFFFFFFull));
}

}  // namespace

// ---------------------------------------------------------------------------
// Secure Memory Clearing
// ---------------------------------------------------------------------------

void secure_zero_pcm16(std::int16_t* samples, std::size_t count) {
  if (samples == nullptr || count == 0) {
    return;
  }
  volatile std::int16_t* ptr = samples;
  for (std::size_t i = 0; i < count; ++i) {
    ptr[i] = 0;
  }
  std::atomic_signal_fence(std::memory_order_seq_cst);
}

// ---------------------------------------------------------------------------
// State / Error Helpers
// ---------------------------------------------------------------------------

const char* to_string(VoiceState state) {
  switch (state) {
    case VoiceState::Idle:
      return "idle";
    case VoiceState::Listening:
      return "listening";
    case VoiceState::Capturing:
      return "capturing";
    case VoiceState::Finalizing:
      return "finalizing";
    case VoiceState::ReadyForTranscription:
      return "ready_for_transcription";
    case VoiceState::Cancelled:
      return "cancelled";
    case VoiceState::Error:
      return "error";
  }
  return "idle";
}

CoreState to_core_state(VoiceState state) {
  switch (state) {
    case VoiceState::Listening:
    case VoiceState::Capturing:
      return CoreState::Listening;
    case VoiceState::Finalizing:
    case VoiceState::ReadyForTranscription:
      return CoreState::Thinking;
    case VoiceState::Idle:
    case VoiceState::Cancelled:
    case VoiceState::Error:
      return CoreState::Idle;
  }
  return CoreState::Idle;
}

const char* to_string(VoiceErrorCode code) {
  switch (code) {
    case VoiceErrorCode::None:
      return "none";
    case VoiceErrorCode::InvalidConfig:
      return "invalid_config";
    case VoiceErrorCode::InvalidState:
      return "invalid_state";
    case VoiceErrorCode::InputUnavailable:
      return "input_unavailable";
    case VoiceErrorCode::InputError:
      return "input_error";
    case VoiceErrorCode::BufferOverflow:
      return "buffer_overflow";
    case VoiceErrorCode::ResourcePressureCritical:
      return "resource_pressure_critical";
    case VoiceErrorCode::SessionCancelled:
      return "session_cancelled";
    case VoiceErrorCode::Shutdown:
      return "shutdown";
  }
  return "none";
}

// ---------------------------------------------------------------------------
// VoiceConfig & VoiceResampleSpec
// ---------------------------------------------------------------------------

bool VoiceConfig::is_valid(std::string* error_out) const {
  auto fail = [&](const char* msg) {
    if (error_out) {
      *error_out = msg;
    }
    return false;
  };
  if (sample_rate_hz < kMinSampleRateHz || sample_rate_hz > kMaxSampleRateHz) {
    return fail("sample_rate_hz out of supported range [8000, 48000]");
  }
  if (channels != 1) {
    return fail("only mono (channels == 1) PCM16 input is supported");
  }
  if (frame_size_frames < kMinFrameFrames || frame_size_frames > kMaxFrameFrames) {
    return fail("frame_size_frames out of supported range [64, 4096]");
  }
  if (max_capture_ms < kMinCaptureMs || max_capture_ms > kMaxCaptureMs) {
    return fail("max_capture_ms out of supported range [100, 60000]");
  }
  if (elevated_max_capture_ms < kMinCaptureMs || elevated_max_capture_ms > max_capture_ms) {
    return fail("elevated_max_capture_ms must be in [100, max_capture_ms]");
  }
  if (vad.activation_rms_threshold <= 0.0f || vad.activation_rms_threshold > 1.0f) {
    return fail("vad.activation_rms_threshold must be in (0.0, 1.0]");
  }
  if (vad.silence_rms_threshold < 0.0f ||
      vad.silence_rms_threshold > vad.activation_rms_threshold) {
    return fail("vad.silence_rms_threshold must be in [0.0, activation_rms_threshold]");
  }
  return true;
}

std::size_t VoiceConfig::capacity_frames_for_ms(std::uint32_t duration_ms) const {
  if (sample_rate_hz == 0 || duration_ms == 0) {
    return 0;
  }
  const std::uint64_t frames =
      (static_cast<std::uint64_t>(sample_rate_hz) * static_cast<std::uint64_t>(duration_ms) +
       999ull) /
      1000ull;
  return static_cast<std::size_t>(frames);
}

std::size_t VoiceConfig::normal_capacity_frames() const {
  return capacity_frames_for_ms(max_capture_ms);
}

std::size_t VoiceConfig::elevated_capacity_frames() const {
  const std::size_t normal = normal_capacity_frames();
  const std::size_t elevated = capacity_frames_for_ms(elevated_max_capture_ms);
  return std::min(normal, elevated);
}

std::size_t VoiceConfig::normal_buffer_bytes() const {
  return normal_capacity_frames() * static_cast<std::size_t>(channels) * sizeof(std::int16_t);
}

std::size_t VoiceResampleSpec::estimated_output_frames(std::size_t input_frames) const {
  if (source_rate_hz == 0 || target_rate_hz == 0 || input_frames == 0) {
    return 0;
  }
  const std::uint64_t out =
      (static_cast<std::uint64_t>(input_frames) * static_cast<std::uint64_t>(target_rate_hz) +
       static_cast<std::uint64_t>(source_rate_hz) - 1ull) /
      static_cast<std::uint64_t>(source_rate_hz);
  return static_cast<std::size_t>(out);
}

// ---------------------------------------------------------------------------
// VoiceActivityDetector (Energy-based with hysteresis + hangover)
// ---------------------------------------------------------------------------

VoiceActivityDetector::VoiceActivityDetector(VadConfig config) : config_(config) {}

void VoiceActivityDetector::set_config(const VadConfig& config) {
  config_ = config;
}

void VoiceActivityDetector::reset() {
  speech_active_ = false;
  silence_duration_ms_ = 0;
  speech_duration_ms_ = 0;
  pending_speech_ms_ = 0;
  hangover_remaining_ms_ = 0;
  last_rms_norm_ = 0.0f;
  last_peak_norm_ = 0.0f;
}

VadFrameMetrics VoiceActivityDetector::process_frame(const std::int16_t* samples,
                                                     std::size_t frame_count,
                                                     std::uint32_t sample_rate_hz) {
  VadFrameMetrics m;
  m.frame_duration_ms = frames_to_ms(frame_count, sample_rate_hz);
  if (samples == nullptr || frame_count == 0) {
    m.silence_duration_ms = silence_duration_ms_;
    m.speech_duration_ms = speech_duration_ms_;
    m.speech_active = speech_active_;
    return m;
  }

  double sum_sq = 0.0;
  std::int32_t peak = 0;
  std::size_t clipped = 0;
  bool any_nonzero = false;
  for (std::size_t i = 0; i < frame_count; ++i) {
    const std::int32_t s = static_cast<std::int32_t>(samples[i]);
    const std::int32_t a = s < 0 ? -s : s;
    if (s != 0) {
      any_nonzero = true;
    }
    if (a > peak) {
      peak = a;
    }
    if (s >= 32767 || s <= -32768) {
      ++clipped;
    }
    const double norm = static_cast<double>(s) / 32768.0;
    sum_sq += norm * norm;
  }

  const float rms = static_cast<float>(std::sqrt(sum_sq / static_cast<double>(frame_count)));
  const float peak_norm = static_cast<float>(static_cast<double>(peak) / 32768.0);
  const std::uint32_t dt_ms = m.frame_duration_ms > 0 ? m.frame_duration_ms : 1u;

  m.rms_norm = rms;
  m.peak_norm = peak_norm;
  m.peak_abs = peak;
  m.clipped_samples = clipped;
  m.all_zero_silent = !any_nonzero;
  last_rms_norm_ = rms;
  last_peak_norm_ = peak_norm;

  if (!speech_active_) {
    if (rms >= config_.activation_rms_threshold) {
      pending_speech_ms_ += dt_ms;
      if (pending_speech_ms_ >= config_.min_speech_ms) {
        speech_active_ = true;
        speech_duration_ms_ += pending_speech_ms_;
        pending_speech_ms_ = 0;
        silence_duration_ms_ = 0;
        hangover_remaining_ms_ = config_.hangover_ms;
      } else {
        silence_duration_ms_ += dt_ms;
      }
    } else {
      pending_speech_ms_ = 0;
      silence_duration_ms_ += dt_ms;
    }
  } else {
    if (rms >= config_.silence_rms_threshold) {
      speech_duration_ms_ += dt_ms;
      silence_duration_ms_ = 0;
      hangover_remaining_ms_ = config_.hangover_ms;
    } else {
      silence_duration_ms_ += dt_ms;
      if (hangover_remaining_ms_ > dt_ms) {
        hangover_remaining_ms_ -= dt_ms;
      } else {
        hangover_remaining_ms_ = 0;
        speech_active_ = false;
        pending_speech_ms_ = 0;
      }
    }
  }

  m.silence_duration_ms = silence_duration_ms_;
  m.speech_duration_ms = speech_duration_ms_;
  m.speech_active = speech_active_;
  return m;
}

// ---------------------------------------------------------------------------
// VoiceAudioFrame
// ---------------------------------------------------------------------------

VoiceAudioFrame::VoiceAudioFrame(std::vector<std::int16_t> mono_samples,
                                 std::uint32_t sample_rate_hz,
                                 std::uint64_t sequence_id,
                                 std::int64_t timestamp_ms)
    : samples_(std::move(mono_samples)),
      sample_rate_hz_(sample_rate_hz),
      channels_(1),
      sequence_id_(sequence_id),
      timestamp_ms_(timestamp_ms) {}

VoiceAudioFrame::~VoiceAudioFrame() {
  wipe_and_clear();
}

VoiceAudioFrame::VoiceAudioFrame(VoiceAudioFrame&& other) noexcept
    : samples_(std::move(other.samples_)),
      sample_rate_hz_(other.sample_rate_hz_),
      channels_(other.channels_),
      sequence_id_(other.sequence_id_),
      timestamp_ms_(other.timestamp_ms_) {
  other.sample_rate_hz_ = 0;
  other.channels_ = 0;
  other.sequence_id_ = 0;
  other.timestamp_ms_ = 0;
}

VoiceAudioFrame& VoiceAudioFrame::operator=(VoiceAudioFrame&& other) noexcept {
  if (this != &other) {
    wipe_and_clear();
    samples_ = std::move(other.samples_);
    sample_rate_hz_ = other.sample_rate_hz_;
    channels_ = other.channels_;
    sequence_id_ = other.sequence_id_;
    timestamp_ms_ = other.timestamp_ms_;
    other.sample_rate_hz_ = 0;
    other.channels_ = 0;
    other.sequence_id_ = 0;
    other.timestamp_ms_ = 0;
  }
  return *this;
}

void VoiceAudioFrame::wipe_and_clear() {
  if (!samples_.empty()) {
    secure_zero_pcm16(samples_.data(), samples_.size());
    samples_.clear();
  }
  sequence_id_ = 0;
  timestamp_ms_ = 0;
}

// ---------------------------------------------------------------------------
// PcmRingBuffer
// ---------------------------------------------------------------------------

PcmRingBuffer::PcmRingBuffer(std::size_t capacity_frames)
    : storage_(capacity_frames, 0),
      allocated_capacity_(capacity_frames),
      effective_capacity_(capacity_frames) {}

PcmRingBuffer::~PcmRingBuffer() {
  std::lock_guard<std::mutex> lock(mutex_);
  wipe_all_locked();
}

void PcmRingBuffer::wipe_all_locked() {
  if (!storage_.empty()) {
    secure_zero_pcm16(storage_.data(), storage_.size());
  }
  read_pos_ = 0;
  write_pos_ = 0;
  size_ = 0;
  ++wipe_count_;
}

void PcmRingBuffer::drop_oldest_locked(std::size_t count) {
  const std::size_t to_drop = std::min(count, size_);
  for (std::size_t i = 0; i < to_drop; ++i) {
    volatile std::int16_t* slot = &storage_[read_pos_];
    *slot = 0;
    read_pos_ = (read_pos_ + 1) % allocated_capacity_;
  }
  if (to_drop > 0) {
    std::atomic_signal_fence(std::memory_order_seq_cst);
  }
  size_ -= to_drop;
  total_dropped_ += to_drop;
}

std::size_t PcmRingBuffer::pop_locked(std::int16_t* out_samples, std::size_t max_frames) {
  if (out_samples == nullptr || max_frames == 0 || size_ == 0) {
    return 0;
  }
  const std::size_t to_read = std::min(max_frames, size_);
  for (std::size_t i = 0; i < to_read; ++i) {
    out_samples[i] = storage_[read_pos_];
    volatile std::int16_t* slot = &storage_[read_pos_];
    *slot = 0;
    read_pos_ = (read_pos_ + 1) % allocated_capacity_;
  }
  std::atomic_signal_fence(std::memory_order_seq_cst);
  size_ -= to_read;
  total_read_ += to_read;
  return to_read;
}

PcmWriteResult PcmRingBuffer::push(const std::int16_t* samples,
                                   std::size_t frame_count,
                                   bool overwrite_oldest) {
  PcmWriteResult res;
  if (samples == nullptr || frame_count == 0) {
    return res;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (allocated_capacity_ == 0 || effective_capacity_ == 0) {
    res.frames_dropped = frame_count;
    res.overflowed = true;
    total_dropped_ += frame_count;
    ++overflow_count_;
    return res;
  }

  if (!overwrite_oldest) {
    const std::size_t free_space =
        effective_capacity_ > size_ ? (effective_capacity_ - size_) : 0;
    if (frame_count > free_space) {
      const std::size_t to_write = free_space;
      for (std::size_t i = 0; i < to_write; ++i) {
        storage_[write_pos_] = samples[i];
        write_pos_ = (write_pos_ + 1) % allocated_capacity_;
      }
      size_ += to_write;
      res.frames_written = to_write;
      res.frames_dropped = frame_count - to_write;
      res.overflowed = true;
      total_written_ += to_write;
      total_dropped_ += res.frames_dropped;
      ++overflow_count_;
      return res;
    }

    for (std::size_t i = 0; i < frame_count; ++i) {
      storage_[write_pos_] = samples[i];
      write_pos_ = (write_pos_ + 1) % allocated_capacity_;
    }
    size_ += frame_count;
    res.frames_written = frame_count;
    total_written_ += frame_count;
    return res;
  }

  // Overwrite-oldest mode: always retain up to the newest effective_capacity_ samples.
  std::size_t start_offset = 0;
  if (frame_count > effective_capacity_) {
    // Discard oldest samples from the incoming frame itself before touching the ring.
    const std::size_t incoming_drop = frame_count - effective_capacity_;
    start_offset = incoming_drop;
    res.frames_dropped += incoming_drop;
    total_dropped_ += incoming_drop;
    res.overflowed = true;
    ++overflow_count_;
    if (size_ > 0) {
      res.frames_dropped += size_;
      drop_oldest_locked(size_);
    }
  } else {
    const std::size_t needed = (size_ + frame_count > effective_capacity_)
                                   ? (size_ + frame_count - effective_capacity_)
                                   : 0;
    if (needed > 0) {
      res.frames_dropped += needed;
      res.overflowed = true;
      ++overflow_count_;
      drop_oldest_locked(needed);
    }
  }

  const std::size_t to_write = frame_count - start_offset;
  for (std::size_t i = 0; i < to_write; ++i) {
    storage_[write_pos_] = samples[start_offset + i];
    write_pos_ = (write_pos_ + 1) % allocated_capacity_;
  }
  size_ += to_write;
  res.frames_written = to_write;
  total_written_ += to_write;
  return res;
}

std::size_t PcmRingBuffer::pop(std::int16_t* out_samples, std::size_t max_frames) {
  std::lock_guard<std::mutex> lock(mutex_);
  return pop_locked(out_samples, max_frames);
}

std::size_t PcmRingBuffer::peek(std::int16_t* out_samples, std::size_t max_frames) const {
  if (out_samples == nullptr || max_frames == 0) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(mutex_);
  const std::size_t to_read = std::min(max_frames, size_);
  std::size_t pos = read_pos_;
  for (std::size_t i = 0; i < to_read; ++i) {
    out_samples[i] = storage_[pos];
    pos = (pos + 1) % allocated_capacity_;
  }
  return to_read;
}

void PcmRingBuffer::set_effective_capacity(std::size_t max_frames) {
  std::lock_guard<std::mutex> lock(mutex_);
  effective_capacity_ = std::min(max_frames, allocated_capacity_);
  if (size_ > effective_capacity_) {
    drop_oldest_locked(size_ - effective_capacity_);
  }
}

void PcmRingBuffer::clear_and_wipe() {
  std::lock_guard<std::mutex> lock(mutex_);
  wipe_all_locked();
}

std::size_t PcmRingBuffer::allocated_capacity_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return allocated_capacity_;
}

std::size_t PcmRingBuffer::effective_capacity_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return effective_capacity_;
}

std::size_t PcmRingBuffer::size_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return size_;
}

std::size_t PcmRingBuffer::available_space_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return effective_capacity_ > size_ ? (effective_capacity_ - size_) : 0;
}

std::size_t PcmRingBuffer::memory_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return storage_.size() * sizeof(std::int16_t);
}

bool PcmRingBuffer::is_empty() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return size_ == 0;
}

bool PcmRingBuffer::is_full() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return size_ >= effective_capacity_;
}

std::uint64_t PcmRingBuffer::total_written_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return total_written_;
}

std::uint64_t PcmRingBuffer::total_read_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return total_read_;
}

std::uint64_t PcmRingBuffer::total_dropped_frames() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return total_dropped_;
}

std::uint64_t PcmRingBuffer::overflow_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return overflow_count_;
}

std::uint64_t PcmRingBuffer::wipe_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return wipe_count_;
}

// ---------------------------------------------------------------------------
// CompletedAudioUtterance
// ---------------------------------------------------------------------------

CompletedAudioUtterance::~CompletedAudioUtterance() {
  wipe_and_clear();
}

CompletedAudioUtterance::CompletedAudioUtterance(CompletedAudioUtterance&& other) noexcept
    : session_id(other.session_id),
      sample_rate_hz(other.sample_rate_hz),
      channels(other.channels),
      duration_ms(other.duration_ms),
      had_speech_activity(other.had_speech_activity),
      overflow_occurred(other.overflow_occurred),
      pcm16_mono(std::move(other.pcm16_mono)) {
  other.session_id = 0;
  other.duration_ms = 0;
  other.had_speech_activity = false;
  other.overflow_occurred = false;
}

CompletedAudioUtterance& CompletedAudioUtterance::operator=(
    CompletedAudioUtterance&& other) noexcept {
  if (this != &other) {
    wipe_and_clear();
    session_id = other.session_id;
    sample_rate_hz = other.sample_rate_hz;
    channels = other.channels;
    duration_ms = other.duration_ms;
    had_speech_activity = other.had_speech_activity;
    overflow_occurred = other.overflow_occurred;
    pcm16_mono = std::move(other.pcm16_mono);
    other.session_id = 0;
    other.duration_ms = 0;
    other.had_speech_activity = false;
    other.overflow_occurred = false;
  }
  return *this;
}

void CompletedAudioUtterance::wipe_and_clear() {
  if (!pcm16_mono.empty()) {
    secure_zero_pcm16(pcm16_mono.data(), pcm16_mono.size());
    pcm16_mono.clear();
  }
  session_id = 0;
  duration_ms = 0;
  had_speech_activity = false;
  overflow_occurred = false;
}

// ---------------------------------------------------------------------------
// VoiceSession
// ---------------------------------------------------------------------------

void VoiceSession::begin(std::uint64_t id, std::int64_t started_at_ms) {
  id_ = id;
  state_ = VoiceState::Listening;
  error_code_ = VoiceErrorCode::None;
  error_message_.clear();
  started_at_ms_ = started_at_ms;
  ended_at_ms_ = 0;
  frames_accepted_ = 0;
  samples_accepted_ = 0;
  samples_dropped_ = 0;
  had_speech_ = false;
  overflowed_ = false;
  pressure_interrupted_ = false;
  cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
}

void VoiceSession::reset() {
  if (cancel_flag_) {
    cancel_flag_->store(true, std::memory_order_release);
  }
  id_ = 0;
  state_ = VoiceState::Idle;
  error_code_ = VoiceErrorCode::None;
  error_message_.clear();
  started_at_ms_ = 0;
  ended_at_ms_ = 0;
  frames_accepted_ = 0;
  samples_accepted_ = 0;
  samples_dropped_ = 0;
  had_speech_ = false;
  overflowed_ = false;
  pressure_interrupted_ = false;
}

void VoiceSession::set_error(VoiceErrorCode code, std::string message) {
  error_code_ = code;
  error_message_ = std::move(message);
}

void VoiceSession::record_frame(std::size_t written, std::size_t dropped) {
  ++frames_accepted_;
  samples_accepted_ += written;
  samples_dropped_ += dropped;
}

// ---------------------------------------------------------------------------
// VoiceCore
// ---------------------------------------------------------------------------

std::int64_t VoiceCore::now_ms() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

VoiceCore::VoiceCore(ResourceManager& resources,
                     VoiceConfig config,
                     orbit::platform::IAudioInput* input_adapter)
    : resources_(resources),
      config_(config),
      input_adapter_(input_adapter),
      ring_(config_.is_valid() ? config_.normal_capacity_frames() : 0),
      vad_(config_.vad) {
  std::string cfg_err;
  if (!config_.is_valid(&cfg_err)) {
    last_error_ = VoiceErrorCode::InvalidConfig;
    last_error_message_ = cfg_err;
    session_.set_error(VoiceErrorCode::InvalidConfig, cfg_err);
    session_.set_state(VoiceState::Error);
  }

  pressure_ = resources_.pressure_level();
  if (pressure_ == PressureLevel::Elevated) {
    ring_.set_effective_capacity(config_.elevated_capacity_frames());
  }

  // Register safe unlocked cleanup callback with ResourceManager.
  // alive_ guards against any race during concurrent teardown snapshot invocation.
  std::shared_ptr<std::atomic<bool>> alive_token = alive_;
  resources_.register_cleanup_callback(
      kCleanupHookName,
      [this, alive_token](PressureLevel level, const std::string&) -> std::uint64_t {
        if (!alive_token->load(std::memory_order_acquire)) {
          return 0;
        }
        on_pressure_level(level);
        return 0;
      });
}

VoiceCore::~VoiceCore() {
  shutdown();
}

void VoiceCore::set_state_changed_callback(StateChangedCallback cb) {
  std::lock_guard<std::mutex> lock(mutex_);
  state_cb_ = std::move(cb);
}

std::size_t VoiceCore::effective_max_events_locked() const {
  if (!config_.collect_detailed_diagnostics) {
    return 0;
  }
  if (pressure_ == PressureLevel::Elevated || pressure_ == PressureLevel::Critical) {
    return std::min(config_.max_diagnostic_events, config_.elevated_max_diagnostic_events);
  }
  return config_.max_diagnostic_events;
}

void VoiceCore::emit_diag_locked(const std::string& category, const std::string& message) {
  const std::size_t max_ev = effective_max_events_locked();
  if (max_ev == 0) {
    diagnostics_.clear();
    return;
  }
  VoiceDiagnosticEvent ev;
  ev.timestamp_ms = now_ms();
  ev.session_id = session_.id();
  ev.state = session_.state();
  ev.category = category;
  ev.message = message;
  diagnostics_.push_back(std::move(ev));
  while (diagnostics_.size() > max_ev) {
    diagnostics_.pop_front();
  }
}

void VoiceCore::transition_locked(VoiceState next,
                                  StateChangedCallback& cb_out,
                                  VoiceState& prev_out,
                                  VoiceState& next_out,
                                  std::uint64_t& session_id_out) {
  prev_out = session_.state();
  next_out = next;
  session_id_out = session_.id();
  session_.set_state(next);
  if (prev_out != next) {
    cb_out = state_cb_;
  } else {
    cb_out = nullptr;
  }
}

void VoiceCore::notify_state_change(const StateChangedCallback& cb,
                                    VoiceState prev,
                                    VoiceState next,
                                    std::uint64_t session_id) const {
  if (cb && prev != next) {
    cb(prev, next, session_id);
  }
}

void VoiceCore::wipe_all_audio_locked() {
  ring_.clear_and_wipe();
  if (!ready_utterance_.empty() || has_ready_utterance_) {
    ready_utterance_.wipe_and_clear();
    has_ready_utterance_ = false;
  }
  ++buffer_wipes_;
}

void VoiceCore::join_worker_unlocked(std::thread& t) {
  if (t.joinable()) {
    t.join();
  }
}

bool VoiceCore::activate_push_to_talk(bool use_input_adapter, std::string* error_out) {
  // Query ResourceManager pressure before locking VoiceCore to preserve strict lock ordering.
  const PressureLevel live_pressure = resources_.pressure_level();
  if (live_pressure == PressureLevel::Critical) {
    on_pressure_level(live_pressure);
  }

  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "VoiceCore is shut down";
      return false;
    }
    if (last_error_ == VoiceErrorCode::InvalidConfig) {
      if (error_out) *error_out = last_error_message_;
      return false;
    }
    if (live_pressure == PressureLevel::Critical) {
      pressure_ = PressureLevel::Critical;
      ++pressure_interrupts_;
      last_error_ = VoiceErrorCode::ResourcePressureCritical;
      last_error_message_ = "Critical memory pressure: voice session rejected";
      session_.set_error(last_error_, last_error_message_);
      session_.mark_pressure_interrupted();
      emit_diag_locked("pressure", last_error_message_);
      if (error_out) *error_out = last_error_message_;
      return false;
    }
    if (live_pressure != pressure_) {
      pressure_ = live_pressure;
      ring_.set_effective_capacity(pressure_ == PressureLevel::Elevated
                                       ? config_.elevated_capacity_frames()
                                       : config_.normal_capacity_frames());
      if (pressure_ == PressureLevel::Elevated) {
        const std::size_t cap = effective_max_events_locked();
        while (diagnostics_.size() > cap) diagnostics_.pop_front();
      }
    }

    if (session_.state() != VoiceState::Idle) {
      const std::string msg =
          std::string("Cannot activate PTT from state ") + to_string(session_.state());
      if (error_out) *error_out = msg;
      emit_diag_locked("lifecycle", msg);
      return false;
    }

    if (use_input_adapter) {
      if (input_adapter_ == nullptr || !input_adapter_->is_supported()) {
        last_error_ = VoiceErrorCode::InputUnavailable;
        last_error_message_ = "Audio input adapter is unavailable or unsupported";
        session_.set_error(last_error_, last_error_message_);
        session_.set_ended_at_ms(now_ms());
        ++sessions_failed_;
        transition_locked(VoiceState::Error, cb, prev, next, sid);
        emit_diag_locked("input", last_error_message_);
        if (error_out) *error_out = last_error_message_;
      } else {
        std::string init_err;
        if (!input_adapter_initialized_) {
          if (!input_adapter_->init(init_err)) {
            last_error_ = VoiceErrorCode::InputError;
            last_error_message_ =
                init_err.empty() ? "Audio input init failed" : ("Audio input init failed: " + init_err);
            session_.set_error(last_error_, last_error_message_);
            session_.set_ended_at_ms(now_ms());
            ++sessions_failed_;
            transition_locked(VoiceState::Error, cb, prev, next, sid);
            emit_diag_locked("input", last_error_message_);
            if (error_out) *error_out = last_error_message_;
          } else {
            input_adapter_initialized_ = true;
          }
        }
        if (input_adapter_initialized_) {
          std::string start_err;
          if (!input_adapter_->start_capture(start_err)) {
            last_error_ = VoiceErrorCode::InputError;
            last_error_message_ = start_err.empty()
                                      ? "Audio input start_capture failed"
                                      : ("Audio input start_capture failed: " + start_err);
            session_.set_error(last_error_, last_error_message_);
            session_.set_ended_at_ms(now_ms());
            ++sessions_failed_;
            transition_locked(VoiceState::Error, cb, prev, next, sid);
            emit_diag_locked("input", last_error_message_);
            if (error_out) *error_out = last_error_message_;
          } else {
            input_adapter_capturing_ = true;
          }
        }
      }
      if (last_error_ == VoiceErrorCode::InputUnavailable ||
          last_error_ == VoiceErrorCode::InputError) {
        goto notify_and_fail;
      }
    }

    wipe_all_audio_locked();
    vad_.reset();
    last_error_ = VoiceErrorCode::None;
    last_error_message_.clear();

    const std::uint64_t new_id = next_session_id_++;
    prev = session_.state();
    session_.begin(new_id, now_ms());
    next = VoiceState::Listening;
    sid = new_id;
    if (prev != next) {
      cb = state_cb_;
    }
    ++sessions_started_;
    emit_diag_locked("lifecycle", use_input_adapter ? "PTT activated (adapter)" : "PTT activated");

    if (use_input_adapter) {
      worker_running_ = true;
      auto flag = session_.cancel_flag();
      capture_worker_ = std::thread(&VoiceCore::adapter_worker_loop, this, new_id, flag);
    }
  }

  notify_state_change(cb, prev, next, sid);
  return true;

notify_and_fail:
  notify_state_change(cb, prev, next, sid);
  return false;
}

bool VoiceCore::submit_frame(const std::int16_t* samples,
                             std::size_t frame_count,
                             std::uint32_t sample_rate_hz,
                             std::uint16_t channels,
                             std::string* error_out) {
  if (samples == nullptr || frame_count == 0) {
    if (error_out) *error_out = "Empty PCM16 frame rejected";
    return false;
  }
  if (channels != config_.channels) {
    if (error_out) *error_out = "Only mono (channels == 1) PCM16 frames are supported";
    return false;
  }
  if (sample_rate_hz != config_.sample_rate_hz) {
    if (error_out) *error_out = "Frame sample_rate_hz does not match VoiceConfig";
    return false;
  }

  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;
  bool ok = true;
  bool stop_adapter = false;
  std::thread worker_to_join;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "VoiceCore is shut down";
      return false;
    }
    if (pressure_ == PressureLevel::Critical) {
      if (error_out) *error_out = "Critical memory pressure: rejecting audio frame";
      return false;
    }
    if (!session_.can_accept_frames()) {
      const std::string msg =
          std::string("Cannot accept audio frame in state ") + to_string(session_.state());
      if (error_out) *error_out = msg;
      return false;
    }

    const PcmWriteResult wr = ring_.push(samples, frame_count, config_.allow_overwrite_oldest);
    ++frames_submitted_;
    samples_submitted_ += frame_count;
    samples_dropped_ += wr.frames_dropped;

    if (wr.overflowed) {
      ++overflow_events_;
      session_.mark_overflow();
      if (!config_.allow_overwrite_oldest) {
        // Strict overflow policy: stop capture, wipe partial PCM, fail cleanly.
        session_.cancel_flag()->store(true, std::memory_order_release);
        stop_adapter = input_adapter_capturing_;
        input_adapter_capturing_ = false;
        if (worker_running_ && std::this_thread::get_id() != capture_worker_.get_id()) {
          worker_to_join = std::move(capture_worker_);
          worker_running_ = false;
        }
        wipe_all_audio_locked();
        last_error_ = VoiceErrorCode::BufferOverflow;
        last_error_message_ = "Bounded PCM ring buffer overflowed";
        session_.set_error(last_error_, last_error_message_);
        session_.set_ended_at_ms(now_ms());
        ++sessions_failed_;
        transition_locked(VoiceState::Error, cb, prev, next, sid);
        emit_diag_locked("overflow", last_error_message_);
        if (error_out) *error_out = last_error_message_;
        ok = false;
      } else {
        emit_diag_locked("overflow", "Ring buffer wrapped and dropped oldest frames");
      }
    }

    if (ok) {
      session_.record_frame(wr.frames_written, wr.frames_dropped);
      const VadFrameMetrics vad_m = vad_.process_frame(samples, frame_count, sample_rate_hz);
      if (vad_m.speech_active) {
        session_.mark_speech();
      }
      if (session_.state() == VoiceState::Listening && wr.frames_written > 0) {
        transition_locked(VoiceState::Capturing, cb, prev, next, sid);
      }
    }
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  notify_state_change(cb, prev, next, sid);
  return ok;
}

bool VoiceCore::submit_frame(const VoiceAudioFrameView& view, std::string* error_out) {
  return submit_frame(view.samples, view.frame_count, view.sample_rate_hz, view.channels, error_out);
}

bool VoiceCore::submit_frame(VoiceAudioFrame&& frame, std::string* error_out) {
  const bool ok = submit_frame(frame.data(), frame.frame_count(), frame.sample_rate_hz(),
                               frame.channels(), error_out);
  frame.wipe_and_clear();
  return ok;
}

bool VoiceCore::release_push_to_talk(std::string* error_out) {
  std::thread worker_to_join;
  bool stop_adapter = false;
  StateChangedCallback cb_fin;
  VoiceState prev_fin = VoiceState::Idle;
  VoiceState next_fin = VoiceState::Idle;
  std::uint64_t sid_fin = 0;

  StateChangedCallback cb_rdy;
  VoiceState prev_rdy = VoiceState::Idle;
  VoiceState next_rdy = VoiceState::Idle;
  std::uint64_t sid_rdy = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "VoiceCore is shut down";
      return false;
    }
    if (session_.state() != VoiceState::Listening && session_.state() != VoiceState::Capturing) {
      const std::string msg =
          std::string("Cannot release PTT from state ") + to_string(session_.state());
      if (error_out) *error_out = msg;
      return false;
    }
    session_.cancel_flag()->store(true, std::memory_order_release);
    stop_adapter = input_adapter_capturing_;
    input_adapter_capturing_ = false;
    if (worker_running_) {
      worker_to_join = std::move(capture_worker_);
      worker_running_ = false;
    }
    transition_locked(VoiceState::Finalizing, cb_fin, prev_fin, next_fin, sid_fin);
    emit_diag_locked("lifecycle", "PTT released; finalizing bounded audio");
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  notify_state_change(cb_fin, prev_fin, next_fin, sid_fin);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (session_.state() != VoiceState::Finalizing) {
      // Cancelled, shut down, or pressure-interrupted while worker was stopping.
      if (error_out) *error_out = "Session interrupted during finalize";
      return false;
    }

    ready_utterance_.wipe_and_clear();
    const std::size_t frames = ring_.size_frames();
    ready_utterance_.session_id = session_.id();
    ready_utterance_.sample_rate_hz = config_.sample_rate_hz;
    ready_utterance_.channels = config_.channels;
    ready_utterance_.duration_ms = frames_to_ms(frames, config_.sample_rate_hz);
    ready_utterance_.had_speech_activity = session_.had_speech();
    ready_utterance_.overflow_occurred = session_.overflowed();
    if (frames > 0) {
      ready_utterance_.pcm16_mono.resize(frames, 0);
      const std::size_t popped = ring_.pop(ready_utterance_.pcm16_mono.data(), frames);
      if (popped < frames) {
        ready_utterance_.pcm16_mono.resize(popped);
        ready_utterance_.duration_ms = frames_to_ms(popped, config_.sample_rate_hz);
      }
    }
    // Always wipe the entire ring buffer on finalize so zero residual PCM remains.
    ring_.clear_and_wipe();
    ++buffer_wipes_;
    has_ready_utterance_ = true;
    session_.set_ended_at_ms(now_ms());
    ++sessions_completed_;
    transition_locked(VoiceState::ReadyForTranscription, cb_rdy, prev_rdy, next_rdy, sid_rdy);
    emit_diag_locked("lifecycle", "Audio ready for future STT handoff");
  }

  notify_state_change(cb_rdy, prev_rdy, next_rdy, sid_rdy);
  return true;
}

bool VoiceCore::take_completed_utterance(CompletedAudioUtterance& out) {
  out.wipe_and_clear();
  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!has_ready_utterance_ || session_.state() != VoiceState::ReadyForTranscription) {
      return false;
    }
    out = std::move(ready_utterance_);
    ready_utterance_.wipe_and_clear();
    has_ready_utterance_ = false;
    ring_.clear_and_wipe();
    ++buffer_wipes_;
    vad_.reset();
    prev = session_.state();
    sid = session_.id();
    session_.reset();
    next = VoiceState::Idle;
    if (prev != next) {
      cb = state_cb_;
    }
    emit_diag_locked("lifecycle", "Utterance handed off; session reset to idle");
  }

  notify_state_change(cb, prev, next, sid);
  return true;
}

void VoiceCore::cancel(const std::string& reason) {
  std::thread worker_to_join;
  bool stop_adapter = false;
  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.cancel_flag()->store(true, std::memory_order_release);
    stop_adapter = input_adapter_capturing_;
    input_adapter_capturing_ = false;
    if (worker_running_) {
      worker_to_join = std::move(capture_worker_);
      worker_running_ = false;
    }
    wipe_all_audio_locked();
    vad_.reset();

    if (session_.state() != VoiceState::Idle) {
      last_error_ = VoiceErrorCode::SessionCancelled;
      last_error_message_ = reason.empty() ? "cancelled" : reason;
      session_.set_error(last_error_, last_error_message_);
      session_.set_ended_at_ms(now_ms());
      ++sessions_cancelled_;
      transition_locked(VoiceState::Cancelled, cb, prev, next, sid);
      emit_diag_locked("cancel", last_error_message_);
    }
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  notify_state_change(cb, prev, next, sid);
}

void VoiceCore::reset_session() {
  std::thread worker_to_join;
  bool stop_adapter = false;
  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.cancel_flag()->store(true, std::memory_order_release);
    stop_adapter = input_adapter_capturing_;
    input_adapter_capturing_ = false;
    if (worker_running_) {
      worker_to_join = std::move(capture_worker_);
      worker_running_ = false;
    }
    wipe_all_audio_locked();
    vad_.reset();
    last_error_ = VoiceErrorCode::None;
    last_error_message_.clear();
    prev = session_.state();
    sid = session_.id();
    session_.reset();
    next = VoiceState::Idle;
    if (prev != next) {
      cb = state_cb_;
    }
    emit_diag_locked("lifecycle", "Session reset to idle");
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  notify_state_change(cb, prev, next, sid);
}

void VoiceCore::report_input_failure(const std::string& reason) {
  std::thread worker_to_join;
  bool stop_adapter = false;
  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    session_.cancel_flag()->store(true, std::memory_order_release);
    stop_adapter = input_adapter_capturing_;
    input_adapter_capturing_ = false;
    if (worker_running_ && std::this_thread::get_id() != capture_worker_.get_id()) {
      worker_to_join = std::move(capture_worker_);
      worker_running_ = false;
    }
    wipe_all_audio_locked();
    vad_.reset();
    last_error_ = VoiceErrorCode::InputError;
    last_error_message_ = reason.empty() ? "Audio input failure" : reason;
    session_.set_error(last_error_, last_error_message_);
    session_.set_ended_at_ms(now_ms());
    ++sessions_failed_;
    transition_locked(VoiceState::Error, cb, prev, next, sid);
    emit_diag_locked("input_error", last_error_message_);
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  notify_state_change(cb, prev, next, sid);
}

void VoiceCore::apply_pressure_locked(PressureLevel level,
                                      std::string* stop_worker_reason_out,
                                      bool& need_join_out,
                                      std::thread& worker_to_join,
                                      bool& stop_adapter_out,
                                      StateChangedCallback& cb_out,
                                      VoiceState& prev_out,
                                      VoiceState& next_out,
                                      std::uint64_t& session_id_out) {
  need_join_out = false;
  stop_adapter_out = false;
  pressure_ = level;

  if (level == PressureLevel::Normal || level == PressureLevel::Unknown) {
    ring_.set_effective_capacity(config_.normal_capacity_frames());
    return;
  }

  if (level == PressureLevel::Elevated) {
    ring_.set_effective_capacity(config_.elevated_capacity_frames());
    const std::size_t max_ev = effective_max_events_locked();
    while (diagnostics_.size() > max_ev) {
      diagnostics_.pop_front();
    }
    emit_diag_locked("pressure", "Elevated memory pressure: reduced voice buffer & diagnostics");
    return;
  }

  // Critical pressure: stop active capture immediately, wipe all PCM, reject new sessions.
  ring_.set_effective_capacity(config_.elevated_capacity_frames());
  const bool had_audio_or_active = session_.is_active() ||
                                   session_.state() == VoiceState::ReadyForTranscription ||
                                   has_ready_utterance_ || !ring_.is_empty();
  if (had_audio_or_active) {
    ++pressure_interrupts_;
  }

  session_.cancel_flag()->store(true, std::memory_order_release);
  stop_adapter_out = input_adapter_capturing_;
  input_adapter_capturing_ = false;
  if (worker_running_ && std::this_thread::get_id() != capture_worker_.get_id()) {
    worker_to_join = std::move(capture_worker_);
    worker_running_ = false;
    need_join_out = true;
  }

  wipe_all_audio_locked();
  vad_.reset();
  if (session_.is_active() || session_.state() == VoiceState::ReadyForTranscription) {
    last_error_ = VoiceErrorCode::ResourcePressureCritical;
    last_error_message_ = "Critical memory pressure: voice capture stopped and PCM cleared";
    session_.set_error(last_error_, last_error_message_);
    session_.mark_pressure_interrupted();
    session_.set_ended_at_ms(now_ms());
    ++sessions_failed_;
    transition_locked(VoiceState::Error, cb_out, prev_out, next_out, session_id_out);
    if (stop_worker_reason_out) {
      *stop_worker_reason_out = last_error_message_;
    }
  }
  emit_diag_locked("pressure", "Critical memory pressure: PCM buffers wiped");
}

void VoiceCore::on_pressure_level(PressureLevel level) {
  std::thread worker_to_join;
  bool need_join = false;
  bool stop_adapter = false;
  StateChangedCallback cb;
  VoiceState prev = VoiceState::Idle;
  VoiceState next = VoiceState::Idle;
  std::uint64_t sid = 0;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      return;
    }
    apply_pressure_locked(level, nullptr, need_join, worker_to_join, stop_adapter,
                          cb, prev, next, sid);
  }

  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  if (need_join) {
    join_worker_unlocked(worker_to_join);
  }
  notify_state_change(cb, prev, next, sid);
}

void VoiceCore::adapter_worker_loop(std::uint64_t session_id,
                                    std::shared_ptr<std::atomic<bool>> cancel_flag) {
  std::vector<std::int16_t> scratch(config_.frame_size_frames, 0);
  while (cancel_flag && !cancel_flag->load(std::memory_order_acquire)) {
    if (input_adapter_ == nullptr) {
      report_input_failure("Input adapter missing during capture");
      break;
    }
    const std::size_t got =
        input_adapter_->read_pcm16_mono(scratch.data(), scratch.size());
    if (cancel_flag->load(std::memory_order_acquire)) {
      break;
    }
    if (got == 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(config_.adapter_poll_sleep_ms));
      continue;
    }
    std::string err;
    if (!submit_frame(scratch.data(), got, config_.sample_rate_hz, config_.channels, &err)) {
      break;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (session_.id() != session_id || !session_.can_accept_frames()) {
      break;
    }
  }
  secure_zero_pcm16(scratch.data(), scratch.size());
}

void VoiceCore::shutdown() {
  std::thread worker_to_join;
  bool stop_adapter = false;
  bool shutdown_adapter = false;
  bool unregister_hook = false;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      return;
    }
    is_shutdown_ = true;
    alive_->store(false, std::memory_order_release);
    unregister_hook = true;

    session_.cancel_flag()->store(true, std::memory_order_release);
    stop_adapter = input_adapter_capturing_;
    input_adapter_capturing_ = false;
    shutdown_adapter = input_adapter_initialized_;
    input_adapter_initialized_ = false;

    if (worker_running_) {
      worker_to_join = std::move(capture_worker_);
      worker_running_ = false;
    }

    wipe_all_audio_locked();
    vad_.reset();
    session_.reset();
    last_error_ = VoiceErrorCode::Shutdown;
    last_error_message_ = "VoiceCore shut down";
    state_cb_ = nullptr;
  }

  if (unregister_hook) {
    resources_.unregister_cleanup_callback(kCleanupHookName);
  }
  if (stop_adapter && input_adapter_ != nullptr) {
    input_adapter_->stop_capture();
  }
  join_worker_unlocked(worker_to_join);
  if (shutdown_adapter && input_adapter_ != nullptr) {
    input_adapter_->shutdown();
  }
}

VoiceState VoiceCore::state() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return session_.state();
}

VoiceSession VoiceCore::session_snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return session_;
}

VoiceDiagnostics VoiceCore::diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  VoiceDiagnostics d;
  d.state = session_.state();
  d.last_error = last_error_;
  d.last_error_message = last_error_message_;
  d.session_id = session_.id();
  d.sessions_started = sessions_started_;
  d.sessions_completed = sessions_completed_;
  d.sessions_cancelled = sessions_cancelled_;
  d.sessions_failed = sessions_failed_;
  d.frames_submitted = frames_submitted_;
  d.samples_submitted = samples_submitted_;
  d.samples_dropped = samples_dropped_;
  d.overflow_events = overflow_events_;
  d.ring_buffered_frames = ring_.size_frames();
  d.ring_effective_capacity_frames = ring_.effective_capacity_frames();
  d.ring_allocated_capacity_frames = ring_.allocated_capacity_frames();
  d.ring_allocated_bytes = ring_.memory_bytes();
  d.pressure_interrupts = pressure_interrupts_;
  d.buffer_wipes = buffer_wipes_;
  d.active_capture_ms = frames_to_ms(ring_.size_frames(), config_.sample_rate_hz);
  d.sample_rate_hz = config_.sample_rate_hz;
  d.channels = config_.channels;
  d.input_available = (input_adapter_ != nullptr && input_adapter_->is_supported());
  d.ptt_active = (session_.state() == VoiceState::Listening ||
                  session_.state() == VoiceState::Capturing);
  d.speech_active = vad_.is_speech_active();
  d.has_ready_utterance = has_ready_utterance_;
  d.detailed_diagnostics_enabled =
      config_.collect_detailed_diagnostics && pressure_ != PressureLevel::Elevated &&
      pressure_ != PressureLevel::Critical;
  d.is_shutdown = is_shutdown_;
  d.pressure_level = pressure_;
  d.last_rms_norm = vad_.last_rms_norm();
  d.last_peak_norm = vad_.last_peak_norm();
  d.silence_duration_ms = vad_.silence_duration_ms();
  d.recent_events.assign(diagnostics_.begin(), diagnostics_.end());
  return d;
}

}  // namespace orbit::voice
