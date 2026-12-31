// ORBIT Phase 2.7F — Portable Voice UI & Push-to-Talk Workflow Coordinator.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/voice_ui_controller.hpp"

#include <utility>

#include "core/tts_engine.hpp"

namespace orbit::voice {

namespace {

bool is_valid_utf8_strict(const std::string& s) {
  std::size_t i = 0;
  const std::size_t n = s.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      ++i;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      if ((c1 & 0xC0) != 0x80 || c < 0xC2) return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
      if (c == 0xE0 && c1 < 0xA0) return false;
      if (c == 0xED && c1 >= 0xA0) return false;
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
      if (c == 0xF0 && c1 < 0x90) return false;
      if (c > 0xF4 || (c == 0xF4 && c1 >= 0x90)) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

bool is_ascii_ws(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

}  // namespace

const char* to_string(VoiceUiState state) {
  switch (state) {
    case VoiceUiState::Idle:                return "Idle";
    case VoiceUiState::Listening:           return "Listening";
    case VoiceUiState::Processing:          return "Processing";
    case VoiceUiState::ReviewTranscription: return "Review transcription";
    case VoiceUiState::Speaking:            return "Speaking";
    case VoiceUiState::Cancelled:           return "Cancelled";
    case VoiceUiState::Unsupported:         return "Unsupported";
    case VoiceUiState::Error:               return "Error";
  }
  return "Idle";
}

bool validate_transcription_text(const std::string& raw,
                                 std::size_t max_bytes,
                                 std::string* trimmed_out,
                                 std::string* error_out) {
  if (!is_valid_utf8_strict(raw)) {
    if (error_out) *error_out = "Transcription contains invalid UTF-8";
    return false;
  }
  for (char c : raw) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc == 0 || uc == 0x7F || (uc < 0x20 && c != '\n' && c != '\r' && c != '\t')) {
      if (error_out) *error_out = "Transcription contains disallowed control characters";
      return false;
    }
  }
  std::size_t start = 0;
  while (start < raw.size() && is_ascii_ws(raw[start])) ++start;
  std::size_t end = raw.size();
  while (end > start && is_ascii_ws(raw[end - 1])) --end;
  const std::string trimmed = raw.substr(start, end - start);
  if (trimmed.empty()) {
    if (error_out) *error_out = "Transcription is empty";
    return false;
  }
  if (max_bytes > 0 && trimmed.size() > max_bytes) {
    if (error_out) *error_out = "Transcription exceeds maximum allowed length";
    return false;
  }
  if (trimmed_out) *trimmed_out = trimmed;
  return true;
}

VoiceUiController::VoiceUiController(ResourceManager& resources,
                                     VoiceCore& voice_core,
                                     IAudioTranscriber& transcriber,
                                     ITextToSpeech& tts,
                                     orbit::platform::IAudioInput* input_adapter,
                                     orbit::platform::IAudioOutput* output_adapter,
                                     VoiceUiConfig config)
    : resources_(resources),
      voice_core_(voice_core),
      transcriber_(transcriber),
      tts_(tts),
      input_adapter_(input_adapter),
      output_adapter_(output_adapter),
      config_(std::move(config)) {
  const auto alive = alive_;
  resources_.register_cleanup_callback(
      kCleanupHookName,
      [this, alive](PressureLevel level, const std::string& reason) -> std::uint64_t {
        if (!alive->load(std::memory_order_acquire)) {
          return 0;
        }
        on_pressure_level(level, reason);
        return 0;
      });
}

VoiceUiController::~VoiceUiController() {
  shutdown();
}

std::string VoiceUiController::trim_ascii_whitespace(const std::string& s) {
  std::size_t start = 0;
  while (start < s.size() && is_ascii_ws(s[start])) ++start;
  std::size_t end = s.size();
  while (end > start && is_ascii_ws(s[end - 1])) --end;
  return s.substr(start, end - start);
}

void VoiceUiController::set_state_locked(VoiceUiState next, const std::string& detail) {
  state_ = next;
  detail_message_ = detail;
  if (next == VoiceUiState::Error) {
    last_error_ = detail;
  } else if (next == VoiceUiState::Idle || next == VoiceUiState::Listening ||
             next == VoiceUiState::Processing || next == VoiceUiState::Speaking ||
             next == VoiceUiState::ReviewTranscription) {
    last_error_.clear();
  }
}

void VoiceUiController::join_stt_worker_unlocked(std::thread& t) {
  if (t.joinable()) {
    t.join();
  }
}

void VoiceUiController::join_tts_worker_unlocked(std::thread& t) {
  if (t.joinable()) {
    t.join();
  }
}

void VoiceUiController::reap_finished_workers_unlocked() {
  std::thread stt_to_join;
  std::thread tts_to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!stt_running_ && stt_worker_.joinable()) {
      stt_to_join = std::move(stt_worker_);
    }
    if (!tts_running_ && tts_worker_.joinable()) {
      tts_to_join = std::move(tts_worker_);
    }
  }
  join_stt_worker_unlocked(stt_to_join);
  join_tts_worker_unlocked(tts_to_join);
}

