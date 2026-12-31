// ORBIT Phase 2.7D — Host unit & integration tests for PCM16 resampling and
// WhisperTranscriber (IAudioTranscriber). Zero external models downloaded.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "core/pcm_resampler.hpp"
#include "core/resource_manager.hpp"
#include "core/voice_core.hpp"
#include "core/whisper_transcriber.hpp"

namespace fs = std::filesystem;

namespace {

int g_failures = 0;

void check(bool cond, const char* msg, int line) {
  if (!cond) {
    std::fprintf(stderr, "[FAIL] stt_tests.cpp:%d: %s\n", line, msg);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr double kPi = 3.14159265358979323846;

std::vector<std::int16_t> make_sine_pcm16(std::uint32_t sample_rate_hz,
                                          double freq_hz,
                                          double duration_sec,
                                          double amp = 0.5) {
  const std::size_t n = static_cast<std::size_t>(std::llround(sample_rate_hz * duration_sec));
  std::vector<std::int16_t> out(n, 0);
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(sample_rate_hz);
    const double s = std::sin(2.0 * kPi * freq_hz * t) * amp * 32767.0;
    out[i] = static_cast<std::int16_t>(std::llround(s));
  }
  return out;
}

double compute_rms(const std::vector<std::int16_t>& samples) {
  if (samples.empty()) return 0.0;
  double sum_sq = 0.0;
  for (const std::int16_t s : samples) {
    const double n = static_cast<double>(s) / 32768.0;
    sum_sq += n * n;
  }
  return std::sqrt(sum_sq / static_cast<double>(samples.size()));
}

std::size_t count_zero_crossings(const std::vector<std::int16_t>& samples) {
  std::size_t zc = 0;
  for (std::size_t i = 1; i < samples.size(); ++i) {
    if ((samples[i - 1] < 0 && samples[i] >= 0) || (samples[i - 1] >= 0 && samples[i] < 0)) {
      ++zc;
    }
  }
  return zc;
}

orbit::MemorySnapshot make_memory_snapshot(std::uint64_t direct_free_mb,
                                           std::uint64_t flex_free_mb = 256) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12000ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mb * 1024ull * 1024ull);
  snap.direct_largest_free_block = snap.direct_pool_free;
  snap.flexible_total = orbit::MeasuredBytes::from_measured(512ull * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(flex_free_mb * 1024ull * 1024ull);
  snap.source = "stt_tests";
  return snap;
}

struct TempDir {
  fs::path path;
  explicit TempDir(const char* tag) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() /
           (std::string("orbit_stt_test_") + tag + "_" + std::to_string(now));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string write_dummy_model_file(const fs::path& dir,
                                   const char* name,
                                   std::size_t bytes = 4096) {
  const fs::path p = dir / name;
  std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
  std::vector<char> payload(bytes, 'W');
  ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
  ofs.close();
  return p.string();
}

orbit::voice::CompletedAudioUtterance make_utterance(std::uint32_t sample_rate_hz,
                                                     double duration_sec,
                                                     bool had_speech = true,
                                                     std::uint16_t channels = 1) {
  orbit::voice::CompletedAudioUtterance utt;
  utt.session_id = 42;
  utt.sample_rate_hz = sample_rate_hz;
  utt.channels = channels;
  utt.duration_ms = static_cast<std::uint32_t>(std::llround(duration_sec * 1000.0));
  utt.had_speech_activity = had_speech;
  utt.pcm16_mono = make_sine_pcm16(sample_rate_hz, 440.0, duration_sec, 0.35);
  return utt;
}

// Configurable fake runtime backend for deterministic host testing.
struct FakeBackendState {
  std::atomic<int> load_calls{0};
  std::atomic<int> unload_calls{0};
  std::atomic<int> transcribe_calls{0};
  std::atomic<bool> loaded{false};
  std::atomic<bool> fail_next_load{false};
  std::atomic<bool> fail_next_transcribe{false};
  std::atomic<bool> block_in_transcribe{false};
  std::atomic<bool> entered_transcribe{false};
  std::atomic<bool> observed_internal_cancel{false};
  std::atomic<bool> observed_caller_cancel{false};
  std::atomic<std::size_t> last_sample_count{0};
  std::atomic<float> max_abs_sample{0.0f};
  std::mutex mu;
  std::string next_text = "  hello orbit companion  ";
  std::string next_lang = "en";
  float next_confidence = 0.87f;
};

class FakeWhisperBackend final : public orbit::voice::IWhisperRuntimeBackend {
 public:
  explicit FakeWhisperBackend(std::shared_ptr<FakeBackendState> state)
      : state_(std::move(state)) {}

