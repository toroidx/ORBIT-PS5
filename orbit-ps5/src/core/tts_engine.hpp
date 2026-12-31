// ORBIT Phase 2.7E — Lightweight Offline Text-to-Speech (TTS) behind ITextToSpeech.
//
// Selected Tier-0 engine: CMU Flite v2.2 (BSD-like runtime, pure ANSI C, zero
// external dependencies, zero FetchContent, zero mandatory runtime data directory
// when compiled with built-in C voices like cmu_us_kal16 / cmu_us_slt).
// Evaluated alternative: eSpeak NG 1.52.0 (GPL-3.0, 100+ languages incl. Turkish,
// deferred due to CMake FetchContent sonic dep and host-built espeak-ng-data step).
//
// Architectural & privacy invariants:
//   - Completely offline; ZERO cloud TTS; ZERO network requests.
//   - Symbol isolation enforced externally by scripts/verify-tts-symbols.sh
//     (liborbit_flite_isolated.a keeps only flite_*/delete_wave/register_cmu_us_*
//     and unregister_cmu_us_* C API symbols global).
//   - NO automatic speech start; NO microphone capture; NO UI/chat side effects.
//   - Lazy engine init / unload with ResourceManager pressure & budget tracking
//     via ModelBudget::voice_tts_model_bytes (0 whenever unloaded).
//   - Bounded sentence chunking + bounded interleaved stereo PCM16 output compatible
//     with orbit::platform::IAudioOutput::play_pcm16_stereo().
//   - NEVER persists raw PCM to disk or logs raw audio samples.
//   - Deterministically wipes transient mono/resampled/stereo PCM buffers on every exit.
//   - ZERO PS5/Sony SDK headers or symbols; portable C++17.
//   - Does NOT claim PS5 AudioOut streaming verification on FW 14.42.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/pcm_resampler.hpp"
#include "core/resource_manager.hpp"
#include "core/voice_core.hpp"
#include "platform/platform_interfaces.hpp"

namespace orbit::voice {

// ---------------------------------------------------------------------------
// Pinned Upstream Reference Metadata (Verified Live via GitHub API)
// ---------------------------------------------------------------------------

inline constexpr const char* kFliteRepo = "https://github.com/festvox/flite.git";
inline constexpr const char* kFliteTag = "v2.2";
inline constexpr const char* kFliteCommit = "e9e2e37c329dbe98bfeb27a1828ef9a71fa84f88";
inline constexpr const char* kDefaultFliteVoice = "cmu_us_kal16";
inline constexpr std::uint32_t kFliteDefaultSampleRateHz = 16000;

// Evaluated alternative (documented fallback for future multilingual/Turkish support).
inline constexpr const char* kEspeakNgAltRepo = "https://github.com/espeak-ng/espeak-ng.git";
inline constexpr const char* kEspeakNgAltTag = "1.52.0";
inline constexpr const char* kEspeakNgAltCommit = "4870adfa25b1a32b4361592f1be8a40337c58d6c";

// Explicitly budgeted (NOT measured on PS5 Zen 2 hardware) runtime RAM envelope
// covering Flite static/heap structures + transient single-sentence waveform.
inline constexpr std::uint64_t kFlitePlannedRuntimeBytes = 12ull * 1024ull * 1024ull;

// ---------------------------------------------------------------------------
// Configuration, Chunk Metadata & Privacy-Safe Diagnostics
// ---------------------------------------------------------------------------

struct TtsConfig {
  std::string default_voice_id = kDefaultFliteVoice;
  // Default PS5 mixer/AudioOut target rate; supports [8000, 48000] Hz.
  std::uint32_t default_target_sample_rate_hz = 48000;
  // Maximum accepted input UTF-8 byte length per synthesize() call.
  std::size_t max_text_bytes = 2048;
  // Sentence-level chunk cap so Flite never synthesizes unbounded paragraphs in RAM.
  std::size_t max_chunk_bytes = 256;
  // Interleaved stereo PCM16 callback grain size (frames; 1024 @ 48 kHz = 21.3 ms).
  std::size_t output_chunk_frames = 1024;
  // Maximum total output frames per synthesize() call (default 30 s @ 48 kHz).
  std::uint64_t max_total_output_frames = 48000ull * 30ull;
  // Maximum mono frames accepted from a single sentence synthesis call (~15 s @ 16 kHz).
  std::size_t max_sentence_frames = 16000u * 15u;
  // Allowed speaking rate multiplier [0.5, 2.0].
  float min_speaking_rate = 0.5f;
  float max_speaking_rate = 2.0f;
  // Lazy lifecycle: unload engine after synthesize() finishes to keep idle budget 0.
  bool unload_after_synthesize = true;
  // Allow synthesis under PressureLevel::Elevated (Critical is always blocked).
  bool allow_under_elevated_pressure = false;
  // Explicitly budgeted (NOT measured) bytes reported to ResourceManager while loaded.
  std::uint64_t budgeted_runtime_bytes = kFlitePlannedRuntimeBytes;