bool VoiceUiController::start_ptt(bool use_input_adapter, std::string* error_out) {
  reap_finished_workers_unlocked();

  const PressureLevel current_pressure = resources_.pressure_level();
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pressure_ = current_pressure;
    if (is_shutdown_) {
      const std::string msg = "Voice subsystem is shut down";
      if (error_out) *error_out = msg;
      return false;
    }
    ++ptt_attempts_;
    if (ptt_active_ || stt_running_ || tts_running_ ||
        state_ == VoiceUiState::Listening || state_ == VoiceUiState::Processing ||
        state_ == VoiceUiState::Speaking) {
      const std::string msg = "Voice action already in progress";
      if (error_out) *error_out = msg;
      return false;
    }
    if (current_pressure == PressureLevel::Critical) {
      ++pressure_interrupts_;
      const std::string msg = "Voice unavailable under critical memory pressure";
      set_state_locked(VoiceUiState::Error, msg);
      if (error_out) *error_out = msg;
      return false;
    }
    if (use_input_adapter && (input_adapter_ == nullptr || !input_adapter_->is_supported())) {
      ++ptt_unsupported_rejects_;
      pending_transcription_.clear();
      const std::string msg = "PS5 microphone input unsupported (AudioIn unavailable)";
      set_state_locked(VoiceUiState::Unsupported, msg);
      if (error_out) *error_out = msg;
      return false;
    }
    // Clear any stale draft before a new explicit PTT attempt.
    pending_transcription_.clear();
    detected_language_.clear();
    last_processing_ms_ = 0;
  }

  // Ensure a prior Cancelled/Error/ReadyForTranscription state in VoiceCore is
  // wiped and reset before starting a fresh explicit PTT session.
  const VoiceState vc_prev = voice_core_.state();
  if (vc_prev == VoiceState::Cancelled || vc_prev == VoiceState::Error ||
      vc_prev == VoiceState::ReadyForTranscription) {
    voice_core_.reset_session();
  }

  std::string vc_err;
  if (!voice_core_.activate_push_to_talk(use_input_adapter, &vc_err)) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool is_unsupported =
        vc_err.find("unsupported") != std::string::npos ||
        vc_err.find("unavailable") != std::string::npos;
    if (is_unsupported) {
      ++ptt_unsupported_rejects_;
      set_state_locked(VoiceUiState::Unsupported,
                       vc_err.empty() ? "Microphone input unavailable" : vc_err);
    } else {
      set_state_locked(VoiceUiState::Error,
                       vc_err.empty() ? "Failed to start Push-to-Talk" : vc_err);
    }
    if (error_out) *error_out = detail_message_;
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ptt_active_ = true;
    const std::string detail = (current_pressure == PressureLevel::Elevated)
                                   ? "Listening (reduced buffer under memory pressure)"
                                   : "Listening — release to transcribe";
    set_state_locked(VoiceUiState::Listening, detail);
  }
  return true;
}

