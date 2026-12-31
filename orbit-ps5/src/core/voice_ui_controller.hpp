// ORBIT Phase 2.7F — Portable Voice UI & Push-to-Talk Workflow Coordinator.
//
// Coordinates the existing portable voice components without duplicating them:
//   - VoiceCore          (bounded PCM16 mono capture, VAD, overflow, wipe)
//   - IAudioTranscriber  (WhisperTranscriber)
//   - ITextToSpeech      (FliteTtsEngine)
//   - IAudioInput        (honest capability check; Ps5AudioInput is unsupported)
//   - IAudioOutput       (honest capability check; Ps5AudioOutput is unsupported)
//   - ResourceManager    (named "voice_ui" cleanup hook + pressure unwinding)
//
// Strict invariants:
//   - ZERO PS5/Sony SDK headers or symbols; zero EGL/UI framework dependencies.
//   - NO always-on listening; NO automatic start; NO automatic submission.
//   - NO fabricated microphone input or fake transcripts/audio.
//   - NO raw PCM persistence to disk and NO raw audio samples in snapshots/logs.
//   - Default voice_output_enabled = false (never speaks unexpectedly).
//   - Explicit user review/edit/discard/confirm required before chat submission.
//   - Manual text-chat pipeline remains independent and fully functional.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "core/resource_manager.hpp"
#include "core/voice_core.hpp"
#include "platform/platform_interfaces.hpp"

namespace orbit::voice {

// Exact UI states surfaced in ORBIT's Chat view (Phase 2.7F).
enum class VoiceUiState : std::uint8_t {
  Idle = 0,
  Listening,
  Processing,
  ReviewTranscription,
  Speaking,
  Cancelled,
  Unsupported,
  Error,
};

const char* to_string(VoiceUiState state);

// Copyable, PCM-free snapshot consumed by OrbitUiSnapshot and Dashboard.
struct VoiceUiSnapshot {
  VoiceUiState state = VoiceUiState::Idle;
  bool input_supported = false;
  bool stt_available = false;
  bool tts_available = false;
  bool output_supported = false;
  bool voice_output_enabled = false;
  bool ptt_active = false;
  bool busy = false;
  bool has_pending_transcription = false;
  bool is_shutdown = false;
  bool pressure_limited = false;
  PressureLevel pressure_level = PressureLevel::Unknown;
  std::string pending_transcription;
  std::string status_label = "Idle";
  std::string detail_message;
  std::string last_error;
  std::string detected_language;
  std::int64_t last_processing_ms = 0;

  // Aggregate metadata counters (zero raw PCM or audio blobs).
  std::uint64_t ptt_attempts = 0;
  std::uint64_t ptt_unsupported_rejects = 0;
  std::uint64_t transcriptions_ok = 0;
  std::uint64_t transcriptions_empty = 0;
  std::uint64_t transcriptions_failed = 0;
  std::uint64_t transcriptions_cancelled = 0;
  std::uint64_t transcriptions_submitted = 0;
  std::uint64_t transcriptions_discarded = 0;
  std::uint64_t tts_spoken = 0;
  std::uint64_t tts_skipped_disabled = 0;
  std::uint64_t tts_skipped_unavailable = 0;
  std::uint64_t tts_cancelled = 0;
  std::uint64_t tts_failed = 0;
  std::uint64_t pressure_interrupts = 0;
};

struct VoiceUiConfig {
  std::size_t max_transcription_bytes = 2048;
  std::uint32_t tts_target_sample_rate_hz = 48000;
  float tts_speaking_rate = 1.0f;
  std::string tts_voice_id;
  // Reject utterances flagged with overflow_occurred so incomplete audio is
  // never silently transcribed or offered for submission.
  bool reject_overflowed_utterance = true;
};

// Validates editable transcription text (strict RFC 3629 UTF-8, byte cap,
// non-empty after trim, no embedded NUL or disallowed control characters).
bool validate_transcription_text(const std::string& raw,
                                 std::size_t max_bytes,
                                 std::string* trimmed_out = nullptr,
                                 std::string* error_out = nullptr);

// Thread-safe Push-to-Talk, STT review, and opt-in TTS coordinator.
class VoiceUiController {
 public:
  VoiceUiController(ResourceManager& resources,
                    VoiceCore& voice_core,
                    IAudioTranscriber& transcriber,
                    ITextToSpeech& tts,
                    orbit::platform::IAudioInput* input_adapter,
                    orbit::platform::IAudioOutput* output_adapter,
                    VoiceUiConfig config = {});
  ~VoiceUiController();

  VoiceUiController(const VoiceUiController&) = delete;
  VoiceUiController& operator=(const VoiceUiController&) = delete;

  // Starts an explicit Push-to-Talk capture session (never always-on).
  // When use_input_adapter == true, honestly transitions to Unsupported if
  // input_adapter is null or reports is_supported() == false.
  bool start_ptt(bool use_input_adapter = true, std::string* error_out = nullptr);

