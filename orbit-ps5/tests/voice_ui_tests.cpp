// ORBIT Phase 2.7F — Host tests for VoiceUiController, OrbitApp voice wiring,
// honest PS5 unsupported AudioIn/AudioOut handling, STT review/edit/discard/submit,
// opt-in TTS, ResourceManager pressure unwinding, shutdown, manual text-chat
// regression, and Chat UI state / CircleBackController transitions.
//
// Compiles cleanly under:
//   -std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/resource_manager.hpp"
#include "core/tts_engine.hpp"
#include "core/voice_core.hpp"
#include "core/voice_ui_controller.hpp"
#include "core/whisper_transcriber.hpp"
#include "orbit_app.hpp"
#include "orbit_ui_state.hpp"
#include "platform/platform_interfaces.hpp"

namespace {

namespace fs = std::filesystem;
using orbit::PressureLevel;
using orbit::ResourceManager;
using orbit::UnloadStrategy;
using orbit::voice::CompletedAudioUtterance;
using orbit::voice::IAudioTranscriber;
using orbit::voice::ITextToSpeech;
using orbit::voice::PcmStereoChunkCallback;
using orbit::voice::SpeechSynthesisRequest;
using orbit::voice::SpeechSynthesisResult;
using orbit::voice::TranscriptionResult;
using orbit::voice::VoiceConfig;
using orbit::voice::VoiceCore;
using orbit::voice::VoiceUiController;
using orbit::voice::VoiceUiState;

std::vector<std::int16_t> make_sine_mono(std::size_t frames, std::uint32_t rate_hz) {
  std::vector<std::int16_t> out(frames, 0);
  constexpr double kTwoPi = 6.28318530717958647692;
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(rate_hz);
    out[i] = static_cast<std::int16_t>(12000.0 * std::sin(kTwoPi * 440.0 * t));
  }
  return out;
}

class FakeAudioInput final : public orbit::platform::IAudioInput {
 public:
  explicit FakeAudioInput(bool supported) : supported_(supported) {}
  bool is_supported() const override { return supported_; }
  bool init(std::string& error_out) override {
    if (!supported_) {
      error_out = "unsupported";
      return false;
    }
    return true;
  }
  bool start_capture(std::string& error_out) override {
    if (!supported_) {
      error_out = "unsupported";
      return false;
    }
    return true;
  }
  void stop_capture() override {}
  std::size_t read_pcm16_mono(std::int16_t* /*out_samples*/, std::size_t /*max_frames*/) override {
    return 0;
  }
  void shutdown() override {}

 private:
  bool supported_ = false;
};

class FakeAudioOutput final : public orbit::platform::IAudioOutput {
 public:
  explicit FakeAudioOutput(bool supported) : supported_(supported) {}
  bool is_supported() const override { return supported_; }
  bool init(std::string& error_out) override {
    if (!supported_) {
      error_out = "unsupported";
      return false;
    }
    return true;
  }
  bool play_pcm16_stereo(const std::int16_t* /*samples*/,
                         std::size_t frame_count,
                         std::uint32_t /*sample_rate_hz*/) override {
    if (!supported_) return false;
    frames_played.fetch_add(frame_count, std::memory_order_relaxed);
    return !fail_play.load(std::memory_order_relaxed);
  }
  void shutdown() override {}

  std::atomic<std::uint64_t> frames_played{0};
  std::atomic<bool> fail_play{false};

 private:
  bool supported_ = false;
};

class FakeTranscriber final : public IAudioTranscriber {
 public:
  enum class Mode { Ok, Empty, Fail, Cancel, SlowOk };

  bool is_available() const override { return available.load(); }
  const char* engine_name() const override { return "fake-stt"; }
  TranscriptionResult transcribe(
      const CompletedAudioUtterance& utterance,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    calls.fetch_add(1);
    TranscriptionResult r;
    r.engine_id = "fake-stt";
    r.processing_ms = 7;
    if (utterance.empty()) {
      r.error = "empty utterance";
      return r;
    }
    if (mode == Mode::SlowOk) {
      started.store(true);
      for (int i = 0; i < 100; ++i) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
          r.cancelled = true;
          r.error = "cancelled";
          return r;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      r.ok = true;
      r.text = reply_text;
      r.detected_language = "en";
      return r;
    }
    if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
      r.cancelled = true;
      r.error = "cancelled";
      return r;
    }
    switch (mode) {
      case Mode::Ok:
        r.ok = true;
        r.text = reply_text;
        r.detected_language = "en";
        break;
      case Mode::Empty:
        r.ok = true;
        r.text = "   \n\t  ";
        break;
      case Mode::Cancel:
        r.cancelled = true;
        r.error = "cancelled by engine";
        break;
      case Mode::Fail:
      case Mode::SlowOk:
        r.ok = false;
        r.error = "decoder error";
        break;
    }
    return r;
  }

  std::atomic<bool> available{true};
  std::atomic<bool> started{false};
  std::atomic<int> calls{0};
  Mode mode = Mode::Ok;
  std::string reply_text = "Where is the next bonfire?";
};

