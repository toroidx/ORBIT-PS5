// Host unit tests for Phase 2.7B isolated audio probe (audio_probe.{hpp,cpp}).
// Verifies pinned SDK honest reporting, privacy invariants (no raw audio
// persistence), bounded PCM16 analysis, zero-wipe, mute transitions, generated
// 48 kHz tone envelopes, and AudioOut backend lifecycle/error cleanup.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_probe.hpp"
#include "orbit_ps5_adapter.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << g_passed << ". " << name << "\n";
}

void test_ps5_adapters_stay_honest() {
  orbit::ps5::Ps5AudioOutput out;
  orbit::ps5::Ps5AudioInput in;
  assert(!out.is_supported());
  assert(!in.is_supported());
  std::string err;
  assert(!out.init(err));
  assert(!in.init(err));
  assert(!in.start_capture(err));
  std::int16_t buf[16] = {};
  assert(in.read_pcm16_mono(buf, 16) == 0);
  pass("Ps5AudioOutput and Ps5AudioInput remain honestly unsupported");
}

void test_audio_in_probe_reports_import_missing() {
  std::vector<std::string> logs;
  const auto r = orbit::audio_probe::run_audio_in_probe(
      "0.2.4", "01.002.004", "PPSA94700",
      [&](const std::string& line) { logs.push_back(line); });
  assert(!r.sdk_import_present);
  assert(!r.initialized);
  assert(!r.opened);
  assert(!r.captured_any);
  assert(!r.persisted_audio);
  assert(r.stage == "import_missing");
  assert(r.sdk_revision == "b83202be73e930050e00de0f1b4d9ec46c0391bf");
  assert(r.title_id == "PPSA94700");
  assert(!logs.empty());
  bool saw_import_link = false;
  for (const auto& l : logs) {
    if (l.find("import_link_unavailable") != std::string::npos) {
      saw_import_link = true;
    }
  }
  assert(saw_import_link);
  const std::string line = orbit::audio_probe::format_audio_in_result(r);
  assert(line.find("persisted_audio=false") != std::string::npos);
  assert(line.find("sdk_import_present=false") != std::string::npos);
  pass("AudioIn probe honestly reports pinned SDK import absence");
}

void test_pcm16_analysis_silence_and_sine_and_clip() {
  std::vector<std::int16_t> silence(1024, 0);
  const auto s = orbit::audio_probe::analyze_pcm16_mono(silence.data(), silence.size(), 16000);
  assert(s.frames == 1024);
  assert(s.sample_rate_hz == 16000);
  assert(s.all_zero_silent);
  assert(s.peak_abs == 0);
  assert(s.rms_norm == 0.0);
  assert(s.rms_dbfs <= -119.9);
  assert(s.peak_dbfs <= -119.9);
  assert(s.clipped_samples == 0);

  // Full-scale ~0.5 sine wave at 48 kHz.
  std::vector<std::int16_t> sine(4800, 0);
  for (std::size_t i = 0; i < sine.size(); ++i) {
    sine[i] = static_cast<std::int16_t>(
        std::lround(16384.0 * std::sin(2.0 * 3.14159265358979323846 * 480.0 * i / 48000.0)));
  }
  const auto a = orbit::audio_probe::analyze_pcm16_mono(sine.data(), sine.size(), 48000);
  assert(!a.all_zero_silent);
  assert(a.peak_abs >= 16380 && a.peak_abs <= 16384);
  assert(std::fabs(a.rms_norm - (0.5 / std::sqrt(2.0))) < 0.01);
  assert(a.clipped_samples == 0);

  // Clipped signal detection.
  std::int16_t clipped[4] = {32767, -32768, 0, 100};
  const auto c = orbit::audio_probe::analyze_pcm16_mono(clipped, 4, 16000);
  assert(c.clipped_samples == 2);
  assert(c.peak_abs == 32768);

  // Bounding check.
  std::vector<std::int16_t> huge(orbit::audio_probe::kMaxBoundedMonoFrames + 500, 100);
  const auto b = orbit::audio_probe::analyze_pcm16_mono(huge.data(), huge.size(), 16000);
  assert(b.frames == orbit::audio_probe::kMaxBoundedMonoFrames);

  // Volatile wipe check.
  orbit::audio_probe::secure_zero_pcm16(clipped, 4);
  for (std::int16_t v : clipped) {
    assert(v == 0);
  }
  pass("PCM16 analysis handles silence, sine RMS, clipping, bounds, and zero-wipe");
}