bool VoiceUiController::submit_ptt_frame(const std::int16_t* samples,
                                         std::size_t frame_count,
                                         std::uint32_t sample_rate_hz,
                                         std::uint16_t channels,
                                         std::string* error_out) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_ || !ptt_active_ || state_ != VoiceUiState::Listening) {
      if (error_out) *error_out = "Push-to-Talk is not actively listening";
      return false;
    }
  }
  std::string err;
  const bool ok = voice_core_.submit_frame(samples, frame_count, sample_rate_hz, channels, &err);
  if (!ok) {
    // Check if VoiceCore transitioned to Error/Cancelled (e.g., overflow or Critical pressure).
    const VoiceState vc_state = voice_core_.state();
    if (vc_state == VoiceState::Error || vc_state == VoiceState::Cancelled) {
      std::lock_guard<std::mutex> lock(mutex_);
      ptt_active_ = false;
      if (vc_state == VoiceState::Cancelled) {
        set_state_locked(VoiceUiState::Cancelled,
                         err.empty() ? "Recording cancelled" : err);
      } else {
        set_state_locked(VoiceUiState::Error,
                         err.empty() ? "Recording failed" : err);
      }
    }
    if (error_out) *error_out = err;
    return false;
  }
  return true;
}

bool VoiceUiController::release_ptt(bool async, std::string* error_out) {
  reap_finished_workers_unlocked();

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "Voice subsystem is shut down";
      return false;
    }
    if (!ptt_active_ || state_ != VoiceUiState::Listening) {
      if (error_out) *error_out = "No active Push-to-Talk recording";
      return false;
    }
    ptt_active_ = false;
  }

  std::string vc_err;
  if (!voice_core_.release_push_to_talk(&vc_err)) {
    std::lock_guard<std::mutex> lock(mutex_);
    const VoiceState vc_state = voice_core_.state();
    if (vc_state == VoiceState::Cancelled) {
      set_state_locked(VoiceUiState::Cancelled, vc_err.empty() ? "Recording cancelled" : vc_err);
    } else {
      set_state_locked(VoiceUiState::Error, vc_err.empty() ? "Failed to finalize recording" : vc_err);
    }
    if (error_out) *error_out = detail_message_;
    return false;
  }

  CompletedAudioUtterance utterance;
  if (!voice_core_.take_completed_utterance(utterance)) {
    std::lock_guard<std::mutex> lock(mutex_);
    set_state_locked(VoiceUiState::Error, "No audio captured");
    if (error_out) *error_out = detail_message_;
    return false;
  }

  if (utterance.empty()) {
    utterance.wipe_and_clear();
    std::lock_guard<std::mutex> lock(mutex_);
    ++transcriptions_empty_;
    set_state_locked(VoiceUiState::Error, "Recording was empty");
    if (error_out) *error_out = detail_message_;
    return false;
  }

  if (config_.reject_overflowed_utterance && utterance.overflow_occurred) {
    utterance.wipe_and_clear();
    std::lock_guard<std::mutex> lock(mutex_);
    ++transcriptions_failed_;
    set_state_locked(VoiceUiState::Error, "Recording overflowed buffer; please retry");
    if (error_out) *error_out = detail_message_;
    return false;
  }

  std::shared_ptr<std::atomic<bool>> cancel_flag;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      utterance.wipe_and_clear();
      if (error_out) *error_out = "Voice subsystem is shut down";
      return false;
    }
    if (resources_.pressure_level() == PressureLevel::Critical) {
      utterance.wipe_and_clear();
      ++pressure_interrupts_;
      set_state_locked(VoiceUiState::Error, "Transcription blocked under critical memory pressure");
      if (error_out) *error_out = detail_message_;
      return false;
    }
    if (!transcriber_.is_available()) {
      utterance.wipe_and_clear();
      ++transcriptions_failed_;
      set_state_locked(VoiceUiState::Error, "Offline speech-to-text engine is unavailable");
      if (error_out) *error_out = detail_message_;
      return false;
    }
    cancel_flag = std::make_shared<std::atomic<bool>>(false);
    stt_cancel_flag_ = cancel_flag;
    stt_running_ = true;
    pending_transcription_.clear();
    set_state_locked(VoiceUiState::Processing, "Transcribing locally...");
  }

  if (async) {
    std::thread worker([this, u = std::move(utterance), cancel_flag]() mutable {
      run_transcription_worker(std::move(u), std::move(cancel_flag));
    });
    std::lock_guard<std::mutex> lock(mutex_);
    stt_worker_ = std::move(worker);
    return true;
  }

  run_transcription_worker(std::move(utterance), std::move(cancel_flag));
  const VoiceUiSnapshot snap = snapshot();
  if (snap.state == VoiceUiState::ReviewTranscription) {
    return true;
  }
  if (error_out) {
    *error_out = snap.last_error.empty() ? snap.detail_message : snap.last_error;
  }
  return false;
}