class FakeTts final : public ITextToSpeech {
 public:
  enum class Mode { Ok, Fail, SlowOk };

  bool is_available() const override { return available.load(); }
  const char* engine_name() const override { return "fake-tts"; }
  SpeechSynthesisResult synthesize(
      const SpeechSynthesisRequest& request,
      const PcmStereoChunkCallback& on_chunk,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    calls.fetch_add(1);
    SpeechSynthesisResult r;
    r.engine_id = "fake-tts";
    if (mode == Mode::Fail) {
      r.error = "tts synthesis failed";
      return r;
    }
    if (mode == Mode::SlowOk) {
      started.store(true);
      std::vector<std::int16_t> chunk(256 * 2, 100);
      for (int i = 0; i < 100; ++i) {
        if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
          r.cancelled = true;
          r.error = "cancelled";
          return r;
        }
        if (on_chunk && !on_chunk(chunk.data(), 256, request.target_sample_rate_hz)) {
          r.cancelled = true;
          r.error = "output stopped";
          return r;
        }
        r.frames_generated += 256;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      r.ok = true;
      return r;
    }
    std::vector<std::int16_t> chunk(512 * 2, 120);
    if (on_chunk && !on_chunk(chunk.data(), 512, request.target_sample_rate_hz)) {
      r.error = "audio output rejected chunk";
      return r;
    }
    r.ok = true;
    r.frames_generated = 512;
    return r;
  }

  std::atomic<bool> available{true};
  std::atomic<bool> started{false};
  std::atomic<int> calls{0};
  Mode mode = Mode::Ok;
};

void test_unsupported_input_and_initial_state() {
  ResourceManager resources(UnloadStrategy::RestartProcessLoadExec);
  FakeAudioInput unsupported_in(false);
  FakeAudioOutput unsupported_out(false);
  VoiceCore vc(resources, VoiceConfig{}, &unsupported_in);
  FakeTranscriber stt;
  FakeTts tts;
  VoiceUiController ui(resources, vc, stt, tts, &unsupported_in, &unsupported_out);

  auto snap = ui.snapshot();
  assert(snap.state == VoiceUiState::Idle);
  assert(!snap.input_supported);
  assert(!snap.output_supported);
  assert(!snap.voice_output_enabled);
  assert(!snap.ptt_active);
  assert(!snap.busy);
  assert(stt.calls.load() == 0);
  assert(tts.calls.load() == 0);

  std::string err;
  assert(!ui.start_ptt(true, &err));
  assert(!err.empty());
  snap = ui.snapshot();
  assert(snap.state == VoiceUiState::Unsupported);
  assert(snap.ptt_unsupported_rejects == 1);
  assert(!snap.ptt_active);
  assert(stt.calls.load() == 0);

  // Repeating unsupported press remains honest and never fabricates audio.
  assert(!ui.start_ptt(true, &err));
  assert(ui.snapshot().ptt_unsupported_rejects == 2);
  assert(ui.snapshot().state == VoiceUiState::Unsupported);

  ui.reset_to_idle();
  assert(ui.state() == VoiceUiState::Idle);
  ui.shutdown();
  std::cout << "  [PASS] 1. Initial state & honest unsupported AudioIn rejection\n";
}