void test_mute_transition_tracker() {
  orbit::audio_probe::MuteTransitionTracker t;
  t.observe(false);
  t.observe(false);
  t.observe(true);
  t.observe(true);
  t.observe(false);
  const auto& sum = t.summary();
  assert(sum.transitions_seen);
  assert(sum.active_blocks == 3);
  assert(sum.silent_blocks == 2);
  assert(sum.transition_count == 2);
  pass("MuteTransitionTracker counts active/silent blocks and transitions");
}

void test_stereo_tone_generator_envelope_and_symmetry() {
  constexpr std::size_t kTotal = 4800;
  constexpr std::size_t kFade = 480;
  constexpr std::size_t kGrain = 256;
  std::int16_t buf[kGrain * 2] = {};

  orbit::audio_probe::generate_stereo_tone_grain(
      buf, kGrain, 0, kTotal, kFade, 440.0f, 0.125f, 48000);
  // First sample starts at 0 (smooth fade-in, no pop).
  assert(buf[0] == 0 && buf[1] == 0);
  // Stereo L == R symmetry.
  for (std::size_t i = 0; i < kGrain; ++i) {
    assert(buf[i * 2] == buf[i * 2 + 1]);
  }
  // Mid-tone peak stays near amplitude * 32767 (~4096).
  orbit::audio_probe::generate_stereo_tone_grain(
      buf, kGrain, 2048, kTotal, kFade, 440.0f, 0.125f, 48000);
  std::int32_t peak = 0;
  for (std::size_t i = 0; i < kGrain * 2; ++i) {
    const std::int32_t a = buf[i] < 0 ? -buf[i] : buf[i];
    if (a > peak) peak = a;
  }
  assert(peak > 3500 && peak <= 4100);

  // Tail beyond total_tone_frames is exact silence.
  orbit::audio_probe::generate_stereo_tone_grain(
      buf, kGrain, kTotal + 100, kTotal, kFade, 440.0f, 0.125f, 48000);
  for (std::int16_t v : buf) {
    assert(v == 0);
  }
  pass("Generated 48 kHz stereo S16 tone has smooth fade-in, symmetry, safe level, and zero tail");
}

void test_audio_out_probe_success_and_underrun_detection() {
  std::uint64_t fake_clock = 1000;
  int writes = 0;
  bool drained = false;
  bool closed = false;
  int open_count = 0;

  orbit::audio_probe::AudioOutBackend backend;
  backend.init = []() { return orbit::audio_probe::kAudioOutAlreadyInitialized; };
  backend.open = [&](std::uint32_t rate, std::size_t grain) {
    assert(rate == 48000);
    assert(grain == 256);
    ++open_count;
    return 7;
  };
  backend.write_grain = [&](std::int32_t handle, const std::int16_t* stereo) {
    assert(handle == 7);
    assert(stereo != nullptr);
    ++writes;
    // Inject one slow grain (> 2 * 5333 us) to verify underrun gap accounting.
    fake_clock += (writes == 5) ? 20000 : 5333;
    return 0;
  };
  backend.drain = [&](std::int32_t handle) {
    assert(handle == 7);
    drained = true;
    return 0;
  };
  backend.close = [&](std::int32_t handle) {
    assert(handle == 7);
    closed = true;
  };
  backend.monotonic_us = [&]() { return fake_clock; };

  orbit::audio_probe::AudioOutProbeConfig cfg;
  cfg.tone_ms = 100;
  cfg.gap_ms = 50;
  cfg.repeat_count = 2;
  cfg.model_loaded = true;
  cfg.mode_label = "mock_direct_pcm";

  const auto r = orbit::audio_probe::run_audio_out_probe_with_backend(cfg, backend, nullptr);
  assert(r.ok);
  assert(r.stage == "ok");
  assert(r.initialized);
  assert(r.opened);
  assert(drained && r.drained);
  assert(closed && r.closed);
  assert(open_count == 1);
  assert(!r.persisted_audio);
  assert(r.model_loaded);
  assert(r.grains_written == static_cast<std::uint64_t>(writes));
  assert(r.write_errors == 0);
  assert(r.underrun_gaps == 1);
  assert(r.max_grain_us == 20000);
  assert(r.min_grain_us == 5333);
  pass("AudioOut probe accepts kAudioOutAlreadyInitialized, tracks underruns, drains, and closes");
}

