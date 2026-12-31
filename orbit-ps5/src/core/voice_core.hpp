// ORBIT Phase 2.7C — Portable, platform-independent voice core (C++17).
//
// Provides bounded, thread-safe PCM16 mono buffering, lightweight energy-based
// voice activity detection (VAD), explicit push-to-talk (PTT) session lifecycle,
// ResourceManager pressure integration, volatile secure buffer clearing, and
// clean interfaces for future STT (Phase 2.7D) and TTS (Phase 2.7E) backends.
//
// Strict architectural & privacy invariants:
//   - ZERO PS5/Sony SDK headers or symbols; zero external dependencies.
//   - NO always-on listening, NO auto-start, NO network transmission.
//   - NO raw PCM persistence to disk and NO raw audio samples in logs/diagnostics.
//   - NO STT/TTS engine implementation (interfaces only).
//   - NO automatic submission to ConversationManager or existing chat pipeline.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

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

#include "core/resource_manager.hpp"
#include "core/types.hpp"
#include "platform/platform_interfaces.hpp"

namespace orbit::voice {

// ---------------------------------------------------------------------------
// Secure Memory Clearing
// ---------------------------------------------------------------------------
//
// Best-effort volatile zeroing of transient PCM16 buffers followed by a
// compiler/signal memory fence so the compiler cannot elide the wipe under -O2.
//
// IMPORTANT TARGET-PLATFORM LIMITATIONS (userland C++17):
//   - Cannot guarantee erasure of physical pages copied by the OS/kernel,
//     allocator metadata/free-list caches, CPU L1/L2/L3 cache lines, swap/paging
//     (if enabled on host), core/crash dumps, or DMA bounce buffers owned by an
//     audio driver.
//   - Mitigates accidental retention inside ORBIT's own userland heap buffers
//     on cancellation, overflow/error, session completion, pressure eviction,
//     and destruction.
void secure_zero_pcm16(std::int16_t* samples, std::size_t count);

// ---------------------------------------------------------------------------
// State & Error Types
// ---------------------------------------------------------------------------

enum class VoiceState {
  Idle,
  Listening,
  Capturing,
  Finalizing,
  ReadyForTranscription,
  Cancelled,
  Error,
};

const char* to_string(VoiceState state);

// Maps voice lifecycle states onto ORBIT's existing CoreState for UI/orb layers.
// Returns CoreState::Idle for Idle/Cancelled/Error, CoreState::Listening for
// Listening/Capturing, and CoreState::Thinking for Finalizing/ReadyForTranscription.
CoreState to_core_state(VoiceState state);

enum class VoiceErrorCode {
  None,
  InvalidConfig,
  InvalidState,
  InputUnavailable,
  InputError,
  BufferOverflow,
  ResourcePressureCritical,
  SessionCancelled,
  Shutdown,
};

const char* to_string(VoiceErrorCode code);

// ---------------------------------------------------------------------------
// Configuration & Resampling Metadata
// ---------------------------------------------------------------------------

// Lightweight energy-based VAD configuration.
// NOTE: This detector uses frame RMS energy + hysteresis + hangover timing ONLY.
// It is NOT a neural, spectral, or language-aware speech detector.
struct VadConfig {
  // Normalized RMS threshold [0.0, 1.0] required to activate speech (~ -34 dBFS).
  float activation_rms_threshold = 0.020f;
  // Lower hysteresis RMS threshold [0.0, 1.0] below which silence timer runs (~ -40 dBFS).
  float silence_rms_threshold = 0.010f;
  // Keep speech_active true for this long after energy drops below silence threshold.
  std::uint32_t hangover_ms = 300;
  // Minimum continuous active energy before speech_active latches true.
  std::uint32_t min_speech_ms = 20;
};

struct VoiceConfig {
  // Mono PCM16 standard capture rate (16 kHz default for future Whisper STT;
  // configurable within [8000, 48000] Hz, e.g., 48000 Hz for native hardware inputs).
  std::uint32_t sample_rate_hz = 16000;
  std::uint16_t channels = 1;
  // Nominal frame size in samples (frames per channel). 320 @ 16 kHz = 20 ms.
  std::size_t frame_size_frames = 320;
  // Bounded capture duration in Normal/Unknown pressure (~480 KiB @ 16 kHz mono PCM16).
  std::uint32_t max_capture_ms = 15000;
  // Reduced capture duration enforced under PressureLevel::Elevated (~160 KiB @ 16 kHz).
  std::uint32_t elevated_max_capture_ms = 5000;
  // Overflow policy:
  //   false (default): reject overflowing frame, stop capture, wipe partial PCM, Error.
  //   true: overwrite oldest samples in the ring buffer and record drop/overflow counts.
  bool allow_overwrite_oldest = false;
  // Metadata-only event ring retention (reduced automatically on Elevated pressure).
  bool collect_detailed_diagnostics = true;
  std::size_t max_diagnostic_events = 64;
  std::size_t elevated_max_diagnostic_events = 16;
  // Sleep cadence for optional adapter pull loop when an IAudioInput reports no data.
  std::uint32_t adapter_poll_sleep_ms = 5;
  VadConfig vad;

