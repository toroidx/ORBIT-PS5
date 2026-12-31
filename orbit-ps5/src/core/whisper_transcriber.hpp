// ORBIT Phase 2.7D — Offline CPU-only Speech Recognition (STT) behind IAudioTranscriber.
//
// Integrates whisper.cpp (pinned to v1.9.6 / commit 96ec4d9823e9d0211944172da35f9f29134af990)
// strictly behind orbit::voice::IAudioTranscriber and an injectable IWhisperRuntimeBackend
// seam so host unit tests exercise full lifecycle, cancellation, pressure eviction,
// resampling, privacy wiping, and error paths without bundling or downloading models.
//
// Architectural & privacy invariants:
//   - CPU-only inference (GGML_VULKAN=OFF, GGML_OPENMP=OFF, use_gpu = false).
//   - Symbol isolation enforced externally by scripts/verify-whisper-symbols.sh
//     (liborbit_whisper_isolated.a keeps only whisper_* C API symbols global).
//   - NO model files bundled; NO automatic download; NO model load at startup.
//   - Explicit lazy load / unload with ResourceManager pressure & budget tracking
//     via ModelBudget::voice_stt_model_bytes (0 whenever unloaded).
//   - NEVER persists raw PCM to disk or logs raw audio samples.
//   - NEVER auto-submits transcripts to ConversationManager or the text-chat pipeline.
//   - ZERO PS5/Sony SDK headers or symbols; portable C++17.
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

#include "core/pcm_resampler.hpp"
#include "core/resource_manager.hpp"
#include "core/voice_core.hpp"

namespace orbit::voice {

// ---------------------------------------------------------------------------
// Pinned Upstream Reference Metadata (Verified Live — Zero Models Bundled)
// ---------------------------------------------------------------------------

inline constexpr const char* kWhisperCppRepo = "https://github.com/ggml-org/whisper.cpp.git";
inline constexpr const char* kWhisperCppTag = "v1.9.6";
inline constexpr const char* kWhisperCppCommit = "96ec4d9823e9d0211944172da35f9f29134af990";
inline constexpr const char* kDefaultWhisperModelFile = "ggml-tiny.en-q5_1.bin";
inline constexpr std::uint32_t kWhisperSampleRateHz = 16000;

// HuggingFace ggerganov/whisper.cpp LFS metadata (NOT downloaded or bundled).
inline constexpr std::uint64_t kTinyEnQ5_1ExpectedFileBytes = 32166155ull;
inline constexpr const char* kTinyEnQ5_1ExpectedSha256 =
    "c77c5766f1cef09b6b7d47f21b546cbddd4157886b3b5d6d4f709e91e66c7c2b";

// Explicitly budgeted (NOT measured on PS5 Zen 2 hardware) runtime RAM envelope
// covering quantized weights + whisper_state + scratch buffers for tiny.en-q5_1.
inline constexpr std::uint64_t kTinyEnQ5_1PlannedRuntimeBytes = 192ull * 1024ull * 1024ull;

// ---------------------------------------------------------------------------
// Configuration, Model Metadata & Privacy-Safe Diagnostics
// ---------------------------------------------------------------------------

struct WhisperConfig {
  // Path to a user-provided local whisper.cpp GGML model file (never bundled).
  std::string model_path;
  // Expected language hint (e.g., "en") or "auto" for detection.
  std::string language = "en";
  // CPU inference threads (clamped to [1, 8] to avoid starving PS5 UI/LLM threads).
  std::int32_t cpu_threads = 2;
  // When true (default), model is loaded lazily on transcribe() and unloaded on
  // completion so memory returns to the pool immediately while voice is idle.
  bool unload_after_transcribe = true;
  // Reject utterances where VoiceCore's VAD detected no speech activity.
  bool require_speech_activity = true;
  // Allow loading/transcribing under PressureLevel::Elevated (Critical is always blocked).
  bool allow_under_elevated_pressure = false;
  // Do not translate foreign speech to English unless explicitly requested.
  bool translate = false;
  // Maximum accepted utterance duration for a single STT call.
  std::uint32_t max_utterance_ms = 30000;
  // Minimum accepted utterance duration (avoids wasting CPU on click glitches).
  std::uint32_t min_utterance_ms = 100;
  // Maximum accepted model file size on disk (default 256 MiB; hard cap 2 GiB).
  std::uint64_t max_model_file_bytes = 256ull * 1024ull * 1024ull;
  // Planned runtime budget charged to ResourceManager::ModelBudget::voice_stt_model_bytes
  // while the model is loaded. If 0, derived from max(kTinyEnQ5_1PlannedRuntimeBytes,
  // 4 * file_bytes). Explicitly labeled as budgeted, NOT measured telemetry.
  std::uint64_t budgeted_runtime_bytes = 0;