  bool is_available() const override { return true; }
  const char* backend_id() const override { return "fake-whisper-test"; }

  bool load_model(const std::string& model_path,
                  std::uint64_t file_bytes,
                  const orbit::voice::WhisperConfig& config,
                  std::string* error_out) override {
    (void)model_path;
    (void)file_bytes;
    (void)config;
    ++state_->load_calls;
    if (state_->fail_next_load.exchange(false)) {
      if (error_out) *error_out = "simulated model load failure";
      return false;
    }
    state_->loaded.store(true);
    return true;
  }

  void unload_model() override {
    ++state_->unload_calls;
    state_->loaded.store(false);
  }

  bool is_model_loaded() const override { return state_->loaded.load(); }

  orbit::voice::WhisperRuntimeResult transcribe_float32(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const orbit::voice::WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    return transcribe_float32_cancellable(pcm16khz_mono, sample_count, config,
                                          cancel_flag, nullptr);
  }

  orbit::voice::WhisperRuntimeResult transcribe_float32_cancellable(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const orbit::voice::WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) override {
    (void)config;
    orbit::voice::WhisperRuntimeResult out;
    ++state_->transcribe_calls;
    state_->last_sample_count.store(sample_count);

    float max_abs = 0.0f;
    for (std::size_t i = 0; i < sample_count; ++i) {
      const float a = std::fabs(pcm16khz_mono[i]);
      if (a > max_abs) max_abs = a;
    }
    state_->max_abs_sample.store(max_abs);

    state_->entered_transcribe.store(true);
    if (state_->block_in_transcribe.load()) {
      for (int i = 0; i < 400; ++i) {
        if (caller_cancel_flag && caller_cancel_flag->load(std::memory_order_acquire)) {
          state_->observed_caller_cancel.store(true);
          out.cancelled = true;
          out.error = "cancelled by caller";
          return out;
        }
        if (internal_cancel_flag && internal_cancel_flag->load(std::memory_order_acquire)) {
          state_->observed_internal_cancel.store(true);
          out.cancelled = true;
          out.error = "cancelled internally";
          return out;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    }

    if ((caller_cancel_flag && caller_cancel_flag->load(std::memory_order_acquire)) ||
        (internal_cancel_flag && internal_cancel_flag->load(std::memory_order_acquire))) {
      out.cancelled = true;
      out.error = "cancelled";
      return out;
    }

    if (state_->fail_next_transcribe.exchange(false)) {
      out.error = "simulated inference failure";
      return out;
    }

    std::lock_guard<std::mutex> lock(state_->mu);
    out.ok = true;
    out.text = state_->next_text;
    out.detected_language = state_->next_lang;
    out.confidence = state_->next_confidence;
    return out;
  }

 private:
  std::shared_ptr<FakeBackendState> state_;
};

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void test_resampler_rates_and_fidelity() {
  using namespace orbit::voice;

  // 48 kHz -> 16 kHz (3:1 downsample) preserving 440 Hz tone energy & frequency.
  {
    const auto in = make_sine_pcm16(48000, 440.0, 0.5, 0.5);
    std::vector<std::int16_t> out;
    const VoiceResampleSpec spec{48000, 16000, 1};
    const auto r = resample_pcm16_mono(in, spec, out);
    CHECK(r.ok);
    CHECK(r.output_frames >= 7990 && r.output_frames <= 8010);
    CHECK(out.size() == r.output_frames);
    const double in_rms = compute_rms(in);
    const double out_rms = compute_rms(out);
    CHECK(std::fabs(out_rms - in_rms) < 0.08);
    // 440 Hz * 0.5 s = 220 cycles => ~440 zero crossings.
    const std::size_t zc = count_zero_crossings(out);
    CHECK(zc >= 430 && zc <= 450);
  }

  // Anti-aliasing check: 12 kHz tone @ 48 kHz downsampled to 16 kHz (Nyquist 8 kHz)
  // must be heavily attenuated by the Hann-windowed sinc low-pass filter.
  {
    const auto high = make_sine_pcm16(48000, 12000.0, 0.25, 0.5);
    std::vector<std::int16_t> out;
    const auto r = resample_pcm16_mono(high, VoiceResampleSpec{48000, 16000, 1}, out);
    CHECK(r.ok);
    const double in_rms = compute_rms(high);
    const double out_rms = compute_rms(out);
    CHECK(out_rms < in_rms * 0.25);
  }

  // 44.1 kHz -> 16 kHz fractional downsample.
  {
    const auto in = make_sine_pcm16(44100, 440.0, 0.5, 0.5);
    std::vector<std::int16_t> out;
    const auto r = resample_pcm16_mono(in, VoiceResampleSpec{44100, 16000, 1}, out);
    CHECK(r.ok);
    CHECK(r.output_frames >= 7990 && r.output_frames <= 8010);
    CHECK(std::fabs(compute_rms(out) - compute_rms(in)) < 0.10);
  }

  // 24 kHz -> 16 kHz downsample.
  {
    const auto in = make_sine_pcm16(24000, 440.0, 0.25, 0.5);
    std::vector<std::int16_t> out;
    const auto r = resample_pcm16_mono(in, VoiceResampleSpec{24000, 16000, 1}, out);
    CHECK(r.ok);
    CHECK(r.output_frames >= 3995 && r.output_frames <= 4005);
  }

  // 16 kHz -> 16 kHz exact passthrough.
  {
    const auto in = make_sine_pcm16(16000, 500.0, 0.1, 0.4);
    std::vector<std::int16_t> out;
    const auto r = resample_pcm16_mono(in, VoiceResampleSpec{16000, 16000, 1}, out);
    CHECK(r.ok);
    CHECK(out == in);
  }

  // 16 kHz -> 48 kHz upsample.
  {
    const auto in = make_sine_pcm16(16000, 440.0, 0.25, 0.5);
    std::vector<std::int16_t> out;
    const auto r = resample_pcm16_mono(in, VoiceResampleSpec{16000, 48000, 1}, out);
    CHECK(r.ok);
    CHECK(r.output_frames >= 11990 && r.output_frames <= 12010);
    CHECK(std::fabs(compute_rms(out) - compute_rms(in)) < 0.08);
  }

  // pcm16_to_float32 range & volatile secure_zero_float32.
  {
    const std::vector<std::int16_t> extremes = {-32768, -16384, 0, 16384, 32767};
    std::vector<float> f32;
    std::string err;
    CHECK(pcm16_to_float32(extremes.data(), extremes.size(), f32, 16, &err));
    CHECK(f32.size() == 5);
    CHECK(f32[0] >= -1.0f && f32[0] <= -0.999f);
    CHECK(f32[2] == 0.0f);
    CHECK(f32[4] > 0.999f && f32[4] <= 1.0f);

    secure_zero_float32(f32.data(), f32.size());
    for (float v : f32) {
      CHECK(v == 0.0f);
    }
  }
}

void test_resampler_validation_and_bounds() {
  using namespace orbit::voice;

  std::vector<std::int16_t> out = {123, 456};
  const auto in = make_sine_pcm16(16000, 440.0, 0.1, 0.3);

  // Non-mono rejected & output wiped.
  auto r = resample_pcm16_mono(in, VoiceResampleSpec{16000, 16000, 2}, out);
  CHECK(!r.ok);
  CHECK(out.empty());

  // Out-of-range rates rejected.
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{4000, 16000, 1}, out).ok);
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{96000, 16000, 1}, out).ok);
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{16000, 7999, 1}, out).ok);
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{16000, 48001, 1}, out).ok);

  // Empty & null rejected.
  CHECK(!resample_pcm16_mono(nullptr, 100, VoiceResampleSpec{16000, 16000, 1}, out).ok);
  CHECK(!resample_pcm16_mono(std::vector<std::int16_t>{}, VoiceResampleSpec{16000, 16000, 1}, out).ok);

  // Oversized input/output caps rejected.
  ResampleLimits tight;
  tight.max_input_frames = 100;
  tight.max_output_frames = 100;
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{16000, 16000, 1}, out, tight).ok);

  ResampleLimits tight_out;
  tight_out.max_input_frames = 10000;
  tight_out.max_output_frames = 100;
  CHECK(!resample_pcm16_mono(in, VoiceResampleSpec{16000, 48000, 1}, out, tight_out).ok);

  // pcm16_to_float32 rejects overflow cap.
  std::vector<float> f32;
  CHECK(!pcm16_to_float32(in.data(), in.size(), f32, 10));
  CHECK(f32.empty());
}