void VoiceUiController::run_transcription_worker(
    CompletedAudioUtterance utterance,
    std::shared_ptr<std::atomic<bool>> cancel_flag) {
  TranscriptionResult res = transcriber_.transcribe(utterance, cancel_flag);
  // Immediately wipe transient PCM once transcription returns.
  utterance.wipe_and_clear();

  std::lock_guard<std::mutex> lock(mutex_);
  stt_running_ = false;
  if (stt_cancel_flag_ == cancel_flag) {
    stt_cancel_flag_.reset();
  }
  last_processing_ms_ = res.processing_ms;
  detected_language_ = res.detected_language;

  if (is_shutdown_) {
    pending_transcription_.clear();
    set_state_locked(VoiceUiState::Idle, "Voice shut down");
    return;
  }

  if (res.cancelled || (cancel_flag && cancel_flag->load(std::memory_order_acquire))) {
    ++transcriptions_cancelled_;
    pending_transcription_.clear();
    if (state_ == VoiceUiState::Processing) {
      set_state_locked(VoiceUiState::Cancelled, "Transcription cancelled");
    }
    return;
  }

  if (!res.ok) {
    ++transcriptions_failed_;
    pending_transcription_.clear();
    const std::string err = res.error.empty() ? "Transcription failed" : res.error;
    set_state_locked(VoiceUiState::Error, err);
    return;
  }

  std::string trimmed;
  std::string val_err;
  if (!validate_transcription_text(res.text, config_.max_transcription_bytes, &trimmed, &val_err)) {
    const std::string raw_trim = trim_ascii_whitespace(res.text);
    pending_transcription_.clear();
    if (raw_trim.empty()) {
      ++transcriptions_empty_;
      set_state_locked(VoiceUiState::Error, "No speech recognized (empty transcription)");
    } else {
      ++transcriptions_failed_;
      set_state_locked(VoiceUiState::Error, val_err);
    }
    return;
  }

  ++transcriptions_ok_;
  pending_transcription_ = std::move(trimmed);
  set_state_locked(VoiceUiState::ReviewTranscription,
                   "Review recognized text before sending");
}

bool VoiceUiController::update_pending_transcription(const std::string& edited_text,
                                                     std::string* error_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (state_ != VoiceUiState::ReviewTranscription) {
    if (error_out) *error_out = "No transcription waiting for review";
    return false;
  }
  std::string trimmed;
  std::string val_err;
  if (!validate_transcription_text(edited_text, config_.max_transcription_bytes, &trimmed, &val_err)) {
    if (error_out) *error_out = val_err;
    return false;
  }
  pending_transcription_ = std::move(trimmed);
  detail_message_ = "Transcription updated — press Send to confirm";
  return true;
}

bool VoiceUiController::take_transcription_for_submit(std::string& text_out,
                                                      std::string* error_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (is_shutdown_) {
    if (error_out) *error_out = "Voice subsystem is shut down";
    return false;
  }
  if (state_ != VoiceUiState::ReviewTranscription || pending_transcription_.empty()) {
    if (error_out) *error_out = "No reviewed transcription ready to submit";
    return false;
  }
  std::string trimmed;
  std::string val_err;
  if (!validate_transcription_text(pending_transcription_, config_.max_transcription_bytes,
                                   &trimmed, &val_err)) {
    if (error_out) *error_out = val_err;
    return false;
  }
  text_out = std::move(trimmed);
  pending_transcription_.clear();
  ++transcriptions_submitted_;
  set_state_locked(VoiceUiState::Idle, "Transcription sent to chat");
  return true;
}

