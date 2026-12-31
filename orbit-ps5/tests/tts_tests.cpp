// ORBIT Phase 2.7E — Host unit & integration tests for FliteTtsEngine (ITextToSpeech).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/resource_manager.hpp"
#include "core/tts_engine.hpp"
#include "platform/platform_interfaces.hpp"

namespace {

int g_failures = 0;

void check(bool cond, const char* msg, int line) {
  if (!cond) {
    std::fprintf(stderr, "[FAIL] tts_tests.cpp:%d: %s\n", line, msg);
    ++g_failures;
  }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr double kPi = 3.14159265358979323846;

std::vector<std::int16_t> make_sine_mono(std::uint32_t rate_hz,
                                         double freq_hz,
                                         std::size_t frames,
                                         double amp = 0.4) {
  std::vector<std::int16_t> out(frames, 0);
  for (std::size_t i = 0; i < frames; ++i) {
    const double t = static_cast<double>(i) / static_cast<double>(rate_hz);
    out[i] = static_cast<std::int16_t>(std::llround(std::sin(2.0 * kPi * freq_hz * t) * amp * 32767.0));
  }
  return out;
}

orbit::MemorySnapshot make_memory_snapshot(std::uint64_t direct_free_mb,
                                           std::uint64_t flex_free_mb = 256) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12000ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mb * 1024ull * 1024ull);
  snap.direct_largest_free_block = snap.direct_pool_free;
  snap.flexible_total = orbit::MeasuredBytes::from_measured(512ull * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(flex_free_mb * 1024ull * 1024ull);
  snap.source = "tts_tests";
  return snap;
}

struct FakeTtsState {
  std::atomic<int> init_calls{0};
  std::atomic<int> shutdown_calls{0};
  std::atomic<int> chunk_calls{0};
  std::atomic<bool> loaded{false};
  std::atomic<bool> fail_next_init{false};
  std::atomic<bool> fail_next_chunk{false};
  std::atomic<bool> block_in_chunk{false};
  std::atomic<bool> entered_chunk{false};
  std::atomic<bool> observed_caller_cancel{false};
  std::atomic<bool> observed_internal_cancel{false};
  std::uint32_t source_rate_hz = 16000;
  std::size_t frames_per_chunk = 800;  // 50 ms @ 16 kHz
  std::mutex mu;
  std::vector<std::string> seen_chunks;
  std::vector<float> seen_rates;
};

class FakeTtsBackend final : public orbit::voice::ITtsRuntimeBackend {
 public:
  explicit FakeTtsBackend(std::shared_ptr<FakeTtsState> state)
      : state_(std::move(state)) {}

  bool is_available() const override { return true; }
  const char* backend_id() const override { return "fake-flite-test"; }

  bool init_engine(const std::string& voice_id,
                   const orbit::voice::TtsConfig& config,
                   std::string* error_out) override {
    (void)voice_id;
    (void)config;
    ++state_->init_calls;
    if (state_->fail_next_init.exchange(false)) {
      if (error_out) *error_out = "simulated TTS init failure";
      return false;
    }
    state_->loaded.store(true);
    return true;
  }

  void shutdown_engine() override {
    ++state_->shutdown_calls;
    state_->loaded.store(false);
  }

  bool is_engine_loaded() const override { return state_->loaded.load(); }

  orbit::voice::TtsSynthChunk synthesize_chunk(
      const std::string& text_chunk,
      const std::string& voice_id,
      float speaking_rate,
      std::size_t max_frames,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) override {
    (void)voice_id;
    orbit::voice::TtsSynthChunk out;
    ++state_->chunk_calls;
    {
      std::lock_guard<std::mutex> lock(state_->mu);
      state_->seen_chunks.push_back(text_chunk);
      state_->seen_rates.push_back(speaking_rate);
    }

    state_->entered_chunk.store(true);
    if (state_->block_in_chunk.load()) {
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

    if (state_->fail_next_chunk.exchange(false)) {
      out.error = "simulated synthesis failure";
      return out;
    }

    if (state_->frames_per_chunk > max_frames) {
      out.error = "chunk exceeds max_frames";
      return out;
    }

    out.sample_rate_hz = state_->source_rate_hz;
    out.pcm16_mono = make_sine_mono(state_->source_rate_hz, 440.0, state_->frames_per_chunk, 0.35);
    out.ok = true;
    return out;
  }

 private:
  std::shared_ptr<FakeTtsState> state_;
};

class FakeAudioOutput final : public orbit::platform::IAudioOutput {
 public:
  bool supported = true;
  int fail_after_calls = -1;
  int calls = 0;
  std::uint64_t total_frames = 0;
  std::uint32_t last_rate_hz = 0;
  bool all_stereo_symmetric = true;