  // Forwards a PCM16 mono frame to VoiceCore while Listening.
  // Provided for host tests and future verified audio inputs only.
  bool submit_ptt_frame(const std::int16_t* samples,
                        std::size_t frame_count,
                        std::uint32_t sample_rate_hz,
                        std::uint16_t channels = 1,
                        std::string* error_out = nullptr);

  // Releases Push-to-Talk, finalizes the bounded utterance from VoiceCore,
  // wipes transient ring storage, and transcribes via IAudioTranscriber.
  // Never auto-submits recognized text to chat.
  bool release_ptt(bool async = false, std::string* error_out = nullptr);

  // Updates the draft transcript during ReviewTranscription state.
  bool update_pending_transcription(const std::string& edited_text,
                                    std::string* error_out = nullptr);

  // Explicitly consumes the reviewed transcript for submission to text chat.
  // Fails unless in ReviewTranscription with valid non-empty UTF-8 text.
  bool take_transcription_for_submit(std::string& text_out,
                                     std::string* error_out = nullptr);

  // Discards any pending transcript and returns cleanly to Cancelled.
  void discard_transcription();

  // Opt-in voice output control (OFF by default). Turning off while Speaking
  // cancels active playback immediately.
  void set_voice_output_enabled(bool enabled);
  bool is_voice_output_enabled() const;

  // Speaks an assistant response strictly through ITextToSpeech + IAudioOutput.
  // Never initializes TTS unnecessarily when disabled, output is unsupported,
  // TTS is unavailable, or memory pressure is Critical.
  bool speak_text(const std::string& text,
                  bool async = false,
                  std::string* error_out = nullptr);

  // Stops active TTS playback cleanly.
  void stop_speaking();

  // Cancels any active capture, transcription, or speech playback immediately,
  // clears pending transcription, wipes transient PCM, and moves to Cancelled.
  void cancel(const std::string& reason = "cancelled");

  // Returns terminal non-busy states (Cancelled/Unsupported/Error) to Idle.
  void reset_to_idle();

  // Handles ResourceManager pressure events so voice never remains stuck active.
  void on_pressure_level(PressureLevel level, const std::string& reason = "pressure");

  // Joins any background STT/TTS worker threads (safe for tests & teardown).
  void wait_for_idle();

  // Idempotent clean shutdown: cancels active operations, joins workers, clears
  // pending transcription, unregisters the "voice_ui" cleanup hook.
  void shutdown();

  VoiceUiSnapshot snapshot() const;
  VoiceUiState state() const;

  static constexpr const char* kCleanupHookName = "voice_ui";

 private:
  void run_transcription_worker(CompletedAudioUtterance utterance,
                                std::shared_ptr<std::atomic<bool>> cancel_flag);
  void run_tts_worker(std::string text,
                      std::shared_ptr<std::atomic<bool>> cancel_flag);
  void join_stt_worker_unlocked(std::thread& t);
  void join_tts_worker_unlocked(std::thread& t);
  void reap_finished_workers_unlocked();
  void set_state_locked(VoiceUiState next, const std::string& detail = {});
  static std::string trim_ascii_whitespace(const std::string& s);

  ResourceManager& resources_;
  VoiceCore& voice_core_;
  IAudioTranscriber& transcriber_;
  ITextToSpeech& tts_;
  orbit::platform::IAudioInput* input_adapter_ = nullptr;
  orbit::platform::IAudioOutput* output_adapter_ = nullptr;
  VoiceUiConfig config_;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);

  mutable std::mutex mutex_;
  VoiceUiState state_ = VoiceUiState::Idle;
  bool voice_output_enabled_ = false;
  bool ptt_active_ = false;
  bool stt_running_ = false;
  bool tts_running_ = false;
  bool is_shutdown_ = false;
  PressureLevel pressure_ = PressureLevel::Unknown;
  std::string pending_transcription_;
  std::string detail_message_;
  std::string last_error_;
  std::string detected_language_;
  std::int64_t last_processing_ms_ = 0;

  std::shared_ptr<std::atomic<bool>> stt_cancel_flag_;
  std::shared_ptr<std::atomic<bool>> tts_cancel_flag_;
  std::thread stt_worker_;
  std::thread tts_worker_;

  std::uint64_t ptt_attempts_ = 0;
  std::uint64_t ptt_unsupported_rejects_ = 0;
  std::uint64_t transcriptions_ok_ = 0;
  std::uint64_t transcriptions_empty_ = 0;
  std::uint64_t transcriptions_failed_ = 0;
  std::uint64_t transcriptions_cancelled_ = 0;
  std::uint64_t transcriptions_submitted_ = 0;
  std::uint64_t transcriptions_discarded_ = 0;
  std::uint64_t tts_spoken_ = 0;
  std::uint64_t tts_skipped_disabled_ = 0;
  std::uint64_t tts_skipped_unavailable_ = 0;
  std::uint64_t tts_cancelled_ = 0;
  std::uint64_t tts_failed_ = 0;
  std::uint64_t pressure_interrupts_ = 0;
};

}  // namespace orbit::voice