void VoiceUiController::discard_transcription() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!pending_transcription_.empty() || state_ == VoiceUiState::ReviewTranscription) {
    pending_transcription_.clear();
    ++transcriptions_discarded_;
    set_state_locked(VoiceUiState::Cancelled, "Transcription discarded");
  }
}

void VoiceUiController::set_voice_output_enabled(bool enabled) {
  bool should_stop = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    voice_output_enabled_ = enabled;
    if (!enabled && (tts_running_ || state_ == VoiceUiState::Speaking)) {
      should_stop = true;
    } else if (!enabled && state_ == VoiceUiState::Idle) {
      detail_message_ = "Voice output disabled";
    } else if (enabled && state_ == VoiceUiState::Idle) {
      if (output_adapter_ == nullptr || !output_adapter_->is_supported()) {
        detail_message_ = "Voice output enabled (audio output unavailable on this device)";
      } else if (!tts_.is_available()) {
        detail_message_ = "Voice output enabled (offline TTS engine unavailable)";
      } else {
        detail_message_ = "Voice output ready";
      }
    }
  }
  if (should_stop) {
    stop_speaking();
  }
}

bool VoiceUiController::is_voice_output_enabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return voice_output_enabled_;
}

bool VoiceUiController::speak_text(const std::string& text,
                                   bool async,
                                   std::string* error_out) {
  reap_finished_workers_unlocked();

  const PressureLevel current_pressure = resources_.pressure_level();
  std::shared_ptr<std::atomic<bool>> cancel_flag;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pressure_ = current_pressure;
    if (is_shutdown_) {
      if (error_out) *error_out = "Voice subsystem is shut down";
      return false;
    }
    if (!voice_output_enabled_) {
      ++tts_skipped_disabled_;
      if (error_out) *error_out = "Voice output is disabled";
      return false;
    }
    if (ptt_active_ || stt_running_ || tts_running_ ||
        state_ == VoiceUiState::Listening || state_ == VoiceUiState::Processing ||
        state_ == VoiceUiState::Speaking) {
      if (error_out) *error_out = "Voice subsystem is busy";
      return false;
    }
    if (current_pressure == PressureLevel::Critical) {
      ++pressure_interrupts_;
      const std::string msg = "Speech output skipped under critical memory pressure";
      detail_message_ = msg;
      if (error_out) *error_out = msg;
      return false;
    }
    if (output_adapter_ == nullptr || !output_adapter_->is_supported()) {
      ++tts_skipped_unavailable_;
      const std::string msg = "Audio output unavailable on this device";
      detail_message_ = msg;
      if (error_out) *error_out = msg;
      return false;
    }
    if (!tts_.is_available()) {
      ++tts_skipped_unavailable_;
      const std::string msg = "Offline TTS engine unavailable";
      detail_message_ = msg;
      if (error_out) *error_out = msg;
      return false;
    }
    std::string val_err;
    if (!validate_tts_text(text, config_.max_transcription_bytes, &val_err)) {
      ++tts_failed_;
      if (error_out) *error_out = val_err;
      return false;
    }
    cancel_flag = std::make_shared<std::atomic<bool>>(false);
    tts_cancel_flag_ = cancel_flag;
    tts_running_ = true;
    set_state_locked(VoiceUiState::Speaking, "Speaking response...");
  }

  if (async) {
    std::thread worker([this, text, cancel_flag]() {
      run_tts_worker(text, std::move(cancel_flag));
    });
    std::lock_guard<std::mutex> lock(mutex_);
    tts_worker_ = std::move(worker);
    return true;
  }

  run_tts_worker(text, std::move(cancel_flag));
  const VoiceUiSnapshot snap = snapshot();
  if (snap.state == VoiceUiState::Idle) {
    return true;
  }
  if (error_out) {
    *error_out = snap.last_error.empty() ? snap.detail_message : snap.last_error;
  }
  return false;
}