void test_unavailable_default_backend() {
  using namespace orbit::voice;

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));

  WhisperConfig cfg;
  WhisperTranscriber stt(rm, cfg);  // Default backend (no ORBIT_HAVE_WHISPER_CPP in host build).

#ifndef ORBIT_HAVE_WHISPER_CPP
  CHECK(!stt.is_available());
  CHECK(std::string(stt.engine_name()) == "whisper.cpp-unavailable");
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

  std::string err;
  CHECK(!stt.load_model(&err));
  CHECK(!err.empty());

  const auto utt = make_utterance(16000, 0.5, true);
  const auto res = stt.transcribe(utt, nullptr);
  CHECK(!res.ok);
  CHECK(res.text.empty());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
#else
  CHECK(stt.is_available());
#endif
}

void test_model_path_validation_and_lazy_lifecycle() {
  using namespace orbit::voice;

  TempDir tmp("lifecycle");
  const std::string model_path = write_dummy_model_file(tmp.path, kDefaultWhisperModelFile, 8192);
  const std::string empty_path = write_dummy_model_file(tmp.path, "empty.bin", 0);
  const fs::path symlink_path = tmp.path / "link.bin";
  fs::create_symlink(model_path, symlink_path);

  std::uint64_t fbytes = 0;
  std::string err;
  CHECK(!WhisperTranscriber::validate_model_path("", 1024 * 1024, fbytes, &err));
  CHECK(!WhisperTranscriber::validate_model_path((tmp.path / "missing.bin").string(), 1024 * 1024, fbytes, &err));
  CHECK(!WhisperTranscriber::validate_model_path(tmp.path.string(), 1024 * 1024, fbytes, &err));
  CHECK(!WhisperTranscriber::validate_model_path(empty_path, 1024 * 1024, fbytes, &err));
  CHECK(!WhisperTranscriber::validate_model_path(symlink_path.string(), 1024 * 1024, fbytes, &err));
  CHECK(!WhisperTranscriber::validate_model_path(model_path, 4096, fbytes, &err));
  CHECK(WhisperTranscriber::validate_model_path(model_path, 1024 * 1024, fbytes, &err));
  CHECK(fbytes == 8192);

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeBackendState>();
  WhisperConfig cfg;
  cfg.model_path = model_path;
  cfg.unload_after_transcribe = true;

  WhisperTranscriber stt(rm, cfg, std::make_unique<FakeWhisperBackend>(state));
  // Never loads at construction/startup.
  CHECK(!stt.is_model_loaded());
  CHECK(state->load_calls.load() == 0);
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

  // Explicit load updates budget; explicit unload zeroes it.
  CHECK(stt.load_model(&err));
  CHECK(stt.is_model_loaded());
  CHECK(state->load_calls.load() == 1);
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == kTinyEnQ5_1PlannedRuntimeBytes);
  CHECK(stt.model_info().file_bytes == 8192);
  stt.unload_model();
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

  // Lazy load on transcribe() with auto-unload when unload_after_transcribe == true.
  const auto utt48 = make_utterance(48000, 0.5, true);
  const auto tr = stt.transcribe(utt48, nullptr);
  CHECK(tr.ok);
  CHECK(tr.text == "hello orbit companion");
  CHECK(tr.detected_language == "en");
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
  // 0.5 s @ 48 kHz resampled to ~8000 samples @ 16 kHz.
  CHECK(state->last_sample_count.load() >= 7990 && state->last_sample_count.load() <= 8010);
  CHECK(state->max_abs_sample.load() <= 1.0f && state->max_abs_sample.load() > 0.2f);
  CHECK(stt.diagnostics().buffers_wiped >= 2);

  // Keeping model loaded between calls, then changing model_path triggers unload.
  cfg.unload_after_transcribe = false;
  CHECK(stt.set_config(cfg, &err));
  CHECK(stt.transcribe(make_utterance(16000, 0.5, true), nullptr).ok);
  CHECK(stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == kTinyEnQ5_1PlannedRuntimeBytes);
  const std::string model2 = write_dummy_model_file(tmp.path, "other.bin", 4096);
  cfg.model_path = model2;
  CHECK(stt.set_config(cfg, &err));
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
}

