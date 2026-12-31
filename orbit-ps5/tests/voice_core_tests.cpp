// ORBIT Phase 2.7C — Comprehensive host tests for the portable C++17 voice core.
//
// Uses strictly deterministic synthetic PCM16 signals. Zero real microphone
// recordings, zero audio files, zero PS5 SDK dependencies, zero STT/TTS engines.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/resource_manager.hpp"
#include "core/voice_core.hpp"

namespace {

using namespace orbit;
using namespace orbit::voice;

constexpr std::uint64_t MiB(std::uint64_t n) { return n * 1024ull * 1024ull; }
constexpr std::uint64_t GiB(std::uint64_t n) { return n * 1024ull * 1024ull * 1024ull; }
constexpr double kTwoPi = 2.0 * 3.14159265358979323846;

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

MemorySnapshot make_snapshot(std::uint64_t direct_free_bytes, std::uint64_t flex_free_bytes) {
  MemorySnapshot snap;
  snap.direct_pool_total = MeasuredBytes::from_measured(GiB(12));
  snap.direct_pool_free = MeasuredBytes::from_measured(direct_free_bytes);
  snap.flexible_total = MeasuredBytes::from_measured(MiB(256));
  snap.flexible_free = MeasuredBytes::from_measured(flex_free_bytes);
  snap.source = "synthetic_host_test";
  return snap;
}

std::vector<std::int16_t> make_sine(std::size_t frames,
                                    std::uint32_t rate_hz,
                                    double freq_hz,
                                    double amplitude_norm) {
  std::vector<std::int16_t> out(frames, 0);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(rate_hz);
    const double s = std::sin(kTwoPi * freq_hz * t) * amplitude_norm * 32767.0;
    const double c = s < -32768.0 ? -32768.0 : (s > 32767.0 ? 32767.0 : s);
    out[i] = static_cast<std::int16_t>(std::lround(c));
  }
  return out;
}

std::vector<std::int16_t> make_silence(std::size_t frames) {
  return std::vector<std::int16_t>(frames, 0);
}

std::vector<std::int16_t> make_ramp(std::size_t frames, std::int16_t start) {
  std::vector<std::int16_t> out(frames, 0);
  for (std::size_t i = 0; i < frames; ++i) {
    out[i] = static_cast<std::int16_t>(start + static_cast<std::int16_t>(i));
  }
  return out;
}

class FakeAudioInput final : public orbit::platform::IAudioInput {
 public:
  explicit FakeAudioInput(bool supported = true) : supported_(supported) {}