void VoiceUiController::run_tts_worker(std::string text,
                                       std::shared_ptr<std::atomic<bool>> cancel_flag) {
  SpeechSynthesisRequest req;
  req.text = std::move(text);
  req.voice_id = config_.tts_voice_id;
  req.target_sample_rate_hz = config_.tts_target_sample_rate_hz;
  req.speaking_rate = config_.tts_speaking_rate;

  PcmStereoChunkCallback cb;
  if (output_adapter_ != nullptr) {
    cb = make_audio_output_chunk_callback(*output_adapter_);
  }

  SpeechSynthesisResult res = tts_.synthesize(req, cb, cancel_flag);

  std::lock_guard<std::mutex> lock(mutex_);
  tts_running_ = false;
  if (tts_cancel_flag_ == cancel_flag) {
    tts_cancel_flag_.reset();
  }

  if (is_shutdown_) {
    set_state_locked(VoiceUiState::Idle, "Voice shut down");
    return;
  }

  if (res.cancelled || (cancel_flag && cancel_flag->load(std::memory_order_acquire))) {
    ++tts_cancelled_;
    if (state_ == VoiceUiState::Speaking) {
      set_state_locked(VoiceUiState::Cancelled, "Speech cancelled");
    }
    return;
  }

  if (!res.ok) {
    ++tts_failed_;
    set_state_locked(VoiceUiState::Error,
                     res.error.empty() ? "Speech output failed" : res.error);
    return;
  }

  ++tts_spoken_;
  if (state_ == VoiceUiState::Speaking) {
    set_state_locked(VoiceUiState::Idle, "Ready");
  }
}

void VoiceUiController::stop_speaking() {
  std::thread tts_to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (tts_cancel_flag_) {
      tts_cancel_flag_->store(true, std::memory_order_release);
    }
    if (tts_worker_.joinable() && tts_worker_.get_id() != std::this_thread::get_id()) {
      tts_to_join = std::move(tts_worker_);
    }
    if (state_ == VoiceUiState::Speaking) {
      set_state_locked(VoiceUiState::Cancelled, "Speech stopped");
    }
  }
  join_tts_worker_unlocked(tts_to_join);
}

void VoiceUiController::cancel(const std::string& reason) {
  bool was_ptt = false;
  std::thread stt_to_join;
  std::thread tts_to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    was_ptt = ptt_active_;
    ptt_active_ = false;
    if (stt_cancel_flag_) {
      stt_cancel_flag_->store(true, std::memory_order_release);
    }
    if (tts_cancel_flag_) {
      tts_cancel_flag_->store(true, std::memory_order_release);
    }
    if (stt_worker_.joinable() && stt_worker_.get_id() != std::this_thread::get_id()) {
      stt_to_join = std::move(stt_worker_);
    }
    if (tts_worker_.joinable() && tts_worker_.get_id() != std::this_thread::get_id()) {
      tts_to_join = std::move(tts_worker_);
    }
    if (!pending_transcription_.empty()) {
      pending_transcription_.clear();
      ++transcriptions_discarded_;
    }
    set_state_locked(VoiceUiState::Cancelled,
                     reason.empty() ? "Voice cancelled" : reason);
  }
  if (was_ptt) {
    voice_core_.cancel(reason);
  }
  join_stt_worker_unlocked(stt_to_join);
  join_tts_worker_unlocked(tts_to_join);
}

void VoiceUiController::reset_to_idle() {
  reap_finished_workers_unlocked();
  bool should_reset_core = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ptt_active_ || stt_running_ || tts_running_ ||
        state_ == VoiceUiState::Listening || state_ == VoiceUiState::Processing ||
        state_ == VoiceUiState::Speaking) {
      return;
    }
    pending_transcription_.clear();
    set_state_locked(VoiceUiState::Idle, "Ready");
    should_reset_core = true;
  }
  if (should_reset_core) {
    const VoiceState vc_state = voice_core_.state();
    if (vc_state == VoiceState::Cancelled || vc_state == VoiceState::Error ||
        vc_state == VoiceState::ReadyForTranscription) {
      voice_core_.reset_session();
    }
  }
}

void VoiceUiController::on_pressure_level(PressureLevel level, const std::string& reason) {
  bool need_cancel = false;
  std::string cancel_reason;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    pressure_ = level;
    if (level == PressureLevel::Critical &&
        (ptt_active_ || stt_running_ || tts_running_ ||
         state_ == VoiceUiState::Listening || state_ == VoiceUiState::Processing ||
         state_ == VoiceUiState::Speaking)) {
      ++pressure_interrupts_;
      need_cancel = true;
      cancel_reason = "Interrupted by critical memory pressure (" + reason + ")";
    }
  }
  if (need_cancel) {
    cancel(cancel_reason);
  }
}