  static constexpr std::uint32_t kMinSampleRateHz = 8000;
  static constexpr std::uint32_t kMaxSampleRateHz = 48000;
  static constexpr std::size_t kMinFrameFrames = 64;
  static constexpr std::size_t kMaxFrameFrames = 4096;
  static constexpr std::uint32_t kMinCaptureMs = 100;
  static constexpr std::uint32_t kMaxCaptureMs = 60000;

  bool is_valid(std::string* error_out = nullptr) const;
  std::size_t capacity_frames_for_ms(std::uint32_t duration_ms) const;
  std::size_t normal_capacity_frames() const;
  std::size_t elevated_capacity_frames() const;
  std::size_t normal_buffer_bytes() const;
};

// Future resampling specification boundary (Phase 2.7D/2.7E).
// No full resampler is implemented in Phase 2.7C; callers retain exact sample
// rate metadata so a future linear/sinc resampler plugs in cleanly.
struct VoiceResampleSpec {
  std::uint32_t source_rate_hz = 16000;
  std::uint32_t target_rate_hz = 16000;
  std::uint16_t channels = 1;

  bool needs_resample() const { return source_rate_hz != target_rate_hz && source_rate_hz > 0; }
  std::size_t estimated_output_frames(std::size_t input_frames) const;
};

// ---------------------------------------------------------------------------
// Voice Activity Detector (Energy-based, portable, zero external deps)
// ---------------------------------------------------------------------------

struct VadFrameMetrics {
  float rms_norm = 0.0f;           // 0.0 .. 1.0
  float peak_norm = 0.0f;          // 0.0 .. 1.0
  std::int32_t peak_abs = 0;       // 0 .. 32768
  std::uint32_t frame_duration_ms = 0;
  std::uint32_t silence_duration_ms = 0;
  std::uint32_t speech_duration_ms = 0;
  std::size_t clipped_samples = 0;
  bool all_zero_silent = true;
  bool speech_active = false;
};

class VoiceActivityDetector {
 public:
  explicit VoiceActivityDetector(VadConfig config = {});

  void set_config(const VadConfig& config);
  VadConfig config() const { return config_; }

  void reset();
  VadFrameMetrics process_frame(const std::int16_t* samples,
                                std::size_t frame_count,
                                std::uint32_t sample_rate_hz);

  bool is_speech_active() const { return speech_active_; }
  std::uint32_t silence_duration_ms() const { return silence_duration_ms_; }
  std::uint32_t speech_duration_ms() const { return speech_duration_ms_; }
  float last_rms_norm() const { return last_rms_norm_; }
  float last_peak_norm() const { return last_peak_norm_; }