  static constexpr std::size_t kHardMaxTextBytes = 8192;
  static constexpr std::size_t kMinChunkBytes = 32;
  static constexpr std::size_t kMaxOutputChunkFrames = 8192;
  static constexpr std::uint64_t kHardMaxTotalOutputFrames = 48000ull * 60ull;

  bool is_valid(std::string* error_out = nullptr) const;
};

struct TtsSynthChunk {
  bool ok = false;
  bool cancelled = false;
  std::uint32_t sample_rate_hz = kFliteDefaultSampleRateHz;
  std::vector<std::int16_t> pcm16_mono;
  std::string error;

  TtsSynthChunk() = default;
  ~TtsSynthChunk();

  TtsSynthChunk(const TtsSynthChunk&) = delete;
  TtsSynthChunk& operator=(const TtsSynthChunk&) = delete;
  TtsSynthChunk(TtsSynthChunk&& other) noexcept;
  TtsSynthChunk& operator=(TtsSynthChunk&& other) noexcept;

  void wipe_and_clear();
};

// Metadata-only diagnostics — strictly ZERO raw PCM samples or spoken text retained.
struct TtsDiagnostics {
  std::string backend_id;
  bool backend_available = false;
  bool engine_loaded = false;
  bool is_shutdown = false;
  std::string active_voice_id;
  std::uint64_t budgeted_runtime_bytes = 0;
  PressureLevel last_pressure = PressureLevel::Unknown;
  std::uint64_t init_attempts = 0;
  std::uint64_t init_successes = 0;
  std::uint64_t init_failures = 0;
  std::uint64_t unloads = 0;
  std::uint64_t pressure_evictions = 0;
  std::uint64_t synth_attempts = 0;
  std::uint64_t synth_successes = 0;
  std::uint64_t synth_validation_rejected = 0;
  std::uint64_t synth_cancelled = 0;
  std::uint64_t synth_failures = 0;
  std::uint64_t output_callback_stopped = 0;
  std::uint64_t pressure_rejections = 0;
  std::uint64_t chunks_synthesized = 0;
  std::uint64_t total_frames_emitted = 0;
  std::uint64_t buffers_wiped = 0;
  std::uint32_t last_source_rate_hz = 0;
  std::uint32_t last_target_rate_hz = 0;
  std::uint64_t last_frames_emitted = 0;
  std::string last_error;
};

// ---------------------------------------------------------------------------
// Text Validation, Sentence Chunking & IAudioOutput Adapter
// ---------------------------------------------------------------------------

// Validates UTF-8 encoding (strict RFC 3629), byte bounds, non-emptiness,
// embedded NUL, and disallowed control characters.
bool validate_tts_text(const std::string& text,
                       std::size_t max_bytes,
                       std::string* error_out = nullptr);

// Splits validated UTF-8 text into bounded sentence chunks <= max_chunk_bytes
// without cutting inside a multi-byte UTF-8 sequence.
std::vector<std::string> split_tts_sentences(const std::string& text,
                                             std::size_t max_chunk_bytes);

// Adapts an orbit::platform::IAudioOutput into a PcmStereoChunkCallback for
// ITextToSpeech::synthesize(). Returns false immediately if output is unsupported
// or play_pcm16_stereo() fails. Does NOT claim PS5 streaming support.
PcmStereoChunkCallback make_audio_output_chunk_callback(
    orbit::platform::IAudioOutput& output);

// ---------------------------------------------------------------------------
// Injectable Runtime Backend Seam
// ---------------------------------------------------------------------------

class ITtsRuntimeBackend {
 public:
  virtual ~ITtsRuntimeBackend() = default;
  virtual bool is_available() const = 0;
  virtual const char* backend_id() const = 0;
  virtual bool init_engine(const std::string& voice_id,
                           const TtsConfig& config,
                           std::string* error_out) = 0;
  virtual void shutdown_engine() = 0;
  virtual bool is_engine_loaded() const = 0;
  virtual TtsSynthChunk synthesize_chunk(
      const std::string& text_chunk,
      const std::string& voice_id,
      float speaking_rate,
      std::size_t max_frames,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) = 0;
};

// Returns FliteRuntimeBackend when compiled with ORBIT_HAVE_FLITE,
// otherwise UnavailableTtsRuntimeBackend (honestly reports unavailable).
std::unique_ptr<ITtsRuntimeBackend> make_default_tts_backend();

// Explicitly unavailable fallback backend (zero fake audio).
class UnavailableTtsRuntimeBackend final : public ITtsRuntimeBackend {
 public:
  bool is_available() const override { return false; }
  const char* backend_id() const override { return "flite-unavailable"; }
  bool init_engine(const std::string& voice_id,
                   const TtsConfig& config,
                   std::string* error_out) override;
  void shutdown_engine() override {}
  bool is_engine_loaded() const override { return false; }
  TtsSynthChunk synthesize_chunk(
      const std::string& text_chunk,
      const std::string& voice_id,
      float speaking_rate,
      std::size_t max_frames,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) override;
};

// ---------------------------------------------------------------------------
// FliteTtsEngine — Concrete ITextToSpeech
// ---------------------------------------------------------------------------

class FliteTtsEngine final : public ITextToSpeech {
 public:
  FliteTtsEngine(ResourceManager& resources,
                 TtsConfig config = {},
                 std::unique_ptr<ITtsRuntimeBackend> backend = nullptr);
  ~FliteTtsEngine() override;