  static constexpr std::int32_t kMinCpuThreads = 1;
  static constexpr std::int32_t kMaxCpuThreads = 8;
  static constexpr std::uint64_t kHardMaxModelFileBytes = 2ull * 1024ull * 1024ull * 1024ull;

  bool is_valid(std::string* error_out = nullptr) const;
};

struct WhisperModelInfo {
  std::string path;
  std::uint64_t file_bytes = 0;
  std::uint64_t budgeted_runtime_bytes = 0;
  bool loaded = false;
};

struct WhisperRuntimeResult {
  bool ok = false;
  bool cancelled = false;
  std::string text;
  std::string detected_language;
  float confidence = 0.0f;
  std::string error;
};

// Metadata-only diagnostics — strictly ZERO raw PCM samples or audio blobs.
struct WhisperDiagnostics {
  std::string backend_id;
  bool backend_available = false;
  bool model_loaded = false;
  bool is_shutdown = false;
  std::string model_path;
  std::uint64_t model_file_bytes = 0;
  std::uint64_t budgeted_runtime_bytes = 0;
  PressureLevel last_pressure = PressureLevel::Unknown;
  std::uint64_t load_attempts = 0;
  std::uint64_t load_successes = 0;
  std::uint64_t load_failures = 0;
  std::uint64_t unloads = 0;
  std::uint64_t pressure_evictions = 0;
  std::uint64_t transcribe_attempts = 0;
  std::uint64_t transcribe_successes = 0;
  std::uint64_t transcribe_empty_rejected = 0;
  std::uint64_t transcribe_cancelled = 0;
  std::uint64_t transcribe_failures = 0;
  std::uint64_t pressure_rejections = 0;
  std::uint64_t buffers_wiped = 0;
  std::uint64_t last_input_frames = 0;
  std::uint32_t last_input_rate_hz = 0;
  std::uint64_t last_resampled_frames = 0;
  std::int64_t last_processing_ms = 0;
  std::string last_detected_language;
  std::string last_error;
};

// ---------------------------------------------------------------------------
// Injectable Runtime Backend Seam
// ---------------------------------------------------------------------------

class IWhisperRuntimeBackend {
 public:
  virtual ~IWhisperRuntimeBackend() = default;
  virtual bool is_available() const = 0;
  virtual const char* backend_id() const = 0;
  virtual bool load_model(const std::string& model_path,
                          std::uint64_t file_bytes,
                          const WhisperConfig& config,
                          std::string* error_out) = 0;
  virtual void unload_model() = 0;
  virtual bool is_model_loaded() const = 0;
  virtual WhisperRuntimeResult transcribe_float32(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) = 0;
  // Optional dual-flag overload so both caller cancellation and internal
  // pressure/shutdown eviction can abort inference without mutating caller flags.
  virtual WhisperRuntimeResult transcribe_float32_cancellable(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) {
    return transcribe_float32(pcm16khz_mono, sample_count, config,
                              caller_cancel_flag ? caller_cancel_flag : internal_cancel_flag);
  }
};

// Returns WhisperCppRuntimeBackend when compiled with ORBIT_HAVE_WHISPER_CPP,
// otherwise UnavailableWhisperRuntimeBackend (honestly reports unavailable).
std::unique_ptr<IWhisperRuntimeBackend> make_default_whisper_backend();

// Explicitly unavailable fallback backend (zero fake transcripts).
class UnavailableWhisperRuntimeBackend final : public IWhisperRuntimeBackend {
 public:
  bool is_available() const override { return false; }
  const char* backend_id() const override { return "whisper.cpp-unavailable"; }
  bool load_model(const std::string& model_path,
                  std::uint64_t file_bytes,
                  const WhisperConfig& config,
                  std::string* error_out) override;
  void unload_model() override {}
  bool is_model_loaded() const override { return false; }
  WhisperRuntimeResult transcribe_float32(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override;
};

// ---------------------------------------------------------------------------
// WhisperTranscriber — Concrete IAudioTranscriber
// ---------------------------------------------------------------------------

class WhisperTranscriber final : public IAudioTranscriber {
 public:
  WhisperTranscriber(ResourceManager& resources,
                     WhisperConfig config = {},
                     std::unique_ptr<IWhisperRuntimeBackend> backend = nullptr);
  ~WhisperTranscriber() override;