 private:
  VadConfig config_;
  bool speech_active_ = false;
  std::uint32_t silence_duration_ms_ = 0;
  std::uint32_t speech_duration_ms_ = 0;
  std::uint32_t pending_speech_ms_ = 0;
  std::uint32_t hangover_remaining_ms_ = 0;
  float last_rms_norm_ = 0.0f;
  float last_peak_norm_ = 0.0f;
};

// ---------------------------------------------------------------------------
// Move-Only Audio Frame & View (Clear Ownership, Auto-Wipe on Destruction)
// ---------------------------------------------------------------------------

struct VoiceAudioFrameView {
  const std::int16_t* samples = nullptr;
  std::size_t frame_count = 0;
  std::uint32_t sample_rate_hz = 16000;
  std::uint16_t channels = 1;
  std::uint64_t sequence_id = 0;
  std::int64_t timestamp_ms = 0;
};

class VoiceAudioFrame {
 public:
  VoiceAudioFrame() = default;
  VoiceAudioFrame(std::vector<std::int16_t> mono_samples,
                  std::uint32_t sample_rate_hz,
                  std::uint64_t sequence_id = 0,
                  std::int64_t timestamp_ms = 0);
  ~VoiceAudioFrame();

  VoiceAudioFrame(const VoiceAudioFrame&) = delete;
  VoiceAudioFrame& operator=(const VoiceAudioFrame&) = delete;
  VoiceAudioFrame(VoiceAudioFrame&& other) noexcept;
  VoiceAudioFrame& operator=(VoiceAudioFrame&& other) noexcept;

  const std::int16_t* data() const { return samples_.data(); }
  std::int16_t* mutable_data() { return samples_.data(); }
  std::size_t frame_count() const { return samples_.size(); }
  std::size_t size_bytes() const { return samples_.size() * sizeof(std::int16_t); }
  bool empty() const { return samples_.empty(); }

  std::uint32_t sample_rate_hz() const { return sample_rate_hz_; }
  std::uint16_t channels() const { return channels_; }
  std::uint64_t sequence_id() const { return sequence_id_; }
  std::int64_t timestamp_ms() const { return timestamp_ms_; }

  VoiceAudioFrameView view() const {
    return VoiceAudioFrameView{samples_.data(), samples_.size(), sample_rate_hz_,
                               channels_, sequence_id_, timestamp_ms_};
  }

  void wipe_and_clear();

 private:
  std::vector<std::int16_t> samples_;
  std::uint32_t sample_rate_hz_ = 16000;
  std::uint16_t channels_ = 1;
  std::uint64_t sequence_id_ = 0;
  std::int64_t timestamp_ms_ = 0;
};

// ---------------------------------------------------------------------------
// Thread-Safe Bounded PCM16 Mono Ring Buffer (Zero Allocation After Construct)
// ---------------------------------------------------------------------------

struct PcmWriteResult {
  std::size_t frames_written = 0;
  std::size_t frames_dropped = 0;
  bool overflowed = false;
};

class PcmRingBuffer {
 public:
  explicit PcmRingBuffer(std::size_t capacity_frames);
  ~PcmRingBuffer();

  PcmRingBuffer(const PcmRingBuffer&) = delete;
  PcmRingBuffer& operator=(const PcmRingBuffer&) = delete;

  // Pushes up to frame_count mono PCM16 samples with zero heap allocations.
  // When overwrite_oldest == false, rejects frames exceeding free space and
  // sets overflowed = true with frames_dropped counting rejected samples.
  // When overwrite_oldest == true, advances read_pos_ to keep the newest samples
  // (up to effective capacity), wiping evicted slots immediately.
  PcmWriteResult push(const std::int16_t* samples,
                      std::size_t frame_count,
                      bool overwrite_oldest);

  // Pops up to max_frames into out_samples and wipes popped ring slots.
  std::size_t pop(std::int16_t* out_samples, std::size_t max_frames);

  // Copies up to max_frames without removing or wiping them.
  std::size_t peek(std::int16_t* out_samples, std::size_t max_frames) const;