  bool is_supported() const override { return supported; }
  bool init(std::string& error_out) override {
    (void)error_out;
    return supported;
  }
  bool play_pcm16_stereo(const std::int16_t* samples,
                         std::size_t frame_count,
                         std::uint32_t sample_rate_hz) override {
    if (!supported || samples == nullptr || frame_count == 0) {
      return false;
    }
    ++calls;
    if (fail_after_calls >= 0 && calls > fail_after_calls) {
      return false;
    }
    for (std::size_t i = 0; i < frame_count; ++i) {
      if (samples[i * 2u] != samples[i * 2u + 1u]) {
        all_stereo_symmetric = false;
      }
    }
    total_frames += frame_count;
    last_rate_hz = sample_rate_hz;
    return true;
  }
  void shutdown() override {}
};

// ---------------------------------------------------------------------------
// Tests
// ---------------------------------------------------------------------------

void test_text_validation_and_chunking() {
  using namespace orbit::voice;

  std::string err;
  CHECK(validate_tts_text("Hello ORBIT! Ready for the boss fight?", 128, &err));
  CHECK(validate_tts_text("UTF-8 check: caf\xC3\xA9 \xE2\x9C\x93", 128, &err));

  // Rejections.
  CHECK(!validate_tts_text("", 128, &err));
  CHECK(!validate_tts_text("   \t\r\n  ", 128, &err));
  CHECK(!validate_tts_text(std::string("hi\0there", 8), 128, &err));
  CHECK(!validate_tts_text("bell\x07sound", 128, &err));
  CHECK(!validate_tts_text("del\x7F" "char", 128, &err));
  CHECK(!validate_tts_text(std::string(129, 'a'), 128, &err));
  // Invalid UTF-8: lone continuation, truncated multibyte, overlong NUL, surrogate.
  CHECK(!validate_tts_text("\x80", 128, &err));
  CHECK(!validate_tts_text("\xE2\x82", 128, &err));
  CHECK(!validate_tts_text("\xC0\xAF", 128, &err));
  CHECK(!validate_tts_text("\xED\xA0\x80", 128, &err));

  // Deterministic sentence chunking respects byte cap & UTF-8 boundaries.
  const std::string text =
      "First sentence here. Second sentence follows! Third question? "
      "A longer final clause without punctuation that keeps going past thirty two bytes.";
  const auto chunks = split_tts_sentences(text, 40);
  CHECK(chunks.size() >= 4);
  for (const auto& c : chunks) {
    CHECK(!c.empty());
    CHECK(c.size() <= 40);
    CHECK(validate_tts_text(c, 40));
  }

  // Multi-byte UTF-8 text chunking never splits inside a sequence.
  const std::string utf8_long =
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88"
      "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88";
  const auto u_chunks = split_tts_sentences(utf8_long, 10);
  CHECK(u_chunks.size() >= 4);
  for (const auto& c : u_chunks) {
    CHECK(validate_tts_text(c, 16));
  }
}

void test_unavailable_default_backend() {
  using namespace orbit::voice;

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  FliteTtsEngine tts(rm);

#ifndef ORBIT_HAVE_FLITE
  CHECK(!tts.is_available());
  CHECK(std::string(tts.engine_name()) == "flite-unavailable");
  CHECK(!tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  std::string err;
  CHECK(!tts.initialize_engine(&err));
  CHECK(!err.empty());

  SpeechSynthesisRequest req{"Hello ORBIT.", "", 48000, 1.0f};
  bool called = false;
  auto res = tts.synthesize(req, [&](const std::int16_t*, std::size_t, std::uint32_t) {
    called = true;
    return true;
  }, nullptr);
  CHECK(!res.ok);
  CHECK(!called);
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
#else
  CHECK(tts.is_available());
#endif
}

void test_lifecycle_output_format_and_bounds() {
  using namespace orbit::voice;

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeTtsState>();
  TtsConfig cfg;
  cfg.output_chunk_frames = 512;
  cfg.max_chunk_bytes = 64;
  cfg.unload_after_synthesize = true;
  FliteTtsEngine tts(rm, cfg, std::make_unique<FakeTtsBackend>(state));

  // Never initializes at construction/startup.
  CHECK(!tts.is_engine_loaded());
  CHECK(state->init_calls.load() == 0);
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  // Validation rejects bad requests BEFORE initializing backend.
  auto noop = [](const std::int16_t*, std::size_t, std::uint32_t) { return true; };
  CHECK(!tts.synthesize({"", "", 48000, 1.0f}, noop, nullptr).ok);
  CHECK(!tts.synthesize({"Hello.", "", 4000, 1.0f}, noop, nullptr).ok);
  CHECK(!tts.synthesize({"Hello.", "", 48000, 3.0f}, noop, nullptr).ok);
  CHECK(!tts.synthesize({"Hello.", "", 48000, std::numeric_limits<float>::quiet_NaN()}, noop, nullptr).ok);
  CHECK(!tts.synthesize({"Hello.", "", 48000, 1.0f}, nullptr, nullptr).ok);
  CHECK(state->init_calls.load() == 0);

  // Explicit init & unload track ResourceManager budget accurately.
  CHECK(tts.initialize_engine());
  CHECK(tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == kFlitePlannedRuntimeBytes);
  tts.unload_engine();
  CHECK(!tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  // Full synthesis: 2 sentences @ 16 kHz (800 frames each) -> resampled to 48 kHz
  // (2400 frames each = 4800 frames total), streamed through IAudioOutput adapter.
  FakeAudioOutput audio_out;
  SpeechSynthesisRequest req{"First line. Second line.", "cmu_us_kal16", 48000, 1.1f};
  auto res = tts.synthesize(req, make_audio_output_chunk_callback(audio_out), nullptr);
  CHECK(res.ok);
  CHECK(!res.cancelled);
  CHECK(res.frames_generated >= 4780 && res.frames_generated <= 4820);
  CHECK(audio_out.total_frames == res.frames_generated);
  CHECK(audio_out.last_rate_hz == 48000);
  CHECK(audio_out.all_stereo_symmetric);
  CHECK(audio_out.calls >= 10);  // 4800 / 512 = 10 bounded grains.
  CHECK(!tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
  CHECK(tts.diagnostics().buffers_wiped >= 4);

  // Unsupported IAudioOutput aborts immediately without leaking budget.
  FakeAudioOutput unsupported_out;
  unsupported_out.supported = false;
  auto r_unsup = tts.synthesize(req, make_audio_output_chunk_callback(unsupported_out), nullptr);
  CHECK(!r_unsup.ok && r_unsup.cancelled);
  CHECK(tts.diagnostics().output_callback_stopped >= 1);
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  // Mid-stream output failure stops playback cleanly.
  FakeAudioOutput fail_out;
  fail_out.fail_after_calls = 2;
  auto r_fail = tts.synthesize(req, make_audio_output_chunk_callback(fail_out), nullptr);
  CHECK(!r_fail.ok && r_fail.cancelled);
  CHECK(fail_out.calls == 3);
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  // Output frame cap enforced strictly.
  auto make_req = [](const char* text) {
    return SpeechSynthesisRequest{text, "", 48000, 1.0f};
  };
  cfg.max_total_output_frames = 1000;
  CHECK(tts.set_config(cfg));
  auto r_cap = tts.synthesize(make_req("One. Two."), noop, nullptr);
  CHECK(!r_cap.ok);
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
}

void test_cancellation_and_errors() {
  using namespace orbit::voice;

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto state = std::make_shared<FakeTtsState>();
  TtsConfig cfg;
  cfg.unload_after_synthesize = false;
  FliteTtsEngine tts(rm, cfg, std::make_unique<FakeTtsBackend>(state));
  auto noop = [](const std::int16_t*, std::size_t, std::uint32_t) { return true; };
  auto make_req = [](const char* text) {
    return SpeechSynthesisRequest{text, "", 48000, 1.0f};
  };

  // Pre-cancelled request never initializes engine.
  auto pre = std::make_shared<std::atomic<bool>>(true);
  auto r1 = tts.synthesize(make_req("Hello."), noop, pre);
  CHECK(!r1.ok && r1.cancelled);
  CHECK(state->init_calls.load() == 0);

  // Init failure clears budget cleanly.
  state->fail_next_init.store(true);
  CHECK(!tts.synthesize(make_req("Hello."), noop, nullptr).ok);
  CHECK(!tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

  // Chunk failure wipes cleanly.
  state->fail_next_chunk.store(true);
  CHECK(!tts.synthesize(make_req("Hello."), noop, nullptr).ok);
  CHECK(tts.is_engine_loaded());  // unload_after_synthesize == false.

  // Mid-synthesis caller cancellation.
  state->block_in_chunk.store(true);
  state->entered_chunk.store(false);
  auto mid = std::make_shared<std::atomic<bool>>(false);
  SpeechSynthesisResult r2;
  std::thread t([&]() { r2 = tts.synthesize(make_req("Hello world."), noop, mid); });
  while (!state->entered_chunk.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  mid->store(true);
  t.join();
  CHECK(!r2.ok && r2.cancelled);
  CHECK(state->observed_caller_cancel.load());

  // Mid-synthesis internal Critical pressure eviction (must NOT mutate caller flag).
  state->entered_chunk.store(false);
  state->observed_internal_cancel.store(false);
  auto caller_ok = std::make_shared<std::atomic<bool>>(false);
  SpeechSynthesisResult r3;
  std::thread t2([&]() { r3 = tts.synthesize(make_req("Hello world."), noop, caller_ok); });
  while (!state->entered_chunk.load()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  rm.update_memory_snapshot(make_memory_snapshot(200, 12));
  rm.run_cleanup("critical_evict_tts");
  t2.join();
  CHECK(!r3.ok && r3.cancelled);
  CHECK(state->observed_internal_cancel.load());
  CHECK(!caller_ok->load());
  CHECK(!tts.is_engine_loaded());
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
  CHECK(tts.diagnostics().pressure_evictions >= 1);
}

void test_pressure_concurrency_cycles_and_shutdown() {
  using namespace orbit::voice;

  orbit::ResourceManager rm;
  rm.update_memory_snapshot(make_memory_snapshot(4096));
  auto noop = [](const std::int16_t*, std::size_t, std::uint32_t) { return true; };
  auto make_req = [](const char* text) {
    return SpeechSynthesisRequest{text, "", 48000, 1.0f};
  };

  {
    auto state = std::make_shared<FakeTtsState>();
    TtsConfig cfg;
    cfg.unload_after_synthesize = false;
    cfg.allow_under_elevated_pressure = false;
    FliteTtsEngine tts(rm, cfg, std::make_unique<FakeTtsBackend>(state));

    CHECK(tts.initialize_engine());
    CHECK(rm.snapshot().budget.voice_tts_model_bytes == kFlitePlannedRuntimeBytes);

    // Elevated blocks & evicts when allow_under_elevated_pressure == false.
    rm.update_memory_snapshot(make_memory_snapshot(900, 256));
    rm.run_cleanup("elevated_tts");
    CHECK(!tts.is_engine_loaded());
    CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
    CHECK(!tts.initialize_engine());

    // Allowing Elevated works; Critical still blocks & evicts.
    cfg.allow_under_elevated_pressure = true;
    CHECK(tts.set_config(cfg));
    CHECK(tts.initialize_engine());
    rm.update_memory_snapshot(make_memory_snapshot(180, 10));
    rm.run_cleanup("critical_tts");
    CHECK(!tts.is_engine_loaded());
    CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
    CHECK(!tts.synthesize(make_req("Test."), noop, nullptr).ok);

    // Recover to Normal & run 8 repeated init/synth/unload cycles.
    rm.update_memory_snapshot(make_memory_snapshot(4096, 256));
    cfg.unload_after_synthesize = true;
    CHECK(tts.set_config(cfg));
    for (int i = 0; i < 8; ++i) {
      auto r = tts.synthesize(make_req("Orbit status ready."), noop, nullptr);
      CHECK(r.ok);
      CHECK(!tts.is_engine_loaded());
      CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
    }

    // Concurrent synthesize + diagnostics + unload.
    std::atomic<bool> stop{false};
    std::thread reader([&]() {
      while (!stop.load()) {
        (void)tts.diagnostics();
        (void)tts.is_engine_loaded();
      }
    });
    std::thread a([&]() {
      for (int i = 0; i < 5; ++i) (void)tts.synthesize(make_req("Alpha. Beta."), noop, nullptr);
    });
    std::thread b([&]() {
      for (int i = 0; i < 5; ++i) {
        (void)tts.synthesize(make_req("Gamma. Delta."), noop, nullptr);
        tts.unload_engine();
      }
    });
    a.join();
    b.join();
    stop.store(true);
    reader.join();
    CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);

    // Idempotent shutdown does not inflate pressure_evictions.
    const auto evicts_before = tts.diagnostics().pressure_evictions;
    tts.shutdown();
    tts.shutdown();
    CHECK(!tts.is_engine_loaded());
    CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
    CHECK(tts.diagnostics().pressure_evictions == evicts_before);
    CHECK(!tts.synthesize(make_req("After shutdown."), noop, nullptr).ok);
  }

  // Cleanup hook must be unregistered after destruction.
  rm.run_cleanup("post_destroy_tts_safety");
  CHECK(rm.snapshot().budget.voice_tts_model_bytes == 0);
}

}  // namespace

int main() {
  test_text_validation_and_chunking();
  test_unavailable_default_backend();
  test_lifecycle_output_format_and_bounds();
  test_cancellation_and_errors();
  test_pressure_concurrency_cycles_and_shutdown();

  if (g_failures == 0) {
    std::printf("[PASS] tts_tests: all 5 Phase 2.7E test groups passed\n");
    return 0;
  }
  std::fprintf(stderr, "[FAIL] tts_tests: %d assertion(s) failed\n", g_failures);
  return 1;
}