void test_audio_out_probe_failure_paths_and_cleanup() {
  // init failure stops cleanly without open/close.
  bool opened = false;
  orbit::audio_probe::AudioOutBackend b1;
  b1.init = []() { return static_cast<std::int32_t>(0x80260001); };
  b1.open = [&](std::uint32_t, std::size_t) {
    opened = true;
    return 1;
  };
  b1.write_grain = [](std::int32_t, const std::int16_t*) { return 0; };
  b1.close = [](std::int32_t) {};
  const auto r1 = orbit::audio_probe::run_audio_out_probe_with_backend({}, b1, nullptr);
  assert(!r1.ok && !opened && !r1.opened && r1.stage == "init_failed");

  // open failure stops cleanly without close.
  bool closed_on_open_fail = false;
  orbit::audio_probe::AudioOutBackend b2;
  b2.init = []() { return 0; };
  b2.open = [](std::uint32_t, std::size_t) { return static_cast<std::int32_t>(-5); };
  b2.write_grain = [](std::int32_t, const std::int16_t*) { return 0; };
  b2.close = [&](std::int32_t) { closed_on_open_fail = true; };
  const auto r2 = orbit::audio_probe::run_audio_out_probe_with_backend({}, b2, nullptr);
  assert(!r2.ok && !closed_on_open_fail && r2.stage == "open_failed");

  // write failure still drains and closes open handle.
  bool drained = false;
  bool closed = false;
  orbit::audio_probe::AudioOutBackend b3;
  b3.init = []() { return 0; };
  b3.open = [](std::uint32_t, std::size_t) { return 3; };
  b3.write_grain = [](std::int32_t, const std::int16_t*) { return -1; };
  b3.drain = [&](std::int32_t) {
    drained = true;
    return 0;
  };
  b3.close = [&](std::int32_t) { closed = true; };
  const auto r3 = orbit::audio_probe::run_audio_out_probe_with_backend({}, b3, nullptr);
  assert(!r3.ok && r3.stage == "write_failed" && r3.write_errors == 1 && drained && closed);

  // Desktop host standalone call honestly reports platform_unavailable.
  const auto r4 = orbit::audio_probe::run_ps5_standalone_audio_out_probe({}, nullptr);
  assert(!r4.ok && r4.stage == "platform_unavailable" && !r4.persisted_audio);
  pass("AudioOut probe handles init/open/write errors cleanly and closes open handles");
}

}  // namespace

int main() {
  std::cout << "=== ORBIT Phase 2.7B Audio Probe Host Tests ===\n";
  test_ps5_adapters_stay_honest();
  test_audio_in_probe_reports_import_missing();
  test_pcm16_analysis_silence_and_sine_and_clip();
  test_mute_transition_tracker();
  test_stereo_tone_generator_envelope_and_symmetry();
  test_audio_out_probe_success_and_underrun_detection();
  test_audio_out_probe_failure_paths_and_cleanup();
  std::cout << "audio_probe_tests: PASS (" << g_passed << "/" << g_passed << ")\n";
  return 0;
}