  // Adjusts effective capacity strictly <= allocated_capacity_frames (no realloc).
  // If current buffered samples exceed the new cap, oldest samples are dropped
  // and wiped immediately.
  void set_effective_capacity(std::size_t max_frames);

  // Wipes the entire allocated ring storage with secure_zero_pcm16() and resets
  // cursors/size. Preserves allocated capacity so no capture-time alloc occurs.
  void clear_and_wipe();

  std::size_t allocated_capacity_frames() const;
  std::size_t effective_capacity_frames() const;
  std::size_t size_frames() const;
  std::size_t available_space_frames() const;
  std::size_t memory_bytes() const;
  bool is_empty() const;
  bool is_full() const;

  std::uint64_t total_written_frames() const;
  std::uint64_t total_read_frames() const;
  std::uint64_t total_dropped_frames() const;
  std::uint64_t overflow_count() const;
  std::uint64_t wipe_count() const;

 private:
  void wipe_all_locked();
  std::size_t pop_locked(std::int16_t* out_samples, std::size_t max_frames);
  void drop_oldest_locked(std::size_t count);

  mutable std::mutex mutex_;
  std::vector<std::int16_t> storage_;
  std::size_t allocated_capacity_ = 0;
  std::size_t effective_capacity_ = 0;
  std::size_t read_pos_ = 0;
  std::size_t write_pos_ = 0;
  std::size_t size_ = 0;
  std::uint64_t total_written_ = 0;
  std::uint64_t total_read_ = 0;
  std::uint64_t total_dropped_ = 0;
  std::uint64_t overflow_count_ = 0;
  std::uint64_t wipe_count_ = 0;
};

// ---------------------------------------------------------------------------
// Future STT Interface Boundary (Phase 2.7D — No Implementation Here)
// ---------------------------------------------------------------------------

// Move-only bounded utterance handed off to a future IAudioTranscriber.
// Wipes its internal PCM16 storage deterministically on wipe_and_clear() or destruction.
struct CompletedAudioUtterance {
  std::uint64_t session_id = 0;
  std::uint32_t sample_rate_hz = 16000;
  std::uint16_t channels = 1;
  std::uint32_t duration_ms = 0;
  bool had_speech_activity = false;
  bool overflow_occurred = false;
  std::vector<std::int16_t> pcm16_mono;

  CompletedAudioUtterance() = default;
  ~CompletedAudioUtterance();

  CompletedAudioUtterance(const CompletedAudioUtterance&) = delete;
  CompletedAudioUtterance& operator=(const CompletedAudioUtterance&) = delete;
  CompletedAudioUtterance(CompletedAudioUtterance&& other) noexcept;
  CompletedAudioUtterance& operator=(CompletedAudioUtterance&& other) noexcept;