void test_utterance_validation_and_errors() {
  using namespace orbit::voice;

  TempDir tmp("errors");
  const std::string model_path = write_dummy_model_file(tmp.path, "m.bin", 4096);

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeBackendState>();
  WhisperConfig cfg;
  cfg.model_path = model_path;
  cfg.min_utterance_ms = 100;
  cfg.max_utterance_ms = 2000;
  WhisperTranscriber stt(rm, cfg, std::make_unique<FakeWhisperBackend>(state));

  // Empty, stereo, bad rate, no-speech, too-short, too-long must reject BEFORE loading model.
  CompletedAudioUtterance empty;
  CHECK(!stt.transcribe(empty, nullptr).ok);
  CHECK(!stt.transcribe(make_utterance(16000, 0.5, true, 2), nullptr).ok);
  CHECK(!stt.transcribe(make_utterance(4000, 0.5, true), nullptr).ok);
  CHECK(!stt.transcribe(make_utterance(16000, 0.5, false), nullptr).ok);
  CHECK(!stt.transcribe(make_utterance(16000, 0.05, true), nullptr).ok);
  CHECK(!stt.transcribe(make_utterance(16000, 3.0, true), nullptr).ok);
  CHECK(state->load_calls.load() == 0);
  CHECK(state->transcribe_calls.load() == 0);
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

  // Simulated model load failure.
  state->fail_next_load.store(true);
  auto r_load_fail = stt.transcribe(make_utterance(16000, 0.5, true), nullptr);
  CHECK(!r_load_fail.ok);
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

  // Simulated inference failure unloads & wipes buffers cleanly.
  state->fail_next_transcribe.store(true);
  auto r_inf_fail = stt.transcribe(make_utterance(16000, 0.5, true), nullptr);
  CHECK(!r_inf_fail.ok);
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
}