  FliteTtsEngine(const FliteTtsEngine&) = delete;
  FliteTtsEngine& operator=(const FliteTtsEngine&) = delete;

  // ITextToSpeech implementation.
  // Never persists raw audio, never starts mic capture, never mutates chat state.
  bool is_available() const override;
  const char* engine_name() const override;
  SpeechSynthesisResult synthesize(
      const SpeechSynthesisRequest& request,
      const PcmStereoChunkCallback& on_chunk,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override;

  // Explicit lazy engine lifecycle (NEVER called in constructor / startup).
  bool initialize_engine(std::string* error_out = nullptr);
  void unload_engine();
  bool is_engine_loaded() const;

  bool set_config(const TtsConfig& config, std::string* error_out = nullptr);
  TtsConfig config() const;

  // Handles ResourceManager pressure notifications (also called by cleanup hook).
  std::uint64_t on_pressure_level(PressureLevel level, const std::string& reason = "pressure");

  // Idempotent safe shutdown: cancels in-flight synthesis, unloads engine, zeroes
  // voice_tts_model_bytes, and unregisters the ResourceManager cleanup hook.
  void shutdown();

  TtsDiagnostics diagnostics() const;

  static constexpr const char* kCleanupHookName = "tts_engine";

 private:
  bool is_pressure_blocked_locked(PressureLevel level,
                                  const TtsConfig& cfg,
                                  std::string* reason_out) const;
  bool wait_for_idle_slot_locked(std::unique_lock<std::mutex>& lock);
  void finish_op_and_notify_locked();
  void set_budget_unlocked(std::uint64_t bytes);

  ResourceManager& resources_;
  std::unique_ptr<ITtsRuntimeBackend> backend_;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

  mutable std::mutex mutex_;
  std::condition_variable op_cv_;
  TtsConfig config_;
  TtsDiagnostics diagnostics_;
  bool engine_loaded_ = false;
  bool op_in_flight_ = false;
  bool evict_requested_ = false;
  bool is_shutdown_ = false;
  std::shared_ptr<std::atomic<bool>> active_cancel_flag_;
};

}  // namespace orbit::voice