  std::size_t frame_count() const { return pcm16_mono.size(); }
  bool empty() const { return pcm16_mono.empty(); }
  void wipe_and_clear();
};

struct TranscriptionResult {
  bool ok = false;
  bool cancelled = false;
  std::string text;
  std::string detected_language;
  float confidence = 0.0f;  // [0.0, 1.0], 0.0 when engine does not report confidence
  std::string engine_id;
  std::int64_t processing_ms = 0;
  std::string error;
};

// Abstract STT boundary for Phase 2.7D (e.g., future CPU-only Whisper engine).
// Zero model or engine coupling in Phase 2.7C.
class IAudioTranscriber {
 public:
  virtual ~IAudioTranscriber() = default;
  virtual bool is_available() const = 0;
  virtual const char* engine_name() const = 0;
  virtual TranscriptionResult transcribe(
      const CompletedAudioUtterance& utterance,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) = 0;
};

// ---------------------------------------------------------------------------
// Future TTS Interface Boundary (Phase 2.7E — No Implementation Here)
// ---------------------------------------------------------------------------

struct SpeechSynthesisRequest {
  std::string text;
  std::string voice_id;
  std::uint32_t target_sample_rate_hz = 48000;
  float speaking_rate = 1.0f;
};

struct SpeechSynthesisResult {
  bool ok = false;
  bool cancelled = false;
  std::uint64_t frames_generated = 0;
  std::string engine_id;
  std::string error;
};

// Callback receives bounded interleaved stereo PCM16 grains for playback;
// return false to stop synthesis immediately (e.g., cancellation / output closed).
using PcmStereoChunkCallback = std::function<bool(const std::int16_t* interleaved_stereo,
                                                  std::size_t frame_count,
                                                  std::uint32_t sample_rate_hz)>;

// Abstract TTS boundary for Phase 2.7E (e.g., future Tier-0 Flite/eSpeak NG).
// Zero synthesis engine or ONNX dependency in Phase 2.7C.
class ITextToSpeech {
 public:
  virtual ~ITextToSpeech() = default;
  virtual bool is_available() const = 0;
  virtual const char* engine_name() const = 0;
  virtual SpeechSynthesisResult synthesize(
      const SpeechSynthesisRequest& request,
      const PcmStereoChunkCallback& on_chunk,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) = 0;
};

// ---------------------------------------------------------------------------
// Diagnostics & Session Metadata (Strictly Zero Raw PCM Samples)
// ---------------------------------------------------------------------------

struct VoiceDiagnosticEvent {
  std::int64_t timestamp_ms = 0;
  std::uint64_t session_id = 0;
  VoiceState state = VoiceState::Idle;
  std::string category;
  std::string message;
};

struct VoiceDiagnostics {
  VoiceState state = VoiceState::Idle;
  VoiceErrorCode last_error = VoiceErrorCode::None;
  std::string last_error_message;
  std::uint64_t session_id = 0;
  std::uint64_t sessions_started = 0;
  std::uint64_t sessions_completed = 0;
  std::uint64_t sessions_cancelled = 0;
  std::uint64_t sessions_failed = 0;
  std::uint64_t frames_submitted = 0;
  std::uint64_t samples_submitted = 0;
  std::uint64_t samples_dropped = 0;
  std::uint64_t overflow_events = 0;
  std::uint64_t ring_buffered_frames = 0;
  std::uint64_t ring_effective_capacity_frames = 0;
  std::uint64_t ring_allocated_capacity_frames = 0;
  std::size_t ring_allocated_bytes = 0;
  std::uint64_t pressure_interrupts = 0;
  std::uint64_t buffer_wipes = 0;
  std::uint32_t active_capture_ms = 0;
  std::uint32_t sample_rate_hz = 16000;
  std::uint16_t channels = 1;
  bool input_available = false;
  bool ptt_active = false;
  bool speech_active = false;
  bool has_ready_utterance = false;
  bool detailed_diagnostics_enabled = true;
  bool is_shutdown = false;
  PressureLevel pressure_level = PressureLevel::Unknown;
  float last_rms_norm = 0.0f;
  float last_peak_norm = 0.0f;
  std::uint32_t silence_duration_ms = 0;
  std::vector<VoiceDiagnosticEvent> recent_events;
};

// Lightweight value/metadata representation of the current push-to-talk session.
class VoiceSession {
 public:
  VoiceSession() = default;

  void begin(std::uint64_t id, std::int64_t started_at_ms);
  void reset();

  bool can_accept_frames() const {
    return state_ == VoiceState::Listening || state_ == VoiceState::Capturing;
  }
  bool is_active() const {
    return state_ == VoiceState::Listening || state_ == VoiceState::Capturing ||
           state_ == VoiceState::Finalizing;
  }

  std::uint64_t id() const { return id_; }
  VoiceState state() const { return state_; }
  void set_state(VoiceState s) { state_ = s; }

  VoiceErrorCode error_code() const { return error_code_; }
  const std::string& error_message() const { return error_message_; }
  void set_error(VoiceErrorCode code, std::string message);

  std::int64_t started_at_ms() const { return started_at_ms_; }
  std::int64_t ended_at_ms() const { return ended_at_ms_; }
  void set_ended_at_ms(std::int64_t ts) { ended_at_ms_ = ts; }