void test_cancellation_pre_and_mid_inference() {
  using namespace orbit::voice;

  TempDir tmp("cancel");
  const std::string model_path = write_dummy_model_file(tmp.path, "m.bin", 4096);

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeBackendState>();
  WhisperConfig cfg;
  cfg.model_path = model_path;
  cfg.unload_after_transcribe = false;
  WhisperTranscriber stt(rm, cfg, std::make_unique<FakeWhisperBackend>(state));

  // Pre-cancelled call never loads or invokes backend.
  auto pre = std::make_shared<std::atomic<bool>>(true);
  auto r1 = stt.transcribe(make_utterance(16000, 0.5, true), pre);
  CHECK(!r1.ok && r1.cancelled);
  CHECK(state->load_calls.load() == 0);

  // Mid-inference caller cancellation.
  state->block_in_transcribe.store(true);
  state->entered_transcribe.store(false);
  auto mid = std::make_shared<std::atomic<bool>>(false);
  TranscriptionResult r2;
  std::thread t([&]() { r2 = stt.transcribe(make_utterance(16000, 0.5, true), mid); });
  while (!state->entered_transcribe.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  mid->store(true);
  t.join();
  CHECK(!r2.ok && r2.cancelled);
  CHECK(state->observed_caller_cancel.load());
  CHECK(stt.is_model_loaded());  // unload_after_transcribe == false, no pressure eviction.

  // Mid-inference internal eviction via ResourceManager Critical pressure.
  state->entered_transcribe.store(false);
  state->observed_internal_cancel.store(false);
  auto caller_ok = std::make_shared<std::atomic<bool>>(false);
  TranscriptionResult r3;
  std::thread t2([&]() { r3 = stt.transcribe(make_utterance(16000, 0.5, true), caller_ok); });
  while (!state->entered_transcribe.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  rm.update_memory_snapshot(make_memory_snapshot(256, 16));
  rm.run_cleanup("critical_evict_test");
  t2.join();
  CHECK(!r3.ok && r3.cancelled);
  CHECK(state->observed_internal_cancel.load());
  CHECK(!caller_ok->load());  // Must NEVER mutate caller's cancel flag.
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
  CHECK(stt.diagnostics().pressure_evictions >= 1);
}

void test_pressure_rejection_eviction_and_recovery() {
  using namespace orbit::voice;

  TempDir tmp("pressure");
  const std::string model_path = write_dummy_model_file(tmp.path, "m.bin", 4096);

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeBackendState>();
  WhisperConfig cfg;
  cfg.model_path = model_path;
  cfg.unload_after_transcribe = false;
  cfg.allow_under_elevated_pressure = false;
  WhisperTranscriber stt(rm, cfg, std::make_unique<FakeWhisperBackend>(state));

  // Load cleanly under Normal.
  CHECK(stt.load_model());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == kTinyEnQ5_1PlannedRuntimeBytes);

  // Elevated pressure triggers eviction when allow_under_elevated_pressure == false.
  rm.update_memory_snapshot(make_memory_snapshot(900, 256));
  CHECK(rm.pressure_level() == orbit::PressureLevel::Elevated);
  rm.run_cleanup("elevated_test");
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
  CHECK(!stt.load_model());

  // Allowing Elevated permits load, while Critical still blocks & evicts.
  cfg.allow_under_elevated_pressure = true;
  CHECK(stt.set_config(cfg));
  CHECK(stt.load_model());
  CHECK(stt.is_model_loaded());

  rm.update_memory_snapshot(make_memory_snapshot(200, 12));
  CHECK(rm.pressure_level() == orbit::PressureLevel::Critical);
  rm.run_cleanup("critical_test");
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
  CHECK(!stt.load_model());
  CHECK(!stt.transcribe(make_utterance(16000, 0.5, true), nullptr).ok);

  // Recover to Normal.
  rm.update_memory_snapshot(make_memory_snapshot(4096, 256));
  CHECK(rm.pressure_level() == orbit::PressureLevel::Normal);
  CHECK(stt.transcribe(make_utterance(16000, 0.5, true), nullptr).ok);
  CHECK(stt.is_model_loaded());

  // Shutdown unloads cleanly and does NOT increment pressure_evictions.
  const std::uint64_t evicts_before = stt.diagnostics().pressure_evictions;
  stt.shutdown();
  stt.shutdown();  // Idempotent.
  CHECK(!stt.is_model_loaded());
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
  CHECK(stt.diagnostics().pressure_evictions == evicts_before);
}

void test_cycles_concurrency_and_voice_core_e2e() {
  using namespace orbit::voice;

  TempDir tmp("e2e");
  const std::string model_path = write_dummy_model_file(tmp.path, "m.bin", 4096);

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));

  // Scope block verifies clean destructor & cleanup-hook unregistration.
  {
    auto state = std::make_shared<FakeBackendState>();
    WhisperConfig cfg;
    cfg.model_path = model_path;
    cfg.unload_after_transcribe = true;
    WhisperTranscriber stt(rm, cfg, std::make_unique<FakeWhisperBackend>(state));

    // 8 repeated load -> transcribe -> unload cycles.
    for (int i = 0; i < 8; ++i) {
      const auto r = stt.transcribe(make_utterance(48000, 0.25, true), nullptr);
      CHECK(r.ok);
      CHECK(!stt.is_model_loaded());
      CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
    }
    CHECK(stt.diagnostics().load_successes == 8);
    CHECK(stt.diagnostics().unloads == 8);

    // Concurrent calls across threads (transcribe + diagnostics + unload).
    std::atomic<bool> stop{false};
    std::thread reader([&]() {
      while (!stop.load()) {
        (void)stt.diagnostics();
        (void)stt.model_info();
        (void)stt.is_model_loaded();
      }
    });
    std::thread worker_a([&]() {
      for (int i = 0; i < 5; ++i) {
        (void)stt.transcribe(make_utterance(16000, 0.2, true), nullptr);
      }
    });
    std::thread worker_b([&]() {
      for (int i = 0; i < 5; ++i) {
        (void)stt.transcribe(make_utterance(44100, 0.2, true), nullptr);
        stt.unload_model();
      }
    });
    worker_a.join();
    worker_b.join();
    stop.store(true);
    reader.join();
    CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);

    // End-to-end VoiceCore -> CompletedAudioUtterance -> WhisperTranscriber.
    VoiceConfig vcfg;
    vcfg.sample_rate_hz = 48000;
    vcfg.frame_size_frames = 960;  // 20 ms @ 48 kHz
    VoiceCore vc(rm, vcfg);
    CHECK(vc.activate_push_to_talk(false));
    const auto speech = make_sine_pcm16(48000, 440.0, 0.24, 0.4);
    for (std::size_t off = 0; off + 960 <= speech.size(); off += 960) {
      CHECK(vc.submit_frame(speech.data() + off, 960, 48000, 1));
    }
    CHECK(vc.release_push_to_talk());
    CompletedAudioUtterance captured;
    CHECK(vc.take_completed_utterance(captured));
    CHECK(captured.sample_rate_hz == 48000);
    CHECK(captured.had_speech_activity);

    const auto r_e2e = stt.transcribe(captured, nullptr);
    CHECK(r_e2e.ok);
    CHECK(r_e2e.text == "hello orbit companion");
    captured.wipe_and_clear();
    CHECK(captured.empty());

    // Privacy check: diagnostics contain zero raw audio dumps.
    const auto d = stt.diagnostics();
    CHECK(d.last_error.empty());
    CHECK(d.buffers_wiped > 0);
    CHECK(d.last_resampled_frames >= 3700 && d.last_resampled_frames <= 3900);
  }

  // After WhisperTranscriber destruction, cleanup hook must be unregistered safely.
  rm.run_cleanup("post_destroy_safety");
  CHECK(rm.snapshot().budget.voice_stt_model_bytes == 0);
}

}  // namespace

int main() {
  test_resampler_rates_and_fidelity();
  test_resampler_validation_and_bounds();
  test_unavailable_default_backend();
  test_model_path_validation_and_lazy_lifecycle();
  test_utterance_validation_and_errors();
  test_cancellation_pre_and_mid_inference();
  test_pressure_rejection_eviction_and_recovery();
  test_cycles_concurrency_and_voice_core_e2e();

  if (g_failures == 0) {
    std::printf("[PASS] stt_tests: all 8 Phase 2.7D test groups passed\n");
    return 0;
  }
  std::fprintf(stderr, "[FAIL] stt_tests: %d assertion(s) failed\n", g_failures);
  return 1;
}