void test_ptt_lifecycle_cancel_and_overflow() {
  ResourceManager resources(UnloadStrategy::RestartProcessLoadExec);
  FakeAudioInput in(true);
  FakeAudioOutput out(false);
  VoiceConfig cfg;
  cfg.sample_rate_hz = 16000;
  cfg.frame_size_frames = 320;
  cfg.max_capture_ms = 500;
  cfg.elevated_max_capture_ms = 250;
  cfg.allow_overwrite_oldest = false;
  VoiceCore vc(resources, cfg, &in);
  FakeTranscriber stt;
  FakeTts tts;
  VoiceUiController ui(resources, vc, stt, tts, &in, &out);

  std::string err;
  assert(ui.start_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Listening);

  // Duplicate session rejected cleanly.
  assert(!ui.start_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Listening);

  const auto frame = make_sine_mono(1600, 16000);
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(ui.release_ptt(false, &err));
  assert(ui.state() == VoiceUiState::ReviewTranscription);
  assert(ui.snapshot().pending_transcription == "Where is the next bonfire?");
  assert(ui.snapshot().transcriptions_submitted == 0);  // NEVER auto-submitted!

  // Cancel during Listening wipes and leaves clean Cancelled state.
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  ui.cancel("user_cancelled");
  assert(ui.state() == VoiceUiState::Cancelled);
  assert(!ui.snapshot().has_pending_transcription);
  assert(!ui.snapshot().ptt_active);

  // Cancel during async Processing.
  stt.mode = FakeTranscriber::Mode::SlowOk;
  stt.started.store(false);
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(ui.release_ptt(true, &err));
  while (!stt.started.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  ui.cancel("cancel_stt");
  assert(ui.state() == VoiceUiState::Cancelled);
  assert(!ui.snapshot().has_pending_transcription);

  // Overflowed recording fails cleanly and never auto-submits.
  stt.mode = FakeTranscriber::Mode::Ok;
  assert(ui.start_ptt(false, &err));
  const auto big = make_sine_mono(16000, 16000);  // > 500 ms buffer
  assert(!ui.submit_ptt_frame(big.data(), big.size(), 16000, 1, &err));
  assert(ui.state() == VoiceUiState::Error);
  assert(!ui.snapshot().ptt_active);

  ui.shutdown();
  std::cout << "  [PASS] 2. PTT lifecycle, duplicate reject, async cancel & overflow\n";
}

void test_stt_outcomes_and_review_workflow() {
  ResourceManager resources(UnloadStrategy::RestartProcessLoadExec);
  FakeAudioInput in(true);
  FakeAudioOutput out(false);
  VoiceCore vc(resources, VoiceConfig{}, &in);
  FakeTranscriber stt;
  FakeTts tts;
  VoiceUiController ui(resources, vc, stt, tts, &in, &out);

  const auto frame = make_sine_mono(3200, 16000);
  std::string err;

  // Empty transcription.
  stt.mode = FakeTranscriber::Mode::Empty;
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(!ui.release_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Error);
  assert(ui.snapshot().transcriptions_empty == 1);
  assert(!ui.snapshot().has_pending_transcription);

  // Failed transcription.
  stt.mode = FakeTranscriber::Mode::Fail;
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(!ui.release_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Error);
  assert(ui.snapshot().transcriptions_failed == 1);

  // Unavailable transcriber.
  stt.available.store(false);
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(!ui.release_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Error);
  stt.available.store(true);

  // Success -> review -> invalid edit rejected -> valid edit -> discard.
  stt.mode = FakeTranscriber::Mode::Ok;
  stt.reply_text = "  Initial text  ";
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(ui.release_ptt(false, &err));
  assert(ui.state() == VoiceUiState::ReviewTranscription);
  assert(ui.snapshot().pending_transcription == "Initial text");

  assert(!ui.update_pending_transcription("   ", &err));
  assert(!ui.update_pending_transcription(std::string("\xFF\xFE"), &err));
  assert(ui.update_pending_transcription("Edited Turkish: merhaba şığüö", &err));
  assert(ui.snapshot().pending_transcription == "Edited Turkish: merhaba şığüö");

  ui.discard_transcription();
  assert(ui.state() == VoiceUiState::Cancelled);
  assert(!ui.snapshot().has_pending_transcription);
  assert(ui.snapshot().transcriptions_discarded == 1);
  std::string out_text;
  assert(!ui.take_transcription_for_submit(out_text, &err));

  // Success -> explicit submit consumes once.
  stt.reply_text = "Confirm boss phase two";
  assert(ui.start_ptt(false, &err));
  assert(ui.submit_ptt_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(ui.release_ptt(false, &err));
  assert(ui.take_transcription_for_submit(out_text, &err));
  assert(out_text == "Confirm boss phase two");
  assert(ui.state() == VoiceUiState::Idle);
  assert(ui.snapshot().transcriptions_submitted == 1);
  assert(!ui.take_transcription_for_submit(out_text, &err));

  ui.shutdown();
  std::cout << "  [PASS] 3. STT empty/fail/unavailable, UTF-8 edit, discard & explicit submit\n";
}

void test_tts_opt_in_unavailable_and_cancel() {
  ResourceManager resources(UnloadStrategy::RestartProcessLoadExec);
  FakeAudioInput in(true);
  FakeAudioOutput out(false);
  VoiceCore vc(resources, VoiceConfig{}, &in);
  FakeTranscriber stt;
  FakeTts tts;
  VoiceUiController ui(resources, vc, stt, tts, &in, &out);

  std::string err;
  // Disabled by default -> zero calls to TTS.
  assert(!ui.speak_text("Hello world", false, &err));
  assert(tts.calls.load() == 0);
  assert(ui.snapshot().tts_skipped_disabled == 1);

  // Enabled but output unsupported -> zero calls to TTS.
  ui.set_voice_output_enabled(true);
  assert(!ui.speak_text("Hello world", false, &err));
  assert(tts.calls.load() == 0);
  assert(ui.snapshot().tts_skipped_unavailable == 1);

  // Now test with supported output.
  FakeAudioOutput out_ok(true);
  VoiceUiController ui2(resources, vc, stt, tts, &in, &out_ok);
  ui2.set_voice_output_enabled(true);

  tts.available.store(false);
  assert(!ui2.speak_text("Hello world", false, &err));
  assert(tts.calls.load() == 0);
  assert(ui2.snapshot().tts_skipped_unavailable == 1);

  tts.available.store(true);
  tts.mode = FakeTts::Mode::Ok;
  assert(ui2.speak_text("Hello world", false, &err));
  assert(out_ok.frames_played.load() == 512);
  assert(ui2.snapshot().tts_spoken == 1);
  assert(ui2.state() == VoiceUiState::Idle);

  // Engine failure surfaces Error cleanly.
  tts.mode = FakeTts::Mode::Fail;
  assert(!ui2.speak_text("Fail case", false, &err));
  assert(ui2.state() == VoiceUiState::Error);
  assert(ui2.snapshot().tts_failed == 1);

  // Async playback + overlapping rejection + toggle-off cancel.
  tts.mode = FakeTts::Mode::SlowOk;
  tts.started.store(false);
  assert(ui2.speak_text("Long spoken response", true, &err));
  while (!tts.started.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  assert(!ui2.speak_text("Overlap should fail", false, &err));
  assert(!ui2.start_ptt(false, &err));
  ui2.set_voice_output_enabled(false);
  assert(ui2.state() == VoiceUiState::Cancelled);
  assert(!ui2.snapshot().busy);

  ui2.shutdown();
  ui.shutdown();
  std::cout << "  [PASS] 4. TTS opt-in, unavailable output, overlap guard & cancel\n";
}

void test_pressure_and_shutdown_safety() {
  ResourceManager resources(UnloadStrategy::RestartProcessLoadExec);
  FakeAudioInput in(true);
  FakeAudioOutput out(true);
  VoiceCore vc(resources, VoiceConfig{}, &in);
  FakeTranscriber stt;
  FakeTts tts;
  VoiceUiController ui(resources, vc, stt, tts, &in, &out);

  std::string err;
  assert(ui.start_ptt(false, &err));
  assert(ui.state() == VoiceUiState::Listening);

  // Critical pressure unwinds active PTT so UI never stays stuck active.
  orbit::MemorySnapshot crit;
  crit.direct_pool_total = orbit::MeasuredBytes::from_measured(12ull * 1024ull * 1024ull * 1024ull);
  crit.direct_pool_free = orbit::MeasuredBytes::from_measured(128ull * 1024ull * 1024ull);
  crit.flexible_total = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  crit.flexible_free = orbit::MeasuredBytes::from_measured(12ull * 1024ull * 1024ull);
  resources.update_memory_snapshot(crit);
  resources.run_cleanup("test_critical_pressure");
  assert(ui.state() == VoiceUiState::Cancelled);
  assert(!ui.snapshot().ptt_active);
  assert(!ui.snapshot().busy);
  assert(ui.snapshot().pressure_interrupts >= 1);

  // Blocked while Critical persists.
  assert(!ui.start_ptt(false, &err));
  ui.set_voice_output_enabled(true);
  assert(!ui.speak_text("Blocked", false, &err));

  // Recover to Normal and verify idempotent shutdown.
  orbit::MemorySnapshot norm;
  norm.direct_pool_total = orbit::MeasuredBytes::from_measured(12ull * 1024ull * 1024ull * 1024ull);
  norm.direct_pool_free = orbit::MeasuredBytes::from_measured(6ull * 1024ull * 1024ull * 1024ull);
  norm.flexible_total = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  norm.flexible_free = orbit::MeasuredBytes::from_measured(192ull * 1024ull * 1024ull);
  resources.update_memory_snapshot(norm);
  ui.reset_to_idle();
  assert(ui.start_ptt(false, &err));
  ui.shutdown();
  ui.shutdown();  // idempotent
  assert(ui.snapshot().is_shutdown);
  assert(!ui.snapshot().ptt_active);
  assert(!ui.snapshot().busy);
  assert(!ui.start_ptt(false, &err));
  std::cout << "  [PASS] 5. Resource pressure unwinding & idempotent shutdown\n";
}

void test_orbit_app_integration_and_ui_helpers() {
  namespace ui_state = orbit::ps5::ui_state;
  const fs::path tmp = fs::temp_directory_path() /
                       ("orbit_27f_" + std::to_string(
                           std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(tmp);

  orbit::ps5::OrbitApp app;
  orbit::ps5::Ps5HostCallbacks cb;
  std::string err;
  assert(app.init(tmp.string(), 18099, cb, err));

  // Honest defaults: no auto-start, no fake audio, zero STT/TTS budgets while idle.
  auto snap = app.ui_snapshot();
  assert(snap.voice.state == VoiceUiState::Idle);
  assert(!snap.voice.input_supported);
  assert(!snap.voice.output_supported);
  assert(!snap.voice.voice_output_enabled);
  assert(app.resource_snapshot().budget.voice_stt_model_bytes == 0);
  assert(app.resource_snapshot().budget.voice_tts_model_bytes == 0);

  // Starting PTT on PS5 adapter honestly reports Unsupported.
  assert(!app.start_voice_ptt(&err));
  snap = app.ui_snapshot();
  assert(snap.voice.state == VoiceUiState::Unsupported);
  auto vv = ui_state::derive_voice_status(snap);
  assert(vv.badge == "Unsupported");
  assert(vv.tone == ui_state::VoiceUiTone::warning);
  assert(!ui_state::has_voice_nested_context(snap.voice));

  // Enabling voice output never breaks manual text chat even with unavailable AudioOut/TTS.
  app.set_voice_output_enabled(true);
  snap = app.ui_snapshot();
  vv = ui_state::derive_voice_status(snap);
  assert(vv.tts_badge == "TTS: On (Output unavailable)");

  const auto reply = app.ask_sync("Manual text check after enabling TTS");
  assert(reply.ok);
  assert(reply.assistant_message.provider_id == "offline-fallback");
  assert(app.voice_snapshot().tts_skipped_unavailable >= 1);

  // CircleBackController nested context check across all 8 VoiceUiState values.
  ui_state::CircleBackController circle(350);
  for (VoiceUiState st : { VoiceUiState::Listening, VoiceUiState::Processing,
                           VoiceUiState::ReviewTranscription, VoiceUiState::Speaking }) {
    orbit::voice::VoiceUiSnapshot vs;
    vs.state = st;
    assert(ui_state::has_voice_nested_context(vs));
    ui_state::CircleContext ctx;
    ctx.primary_tab = static_cast<int>(ui_state::PrimaryTab::Chat);
    ctx.has_nested_context = ui_state::has_voice_nested_context(vs);
    assert(circle.on_circle_press(ctx, 100) == ui_state::CircleAction::BackToParent);
  }
  for (VoiceUiState st : { VoiceUiState::Idle, VoiceUiState::Cancelled,
                           VoiceUiState::Unsupported, VoiceUiState::Error }) {
    orbit::voice::VoiceUiSnapshot vs;
    vs.state = st;
    assert(!ui_state::has_voice_nested_context(vs));
    orbit::ps5::OrbitUiSnapshot mock_snap;
    mock_snap.voice = vs;
    const auto view = ui_state::derive_voice_status(mock_snap);
    assert(!view.badge.empty() && !view.detail.empty());
  }

  // Normal Chat double-Circle still navigates Home cleanly.
  circle.clear_pending();
  ui_state::CircleContext chat_idle;
  chat_idle.primary_tab = static_cast<int>(ui_state::PrimaryTab::Chat);
  assert(circle.on_circle_press(chat_idle, 1000) == ui_state::CircleAction::ArmDoublePress);
  assert(circle.on_circle_press(chat_idle, 1200) == ui_state::CircleAction::GoHome);

  app.shutdown();
  std::error_code ec;
  fs::remove_all(tmp, ec);
  std::cout << "  [PASS] 6. OrbitApp integration, manual text-chat regression & Circle UX\n";
}

}  // namespace

int main() {
  std::cout << "=== ORBIT Phase 2.7F Voice UI & Push-to-Talk Tests ===\n";
  test_unsupported_input_and_initial_state();
  test_ptt_lifecycle_cancel_and_overflow();
  test_stt_outcomes_and_review_workflow();
  test_tts_opt_in_unavailable_and_cancel();
  test_pressure_and_shutdown_safety();
  test_orbit_app_integration_and_ui_helpers();
  std::cout << "voice_ui_tests: PASS (6/6)\n";
  return 0;
}