  std::uint64_t frames_accepted() const { return frames_accepted_; }
  std::uint64_t samples_accepted() const { return samples_accepted_; }
  std::uint64_t samples_dropped() const { return samples_dropped_; }
  void record_frame(std::size_t written, std::size_t dropped);

  bool had_speech() const { return had_speech_; }
  void mark_speech() { had_speech_ = true; }
  bool overflowed() const { return overflowed_; }
  void mark_overflow() { overflowed_ = true; }
  bool pressure_interrupted() const { return pressure_interrupted_; }
  void mark_pressure_interrupted() { pressure_interrupted_ = true; }

  const std::shared_ptr<std::atomic<bool>>& cancel_flag() const { return cancel_flag_; }

 private:
  std::uint64_t id_ = 0;
  VoiceState state_ = VoiceState::Idle;
  VoiceErrorCode error_code_ = VoiceErrorCode::None;
  std::string error_message_;
  std::int64_t started_at_ms_ = 0;
  std::int64_t ended_at_ms_ = 0;
  std::uint64_t frames_accepted_ = 0;
  std::uint64_t samples_accepted_ = 0;
  std::uint64_t samples_dropped_ = 0;
  bool had_speech_ = false;
  bool overflowed_ = false;
  bool pressure_interrupted_ = false;
  std::shared_ptr<std::atomic<bool>> cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
};

// ---------------------------------------------------------------------------
// VoiceCore — Thread-Safe Push-to-Talk Voice Controller
// ---------------------------------------------------------------------------
//
// Owns the bounded PcmRingBuffer, VoiceActivityDetector, VoiceSession, and
// optional adapter pull worker. Integrates with ORBIT's existing ResourceManager
// via a named cleanup callback ("voice_core").
//
// Does NOT auto-start, does NOT run always-on listening, does NOT transmit
// audio over any network, and does NOT touch ConversationManager or UI.
class VoiceCore {
 public:
  using StateChangedCallback =
      std::function<void(VoiceState previous, VoiceState current, std::uint64_t session_id)>;

  VoiceCore(ResourceManager& resources,
            VoiceConfig config = {},
            orbit::platform::IAudioInput* input_adapter = nullptr);
  ~VoiceCore();

  VoiceCore(const VoiceCore&) = delete;
  VoiceCore& operator=(const VoiceCore&) = delete;

  // Optional metadata-only listener notified outside internal locks.
  void set_state_changed_callback(StateChangedCallback cb);

  // Explicit push-to-talk activation (never automatic).
  //   use_input_adapter == false: push frames manually via submit_frame().
  //   use_input_adapter == true: pull mono PCM16 frames from input_adapter on a
  //     dedicated worker thread (requires input_adapter != nullptr && is_supported()).
  bool activate_push_to_talk(bool use_input_adapter = false,
                             std::string* error_out = nullptr);

  // Submits one mono PCM16 frame while in Listening or Capturing state.
  // Rejects cleanly when Idle/Finalizing/Ready/Cancelled/Error/Critical/Shutdown.
  bool submit_frame(const std::int16_t* samples,
                    std::size_t frame_count,
                    std::uint32_t sample_rate_hz,
                    std::uint16_t channels = 1,
                    std::string* error_out = nullptr);
  bool submit_frame(const VoiceAudioFrameView& view, std::string* error_out = nullptr);
  // Consumes ownership of a move-only frame and wipes it before returning.
  bool submit_frame(VoiceAudioFrame&& frame, std::string* error_out = nullptr);

  // Releases push-to-talk: transitions Listening/Capturing -> Finalizing ->
  // ReadyForTranscription, moves bounded PCM out of the ring buffer into the
  // single-slot completed utterance buffer, and wipes the ring buffer immediately.
  bool release_push_to_talk(std::string* error_out = nullptr);

  // Transfers ownership of the completed utterance to the caller (for future
  // Phase 2.7D IAudioTranscriber), wipes any internal staged audio, and resets
  // session state back to Idle so zero audio is retained after completion.
  bool take_completed_utterance(CompletedAudioUtterance& out);