  bool is_supported() const override { return supported_; }
  bool init(std::string& error_out) override {
    ++init_calls;
    if (fail_init) {
      error_out = "synthetic init failure";
      return false;
    }
    initialized = true;
    return true;
  }
  bool start_capture(std::string& error_out) override {
    ++start_calls;
    if (fail_start) {
      error_out = "synthetic start failure";
      return false;
    }
    capturing = true;
    return true;
  }
  void stop_capture() override {
    ++stop_calls;
    capturing = false;
  }
  std::size_t read_pcm16_mono(std::int16_t* out_samples, std::size_t max_frames) override {
    if (!capturing.load()) {
      return 0;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (queue_.empty()) {
      return 0;
    }
    const std::size_t n = std::min(max_frames, queue_.size());
    for (std::size_t i = 0; i < n; ++i) {
      out_samples[i] = queue_[i];
    }
    queue_.erase(queue_.begin(), queue_.begin() + static_cast<std::ptrdiff_t>(n));
    return n;
  }
  void shutdown() override {
    ++shutdown_calls;
    capturing = false;
    initialized = false;
  }

  void enqueue(const std::vector<std::int16_t>& samples) {
    std::lock_guard<std::mutex> lock(mu_);
    queue_.insert(queue_.end(), samples.begin(), samples.end());
  }

  bool fail_init = false;
  bool fail_start = false;
  std::atomic<bool> initialized{false};
  std::atomic<bool> capturing{false};
  std::atomic<int> init_calls{0};
  std::atomic<int> start_calls{0};
  std::atomic<int> stop_calls{0};
  std::atomic<int> shutdown_calls{0};

 private:
  bool supported_ = true;
  std::mutex mu_;
  std::vector<std::int16_t> queue_;
};

class MockTranscriber final : public IAudioTranscriber {
 public:
  bool is_available() const override { return true; }
  const char* engine_name() const override { return "mock_stt"; }
  TranscriptionResult transcribe(const CompletedAudioUtterance& utterance,
                                 const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    TranscriptionResult r;
    r.engine_id = engine_name();
    if (cancel_flag && cancel_flag->load()) {
      r.cancelled = true;
      r.error = "cancelled";
      return r;
    }
    if (utterance.empty()) {
      r.error = "empty utterance";
      return r;
    }
    r.ok = true;
    r.text = "synthetic transcript";
    r.detected_language = "en";
    r.confidence = 0.99f;
    r.processing_ms = 1;
    return r;
  }
};

class MockTts final : public ITextToSpeech {
 public:
  bool is_available() const override { return true; }
  const char* engine_name() const override { return "mock_tts"; }
  SpeechSynthesisResult synthesize(const SpeechSynthesisRequest& request,
                                   const PcmStereoChunkCallback& on_chunk,
                                   const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    SpeechSynthesisResult r;
    r.engine_id = engine_name();
    if (cancel_flag && cancel_flag->load()) {
      r.cancelled = true;
      return r;
    }
    std::vector<std::int16_t> stereo(512, 0);
    if (on_chunk && !on_chunk(stereo.data(), 256, request.target_sample_rate_hz)) {
      r.cancelled = true;
      return r;
    }
    r.ok = true;
    r.frames_generated = 256;
    return r;
  }
};

void test_config_and_resample_spec() {
  VoiceConfig cfg;
  std::string err;
  assert(cfg.is_valid(&err));
  assert(cfg.normal_capacity_frames() == 240000);
  assert(cfg.normal_buffer_bytes() == 480000);
  assert(cfg.elevated_capacity_frames() == 80000);

  VoiceConfig bad_rate;
  bad_rate.sample_rate_hz = 4000;
  assert(!bad_rate.is_valid(&err));

  VoiceConfig bad_ch;
  bad_ch.channels = 2;
  assert(!bad_ch.is_valid(&err));

  VoiceConfig bad_vad;
  bad_vad.vad.silence_rms_threshold = 0.5f;
  bad_vad.vad.activation_rms_threshold = 0.1f;
  assert(!bad_vad.is_valid(&err));

  VoiceConfig bad_elev;
  bad_elev.max_capture_ms = 2000;
  bad_elev.elevated_max_capture_ms = 3000;
  assert(!bad_elev.is_valid(&err));

  VoiceResampleSpec spec{16000, 48000, 1};
  assert(spec.needs_resample());
  assert(spec.estimated_output_frames(320) == 960);
  VoiceResampleSpec same{16000, 16000, 1};
  assert(!same.needs_resample());

  // Invalid config leaves VoiceCore safely in Error and rejects activation.
  ResourceManager rm;
  VoiceCore bad_core(rm, bad_ch);
  assert(bad_core.state() == VoiceState::Error);
  assert(!bad_core.activate_push_to_talk(false, &err));
  assert(bad_core.diagnostics().last_error == VoiceErrorCode::InvalidConfig);
  pass("VoiceConfig validation, buffer sizing, and VoiceResampleSpec");
}

void test_ptt_lifecycle_and_handoff() {
  ResourceManager rm;
  rm.update_memory_snapshot(make_snapshot(GiB(4), MiB(180)));

  VoiceConfig cfg;
  cfg.sample_rate_hz = 16000;
  cfg.frame_size_frames = 320;
  cfg.max_capture_ms = 2000;
  cfg.elevated_max_capture_ms = 500;
  VoiceCore core(rm, cfg);

  std::vector<VoiceState> transitions;
  core.set_state_changed_callback(
      [&](VoiceState, VoiceState next, std::uint64_t) { transitions.push_back(next); });

  assert(core.state() == VoiceState::Idle);
  assert(to_core_state(VoiceState::Idle) == CoreState::Idle);
  assert(to_core_state(VoiceState::Listening) == CoreState::Listening);
  assert(to_core_state(VoiceState::Capturing) == CoreState::Listening);
  assert(to_core_state(VoiceState::Finalizing) == CoreState::Thinking);
  assert(to_core_state(VoiceState::ReadyForTranscription) == CoreState::Thinking);

  // Rejects frame submission before PTT activation.
  auto frame = make_sine(320, 16000, 440.0, 0.25);
  std::string err;
  assert(!core.submit_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(!core.release_push_to_talk(&err));

  // Explicit PTT activation -> Listening.
  assert(core.activate_push_to_talk(false, &err));
  assert(core.state() == VoiceState::Listening);
  // Double-activation rejected.
  assert(!core.activate_push_to_talk(false, &err));

  // Reject mismatched sample rate / stereo.
  assert(!core.submit_frame(frame.data(), frame.size(), 48000, 1, &err));
  assert(!core.submit_frame(frame.data(), frame.size(), 16000, 2, &err));

  // First valid frame -> Capturing.
  assert(core.submit_frame(frame.data(), frame.size(), 16000, 1, &err));
  assert(core.state() == VoiceState::Capturing);

  // Submit via VoiceAudioFrameView & move-only VoiceAudioFrame.
  VoiceAudioFrameView view{frame.data(), frame.size(), 16000, 1, 2, 20};
  assert(core.submit_frame(view, &err));

  VoiceAudioFrame owned(make_sine(320, 16000, 440.0, 0.25), 16000, 3, 40);
  assert(core.submit_frame(std::move(owned), &err));
  assert(owned.empty());  // Wiped after consume.

  // Release -> Finalizing -> ReadyForTranscription.
  assert(core.release_push_to_talk(&err));
  assert(core.state() == VoiceState::ReadyForTranscription);

  // Ring buffer wiped immediately on finalize.
  const auto diag = core.diagnostics();
  assert(diag.ring_buffered_frames == 0);
  assert(diag.has_ready_utterance);
  assert(diag.sessions_started == 1);
  assert(diag.sessions_completed == 1);
  assert(diag.frames_submitted == 3);
  assert(diag.samples_submitted == 960);

  // Handoff to mock STT boundary clears retained audio and returns to Idle.
  CompletedAudioUtterance utt;
  assert(core.take_completed_utterance(utt));
  assert(utt.frame_count() == 960);
  assert(utt.had_speech_activity);
  assert(!utt.overflow_occurred);
  assert(utt.duration_ms == 60);
  assert(core.state() == VoiceState::Idle);
  assert(!core.diagnostics().has_ready_utterance);

  // Mock STT & TTS interface smoke verification.
  MockTranscriber stt;
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  const auto tr = stt.transcribe(utt, cancel);
  assert(tr.ok && tr.text == "synthetic transcript" && tr.engine_id == "mock_stt");
  utt.wipe_and_clear();
  assert(utt.empty());

  MockTts tts;
  bool got_chunk = false;
  SpeechSynthesisRequest req;
  req.text = "Ready.";
  const auto sr = tts.synthesize(
      req,
      [&](const std::int16_t*, std::size_t frames, std::uint32_t rate) {
        got_chunk = (frames == 256 && rate == 48000);
        return true;
      },
      cancel);
  assert(sr.ok && got_chunk && sr.frames_generated == 256);

  // Exact lifecycle state sequence verified.
  assert((transitions == std::vector<VoiceState>{
                             VoiceState::Listening,
                             VoiceState::Capturing,
                             VoiceState::Finalizing,
                             VoiceState::ReadyForTranscription,
                             VoiceState::Idle,
                         }));
  pass("PTT lifecycle, frame ownership, handoff, and STT/TTS boundaries");
}

void test_ring_buffer_wraparound_overflow_and_wipe() {
  PcmRingBuffer ring(10);
  assert(ring.allocated_capacity_frames() == 10);
  assert(ring.effective_capacity_frames() == 10);
  assert(ring.memory_bytes() == 20);
  assert(ring.is_empty());

  // Fill 7, pop 5, push 6 -> wraps around physical boundary cleanly.
  const auto a = make_ramp(7, 1);
  auto r1 = ring.push(a.data(), a.size(), false);
  assert(r1.frames_written == 7 && !r1.overflowed);

  std::vector<std::int16_t> out(5, -1);
  assert(ring.pop(out.data(), 5) == 5);
  assert(out[0] == 1 && out[4] == 5);
  assert(ring.size_frames() == 2);

  const auto b = make_ramp(6, 100);
  auto r2 = ring.push(b.data(), b.size(), false);
  assert(r2.frames_written == 6 && !r2.overflowed);
  assert(ring.size_frames() == 8);

  // Peek must not consume.
  std::vector<std::int16_t> pk(4, 0);
  assert(ring.peek(pk.data(), 4) == 4);
  assert(pk[0] == 6 && pk[1] == 7 && pk[2] == 100 && pk[3] == 101);
  assert(ring.size_frames() == 8);

  // Strict overflow mode rejects excess without dropping buffered data.
  const auto c = make_ramp(5, 200);
  auto r3 = ring.push(c.data(), c.size(), false);
  assert(r3.overflowed && r3.frames_written == 2 && r3.frames_dropped == 3);
  assert(ring.is_full());
  assert(ring.overflow_count() == 1);

  // Overwrite-oldest mode keeps newest 10 samples.
  const auto d = make_ramp(4, 300);
  auto r4 = ring.push(d.data(), d.size(), true);
  assert(r4.overflowed && r4.frames_written == 4 && r4.frames_dropped == 4);
  assert(ring.size_frames() == 10);

  std::vector<std::int16_t> all(10, 0);
  assert(ring.pop(all.data(), 10) == 10);
  assert(all[6] == 300 && all[7] == 301 && all[8] == 302 && all[9] == 303);
  assert(ring.is_empty());

  // Incoming chunk larger than ring capacity in overwrite-oldest mode keeps last 10.
  const auto big = make_ramp(15, 500);
  auto r5 = ring.push(big.data(), big.size(), true);
  assert(r5.overflowed && r5.frames_written == 10 && r5.frames_dropped == 5);
  assert(ring.pop(all.data(), 10) == 10);
  assert(all[0] == 505 && all[9] == 514);

  // Effective capacity shrink drops & wipes oldest without reallocating.
  const auto e = make_ramp(8, 10);
  (void)ring.push(e.data(), e.size(), false);
  ring.set_effective_capacity(4);
  assert(ring.allocated_capacity_frames() == 10);
  assert(ring.effective_capacity_frames() == 4);
  assert(ring.size_frames() == 4);
  std::vector<std::int16_t> shrunk(4, 0);
  assert(ring.pop(shrunk.data(), 4) == 4);
  assert(shrunk[0] == 14 && shrunk[3] == 17);

  // Wipe clears entire storage and increments counter.
  const std::uint64_t wipes_before = ring.wipe_count();
  (void)ring.push(e.data(), 3, false);
  ring.clear_and_wipe();
  assert(ring.is_empty());
  assert(ring.wipe_count() == wipes_before + 1);
  pass("PcmRingBuffer wraparound, overflow modes, capacity shrink, and wipe");
}

void test_ring_buffer_producer_consumer_threads() {
  constexpr std::size_t kTotalFrames = 50000;
  PcmRingBuffer ring(4096);
  std::atomic<bool> producer_done{false};
  std::vector<std::int16_t> received;
  received.reserve(kTotalFrames);

  std::thread producer([&]() {
    std::size_t produced = 0;
    std::vector<std::int16_t> chunk(128, 0);
    while (produced < kTotalFrames) {
      const std::size_t n = std::min<std::size_t>(chunk.size(), kTotalFrames - produced);
      for (std::size_t i = 0; i < n; ++i) {
        chunk[i] = static_cast<std::int16_t>((produced + i) % 30000);
      }
      std::size_t off = 0;
      while (off < n) {
        const auto wr = ring.push(chunk.data() + off, n - off, false);
        off += wr.frames_written;
        if (wr.frames_written == 0) {
          std::this_thread::yield();
        }
      }
      produced += n;
    }
    producer_done.store(true, std::memory_order_release);
  });

  std::thread consumer([&]() {
    std::vector<std::int16_t> out(97, 0);  // Deliberately non-aligned chunk size
    while (received.size() < kTotalFrames) {
      const std::size_t n = ring.pop(out.data(), out.size());
      if (n > 0) {
        received.insert(received.end(), out.begin(), out.begin() + static_cast<std::ptrdiff_t>(n));
      } else if (!producer_done.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
    }
  });

  producer.join();
  consumer.join();

  assert(received.size() == kTotalFrames);
  for (std::size_t i = 0; i < kTotalFrames; ++i) {
    assert(received[i] == static_cast<std::int16_t>(i % 30000));
  }
  assert(ring.is_empty());
  assert(ring.total_written_frames() == kTotalFrames);
  assert(ring.total_read_frames() == kTotalFrames);
  pass("PcmRingBuffer multi-threaded producer/consumer integrity");
}

void test_vad_synthetic_signals_and_hangover() {
  VadConfig vcfg;
  vcfg.activation_rms_threshold = 0.04f;
  vcfg.silence_rms_threshold = 0.02f;
  vcfg.hangover_ms = 60;
  vcfg.min_speech_ms = 20;
  VoiceActivityDetector vad(vcfg);

  constexpr std::uint32_t kRate = 16000;
  constexpr std::size_t kFrame = 320;  // 20 ms

  // 1. Exact silence.
  const auto silence = make_silence(kFrame);
  auto m0 = vad.process_frame(silence.data(), silence.size(), kRate);
  assert(m0.all_zero_silent);
  assert(!m0.speech_active);
  assert(m0.rms_norm == 0.0f);
  assert(m0.peak_abs == 0);
  assert(m0.silence_duration_ms == 20);

  // 2. Low-amplitude noise below activation threshold.
  const auto low = make_sine(kFrame, kRate, 300.0, 0.01);
  auto m1 = vad.process_frame(low.data(), low.size(), kRate);
  assert(!m1.all_zero_silent);
  assert(!m1.speech_active);
  assert(m1.silence_duration_ms == 40);

  // 3. Normal speech-like signal activates speech.
  const auto speech = make_sine(kFrame, kRate, 260.0, 0.20);
  auto m2 = vad.process_frame(speech.data(), speech.size(), kRate);
  assert(m2.speech_active);
  assert(m2.rms_norm > 0.12f);
  assert(m2.silence_duration_ms == 0);
  assert(m2.speech_duration_ms == 20);

  // 4. Hangover holds speech_active during brief silent pause (20 + 40 = 60 ms).
  auto h1 = vad.process_frame(silence.data(), silence.size(), kRate);
  assert(h1.speech_active && h1.silence_duration_ms == 20);
  auto h2 = vad.process_frame(silence.data(), silence.size(), kRate);
  assert(h2.speech_active && h2.silence_duration_ms == 40);
  auto h3 = vad.process_frame(silence.data(), silence.size(), kRate);
  assert(!h3.speech_active && h3.silence_duration_ms == 60);

  // 5. Sudden clipped peak detected accurately.
  auto spike = make_silence(kFrame);
  spike[10] = 32767;
  spike[11] = -32768;
  auto ms = vad.process_frame(spike.data(), spike.size(), kRate);
  assert(ms.peak_abs == 32768);
  assert(ms.clipped_samples == 2);

  // 6. Alternating silence and active frames with hysteresis.
  vad.reset();
  assert(!vad.is_speech_active());
  assert(vad.silence_duration_ms() == 0);
  for (int i = 0; i < 6; ++i) {
    const auto& f = (i % 2 == 0) ? speech : silence;
    auto ma = vad.process_frame(f.data(), f.size(), kRate);
    assert(ma.speech_active);  // Hangover bridges 20 ms gaps cleanly.
  }

  // Mid-level signal between silence (0.02) and activation (0.04) stays active
  // while already active (hysteresis).
  const auto mid = make_sine(kFrame, kRate, 300.0, 0.04);  // RMS ~= 0.028
  auto hm = vad.process_frame(mid.data(), mid.size(), kRate);
  assert(hm.speech_active);
  pass("VAD silence, low-amp, speech, peaks, hysteresis, and hangover");
}

void test_overflow_cancel_reset_and_secure_wipe() {
  ResourceManager rm;
  VoiceConfig cfg;
  cfg.sample_rate_hz = 16000;
  cfg.frame_size_frames = 320;
  cfg.max_capture_ms = 100;  // 1600 frames exact cap
  cfg.elevated_max_capture_ms = 100;
  cfg.allow_overwrite_oldest = false;

  VoiceCore core(rm, cfg);
  std::string err;
  assert(core.activate_push_to_talk(false, &err));
  const auto chunk = make_sine(1000, 16000, 440.0, 0.25);
  assert(core.submit_frame(chunk.data(), chunk.size(), 16000, 1, &err));
  // Second 1000-frame chunk overflows 1600-frame strict buffer -> Error + wiped.
  assert(!core.submit_frame(chunk.data(), chunk.size(), 16000, 1, &err));
  assert(core.state() == VoiceState::Error);
  auto d = core.diagnostics();
  assert(d.last_error == VoiceErrorCode::BufferOverflow);
  assert(d.overflow_events == 1);
  assert(d.samples_dropped == 400);
  assert(d.ring_buffered_frames == 0);
  assert(d.sessions_failed == 1);

  // Reset -> Idle, start again, cancel mid-capture -> Cancelled + wiped.
  core.reset_session();
  assert(core.state() == VoiceState::Idle);
  assert(core.activate_push_to_talk(false, &err));
  assert(core.submit_frame(chunk.data(), 320, 16000, 1, &err));
  core.cancel("user_pressed_circle");
  assert(core.state() == VoiceState::Cancelled);
  d = core.diagnostics();
  assert(d.ring_buffered_frames == 0);
  assert(d.sessions_cancelled == 1);
  assert(d.last_error == VoiceErrorCode::SessionCancelled);

  // Overwrite-oldest mode allows continuous wraparound without entering Error.
  VoiceConfig wrap_cfg = cfg;
  wrap_cfg.allow_overwrite_oldest = true;
  VoiceCore wrap_core(rm, wrap_cfg);
  assert(wrap_core.activate_push_to_talk(false, &err));
  assert(wrap_core.submit_frame(chunk.data(), 1000, 16000, 1, &err));
  assert(wrap_core.submit_frame(chunk.data(), 1000, 16000, 1, &err));
  assert(wrap_core.state() == VoiceState::Capturing);
  assert(wrap_core.release_push_to_talk(&err));
  CompletedAudioUtterance utt;
  assert(wrap_core.take_completed_utterance(utt));
  assert(utt.frame_count() == 1600);
  assert(utt.overflow_occurred);

  // Direct volatile secure_zero_pcm16 test.
  std::vector<std::int16_t> secret = {1234, -5678, 9999, -32768, 32767};
  secure_zero_pcm16(secret.data(), secret.size());
  for (std::int16_t s : secret) {
    assert(s == 0);
  }
  pass("Overflow policies, cancellation, reset, and secure volatile clearing");
}

void test_resource_pressure_and_budget() {
  ResourceManager rm;
  ModelBudget budget;
  budget.voice_pcm_buffer_bytes = 480000;
  budget.voice_stt_model_bytes = 0;
  budget.voice_tts_model_bytes = 0;
  rm.set_model_budget(budget);
  const auto rm_diag = rm.diagnostics_report();
  assert(rm_diag.find("model_budget_voice_pcm_buffer:") != std::string::npos);
  assert(rm_diag.find("model_budget_voice_stt_model:") != std::string::npos);
  assert(rm_diag.find("model_budget_voice_tts_model:") != std::string::npos);

  rm.update_memory_snapshot(make_snapshot(GiB(4), MiB(180)));

  VoiceConfig cfg;
  cfg.sample_rate_hz = 16000;
  cfg.frame_size_frames = 320;
  cfg.max_capture_ms = 2000;           // 32000 frames
  cfg.elevated_max_capture_ms = 500;   // 8000 frames
  cfg.max_diagnostic_events = 32;
  cfg.elevated_max_diagnostic_events = 4;

  {
    VoiceCore core(rm, cfg);
    assert(core.diagnostics().ring_effective_capacity_frames == 32000);

    // Normal -> Elevated reduces effective buffer and diagnostic retention.
    rm.update_memory_snapshot(make_snapshot(MiB(1000), MiB(120)));
    auto d_elev = core.diagnostics();
    assert(d_elev.pressure_level == PressureLevel::Elevated);
    assert(d_elev.ring_effective_capacity_frames == 8000);
    assert(!d_elev.detailed_diagnostics_enabled);

    // Capture still works within reduced Elevated bound.
    std::string err;
    assert(core.activate_push_to_talk(false, &err));
    const auto tone = make_sine(320, 16000, 440.0, 0.25);
    assert(core.submit_frame(tone.data(), tone.size(), 16000, 1, &err));

    // Elevated -> Critical interrupts active session, wipes PCM, rejects new ones.
    rm.update_memory_snapshot(make_snapshot(MiB(300), MiB(120)));
    auto d_crit = core.diagnostics();
    assert(d_crit.pressure_level == PressureLevel::Critical);
    assert(d_crit.state == VoiceState::Error);
    assert(d_crit.last_error == VoiceErrorCode::ResourcePressureCritical);
    assert(d_crit.ring_buffered_frames == 0);
    assert(d_crit.pressure_interrupts >= 1);

    core.reset_session();
    assert(!core.activate_push_to_talk(false, &err));

    // Recover back to Normal -> accepts new sessions again cleanly.
    rm.update_memory_snapshot(make_snapshot(GiB(4), MiB(180)));
    assert(core.activate_push_to_talk(false, &err));
    assert(core.state() == VoiceState::Listening);
    core.cancel("done");
  }

  // After VoiceCore destruction, cleanup hook must be unregistered safely (no UAF).
  rm.run_cleanup("post_destroy_check");
  pass("ResourceManager pressure transitions, ModelBudget fields, and safe hook teardown");
}

void test_input_failure_adapter_worker_and_cycles() {
  ResourceManager rm;
  rm.update_memory_snapshot(make_snapshot(GiB(4), MiB(180)));

  // 1. Unsupported adapter fails honestly.
  FakeAudioInput unsupported(false);
  VoiceCore core_unsup(rm, {}, &unsupported);
  std::string err;
  assert(!core_unsup.activate_push_to_talk(true, &err));
  assert(core_unsup.state() == VoiceState::Error);
  assert(core_unsup.diagnostics().last_error == VoiceErrorCode::InputUnavailable);
  assert(unsupported.init_calls == 0);

  // 2. Init / start failure handled cleanly.
  FakeAudioInput flaky(true);
  flaky.fail_init = true;
  VoiceCore core_flaky(rm, {}, &flaky);
  assert(!core_flaky.activate_push_to_talk(true, &err));
  assert(core_flaky.diagnostics().last_error == VoiceErrorCode::InputError);
  core_flaky.reset_session();
  flaky.fail_init = false;
  flaky.fail_start = true;
  assert(!core_flaky.activate_push_to_talk(true, &err));
  assert(core_flaky.diagnostics().last_error == VoiceErrorCode::InputError);
  core_flaky.reset_session();

  // 3. Mid-session report_input_failure wipes buffer.
  assert(core_flaky.activate_push_to_talk(false, &err));
  const auto frame = make_sine(320, 16000, 440.0, 0.25);
  assert(core_flaky.submit_frame(frame.data(), frame.size(), 16000, 1, &err));
  core_flaky.report_input_failure("mic disconnected");
  assert(core_flaky.state() == VoiceState::Error);
  assert(core_flaky.diagnostics().ring_buffered_frames == 0);

  // 4. Adapter pull worker + repeated start/stop cycles + clean shutdown.
  FakeAudioInput good(true);
  VoiceConfig cfg;
  cfg.sample_rate_hz = 16000;
  cfg.frame_size_frames = 320;
  cfg.adapter_poll_sleep_ms = 1;
  VoiceCore core_ok(rm, cfg, &good);

  for (int cycle = 0; cycle < 5; ++cycle) {
    good.enqueue(make_sine(640, 16000, 440.0, 0.25));
    assert(core_ok.activate_push_to_talk(true, &err));
    bool got_samples = false;
    for (int retry = 0; retry < 100; ++retry) {
      if (core_ok.diagnostics().ring_buffered_frames >= 640) {
        got_samples = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(got_samples);
    assert(core_ok.release_push_to_talk(&err));
    CompletedAudioUtterance utt;
    assert(core_ok.take_completed_utterance(utt));
    assert(utt.frame_count() == 640);
    assert(utt.had_speech_activity);
  }

  // Idempotent shutdown.
  core_ok.shutdown();
  core_ok.shutdown();
  assert(core_ok.diagnostics().is_shutdown);
  assert(good.shutdown_calls == 1);
  assert(!core_ok.activate_push_to_talk(false, &err));

  // Verify zero raw sample leakage in diagnostics events.
  for (const auto& ev : core_ok.diagnostics().recent_events) {
    assert(ev.message.find("pcm=") == std::string::npos);
    assert(ev.message.size() < 200);
  }
  pass("Input failure paths, adapter worker thread safety, cycles, and clean shutdown");
}

}  // namespace

int main() {
  std::cout << "=== ORBIT Phase 2.7C Portable Voice Core Host Tests ===\n";
  test_config_and_resample_spec();
  test_ptt_lifecycle_and_handoff();
  test_ring_buffer_wraparound_overflow_and_wipe();
  test_ring_buffer_producer_consumer_threads();
  test_vad_synthetic_signals_and_hangover();
  test_overflow_cancel_reset_and_secure_wipe();
  test_resource_pressure_and_budget();
  test_input_failure_adapter_worker_and_cycles();
  std::cout << "voice_core_tests: PASS (" << g_passed << "/8)\n";
  return 0;
}