void VoiceUiController::wait_for_idle() {
  std::thread stt_to_join;
  std::thread tts_to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stt_worker_.joinable() && stt_worker_.get_id() != std::this_thread::get_id()) {
      stt_to_join = std::move(stt_worker_);
    }
    if (tts_worker_.joinable() && tts_worker_.get_id() != std::this_thread::get_id()) {
      tts_to_join = std::move(tts_worker_);
    }
  }
  join_stt_worker_unlocked(stt_to_join);
  join_tts_worker_unlocked(tts_to_join);
}

void VoiceUiController::shutdown() {
  alive_->store(false, std::memory_order_release);
  resources_.unregister_cleanup_callback(kCleanupHookName);

  bool was_ptt = false;
  std::thread stt_to_join;
  std::thread tts_to_join;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      return;
    }
    is_shutdown_ = true;
    was_ptt = ptt_active_;
    ptt_active_ = false;
    if (stt_cancel_flag_) {
      stt_cancel_flag_->store(true, std::memory_order_release);
    }
    if (tts_cancel_flag_) {
      tts_cancel_flag_->store(true, std::memory_order_release);
    }
    if (stt_worker_.joinable() && stt_worker_.get_id() != std::this_thread::get_id()) {
      stt_to_join = std::move(stt_worker_);
    }
    if (tts_worker_.joinable() && tts_worker_.get_id() != std::this_thread::get_id()) {
      tts_to_join = std::move(tts_worker_);
    }
    pending_transcription_.clear();
    set_state_locked(VoiceUiState::Idle, "Voice shut down");
  }
  if (was_ptt) {
    voice_core_.cancel("shutdown");
  }
  join_stt_worker_unlocked(stt_to_join);
  join_tts_worker_unlocked(tts_to_join);
}

VoiceUiSnapshot VoiceUiController::snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  VoiceUiSnapshot s;
  s.state = state_;
  s.input_supported = (input_adapter_ != nullptr && input_adapter_->is_supported());
  s.stt_available = transcriber_.is_available();
  s.tts_available = tts_.is_available();
  s.output_supported = (output_adapter_ != nullptr && output_adapter_->is_supported());
  s.voice_output_enabled = voice_output_enabled_;
  s.ptt_active = ptt_active_;
  s.busy = ptt_active_ || stt_running_ || tts_running_ ||
           state_ == VoiceUiState::Listening || state_ == VoiceUiState::Processing ||
           state_ == VoiceUiState::Speaking;
  s.has_pending_transcription = !pending_transcription_.empty();
  s.is_shutdown = is_shutdown_;
  s.pressure_level = pressure_;
  s.pressure_limited = (pressure_ == PressureLevel::Elevated ||
                        pressure_ == PressureLevel::Critical);
  s.pending_transcription = pending_transcription_;
  s.status_label = to_string(state_);
  s.detail_message = detail_message_;
  s.last_error = last_error_;
  s.detected_language = detected_language_;
  s.last_processing_ms = last_processing_ms_;

  s.ptt_attempts = ptt_attempts_;
  s.ptt_unsupported_rejects = ptt_unsupported_rejects_;
  s.transcriptions_ok = transcriptions_ok_;
  s.transcriptions_empty = transcriptions_empty_;
  s.transcriptions_failed = transcriptions_failed_;
  s.transcriptions_cancelled = transcriptions_cancelled_;
  s.transcriptions_submitted = transcriptions_submitted_;
  s.transcriptions_discarded = transcriptions_discarded_;
  s.tts_spoken = tts_spoken_;
  s.tts_skipped_disabled = tts_skipped_disabled_;
  s.tts_skipped_unavailable = tts_skipped_unavailable_;
  s.tts_cancelled = tts_cancelled_;
  s.tts_failed = tts_failed_;
  s.pressure_interrupts = pressure_interrupts_;
  return s;
}

VoiceUiState VoiceUiController::state() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return state_;
}

}  // namespace orbit::voice