  // Immediate cancellation: stops capture worker, flips cancel flag, wipes all
  // transient PCM buffers, and transitions to Cancelled.
  void cancel(const std::string& reason = "cancelled");

  // Explicit reset back to Idle: stops any worker, wipes all PCM buffers, and
  // clears prior Cancelled/Error/ReadyForTranscription state.
  void reset_session();

  // Reports an external input failure (e.g., mic disconnected / read error).
  // Stops capture, wipes transient PCM buffers, and transitions to Error.
  void report_input_failure(const std::string& reason);

  // Explicitly notifies VoiceCore of a ResourceManager pressure level update.
  // (Also invoked automatically by the registered "voice_core" cleanup hook.)
  void on_pressure_level(PressureLevel level);

  // Clean idempotent shutdown: stops capture worker, joins thread, wipes all
  // PCM buffers, shuts down started input adapter, unregisters cleanup hook.
  void shutdown();

  // Read-only snapshots (never expose raw PCM samples).
  VoiceState state() const;
  VoiceSession session_snapshot() const;
  VoiceDiagnostics diagnostics() const;
  const VoiceConfig& config() const { return config_; }
  std::size_t allocated_ring_bytes() const { return ring_.memory_bytes(); }

  static constexpr const char* kCleanupHookName = "voice_core";

 private:
  void apply_pressure_locked(PressureLevel level,
                             std::string* stop_worker_reason_out,
                             bool& need_join_out,
                             std::thread& worker_to_join,
                             bool& stop_adapter_out,
                             StateChangedCallback& cb_out,
                             VoiceState& prev_out,
                             VoiceState& next_out,
                             std::uint64_t& session_id_out);
  void emit_diag_locked(const std::string& category, const std::string& message);
  void transition_locked(VoiceState next,
                         StateChangedCallback& cb_out,
                         VoiceState& prev_out,
                         VoiceState& next_out,
                         std::uint64_t& session_id_out);
  void wipe_all_audio_locked();
  void notify_state_change(const StateChangedCallback& cb,
                           VoiceState prev,
                           VoiceState next,
                           std::uint64_t session_id) const;
  void adapter_worker_loop(std::uint64_t session_id,
                           std::shared_ptr<std::atomic<bool>> cancel_flag);
  void join_worker_unlocked(std::thread& t);
  std::size_t effective_max_events_locked() const;
  static std::int64_t now_ms();

  ResourceManager& resources_;
  VoiceConfig config_;
  orbit::platform::IAudioInput* input_adapter_ = nullptr;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

  mutable std::mutex mutex_;
  PcmRingBuffer ring_;
  VoiceActivityDetector vad_;
  VoiceSession session_;
  CompletedAudioUtterance ready_utterance_;
  bool has_ready_utterance_ = false;

  StateChangedCallback state_cb_;
  bool is_shutdown_ = false;
  bool input_adapter_initialized_ = false;
  bool input_adapter_capturing_ = false;
  PressureLevel pressure_ = PressureLevel::Unknown;
  VoiceErrorCode last_error_ = VoiceErrorCode::None;
  std::string last_error_message_;

  std::uint64_t next_session_id_ = 1;
  std::uint64_t sessions_started_ = 0;
  std::uint64_t sessions_completed_ = 0;
  std::uint64_t sessions_cancelled_ = 0;
  std::uint64_t sessions_failed_ = 0;
  std::uint64_t frames_submitted_ = 0;
  std::uint64_t samples_submitted_ = 0;
  std::uint64_t samples_dropped_ = 0;
  std::uint64_t overflow_events_ = 0;
  std::uint64_t pressure_interrupts_ = 0;
  std::uint64_t buffer_wipes_ = 0;

  std::deque<VoiceDiagnosticEvent> diagnostics_;
  std::thread capture_worker_;
  bool worker_running_ = false;
};

}  // namespace orbit::voice