  WhisperTranscriber(const WhisperTranscriber&) = delete;
  WhisperTranscriber& operator=(const WhisperTranscriber&) = delete;

  // IAudioTranscriber implementation.
  // Does NOT auto-submit results to ConversationManager or persist raw audio.
  bool is_available() const override;
  const char* engine_name() const override;
  TranscriptionResult transcribe(
      const CompletedAudioUtterance& utterance,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override;

  // Explicit model lifecycle (NEVER called in constructor / startup).
  bool load_model(std::string* error_out = nullptr);
  void unload_model();
  bool is_model_loaded() const;

  // Updates configuration cleanly; unloads any currently loaded model if the
  // model path or max size changes. Returns false if config is invalid or busy.
  bool set_config(const WhisperConfig& config, std::string* error_out = nullptr);
  WhisperConfig config() const;

  // Handles ResourceManager pressure notifications (also called by cleanup hook).
  std::uint64_t on_pressure_level(PressureLevel level, const std::string& reason = "pressure");

  // Idempotent safe shutdown: cancels in-flight inference, unloads model, zeroes
  // voice_stt_model_bytes, and unregisters the ResourceManager cleanup hook.
  void shutdown();

  WhisperModelInfo model_info() const;
  WhisperDiagnostics diagnostics() const;

  static constexpr const char* kCleanupHookName = "whisper_stt";

  // Validates a model path against emptiness, embedded NUL, symlinks, non-regular
  // files, zero size, and max_file_bytes. Populates file_bytes_out on success.
  static bool validate_model_path(const std::string& path,
                                  std::uint64_t max_file_bytes,
                                  std::uint64_t& file_bytes_out,
                                  std::string* error_out);

  // Computes explicitly budgeted runtime bytes (NOT measured telemetry).
  static std::uint64_t compute_budgeted_runtime_bytes(std::uint64_t file_bytes,
                                                      const WhisperConfig& config);

 private:
  bool is_pressure_blocked_locked(PressureLevel level,
                                  const WhisperConfig& cfg,
                                  std::string* reason_out) const;
  bool wait_for_idle_slot_locked(std::unique_lock<std::mutex>& lock);
  void finish_op_and_notify_locked();
  void set_budget_unlocked(std::uint64_t bytes);
  static std::string trim_transcript(const std::string& raw);
  static std::int64_t now_ms();

  ResourceManager& resources_;
  std::unique_ptr<IWhisperRuntimeBackend> backend_;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

  mutable std::mutex mutex_;
  std::condition_variable op_cv_;
  WhisperConfig config_;
  WhisperModelInfo model_info_;
  WhisperDiagnostics diagnostics_;
  bool op_in_flight_ = false;
  bool evict_requested_ = false;
  bool is_shutdown_ = false;
  std::shared_ptr<std::atomic<bool>> active_cancel_flag_;
};

}  // namespace orbit::voice
