// Isolated Phase 2.7B AudioIn/AudioOut diagnostic probe.
//
// Strictly metadata-only: NEVER writes raw PCM samples, WAV files, or recordings
// to disk. Intentionally contains NO invented libSceAudioIn stubs or guessed
// AudioIn parameter enums: the pinned SDK (mihawk-99/PS5_PayloadSDK @
// b83202be73e930050e00de0f1b4d9ec46c0391bf over ps5-payload-dev/sdk v0.42)
// ships libSceAudioOut.so (136 symbols) and does NOT ship libSceAudioIn.so or
// AudioIn headers.
//
// Decoupled from ps5-homebrew-ui headers so host C++17 unit tests and the PS5
// cross-build compile this module cleanly.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace orbit::audio_probe {

// Exact pinned SDK and UI submodule identifiers verified in Phase 2.7B.
inline constexpr const char* kPinnedSdkRepo = "mihawk-99/PS5_PayloadSDK";
inline constexpr const char* kPinnedSdkCommit = "b83202be73e930050e00de0f1b4d9ec46c0391bf";
inline constexpr const char* kPinnedSdkBaseRelease = "ps5-payload-dev/sdk v0.42";
inline constexpr const char* kPinnedSdkReleaseSha256 =
    "8cfbc7cd5811e719eb4f0c47eea668d3dc7b40bc8ab11c4a5031d40c23ec02da";
inline constexpr const char* kPinnedAudioOutSoname = "libSceAudioOut.sprx";
inline constexpr const char* kPinnedUiCommit = "bf44d80384d5b8f8f4f213cf98d748887211328d";

// Verified libSceAudioOut parameters from Phononenom/ps5-homebrew-ui
// src/platform/ps5/audio_out.{hpp,cpp} at kPinnedUiCommit.
inline constexpr std::uint32_t kOutputSampleRateHz = 48000;
inline constexpr std::size_t kOutputGrainFrames = 256;
inline constexpr int kOutputSystemUser = 0xff;
inline constexpr int kOutputPortMain = 0;
inline constexpr unsigned int kOutputFormatS16Stereo = 1;
inline constexpr int kAudioOutAlreadyInitialized = static_cast<int>(0x8026000e);

// Bounded volatile RAM cap for future AudioIn grain analysis (16 kHz * 1 s).
inline constexpr std::size_t kMaxBoundedMonoFrames = 16000;

struct PcmAnalysis {
  std::size_t frames = 0;
  std::uint32_t sample_rate_hz = 0;
  double rms_norm = 0.0;      // 0.0 .. 1.0
  double rms_dbfs = -120.0;   // floor -120.0 dBFS for exact silence
  std::int32_t peak_abs = 0;  // 0 .. 32768
  double peak_dbfs = -120.0;  // floor -120.0 dBFS for exact silence
  std::size_t clipped_samples = 0;
  bool all_zero_silent = true;
};

struct MuteObservation {
  bool transitions_seen = false;
  std::size_t active_blocks = 0;
  std::size_t silent_blocks = 0;
  std::uint32_t transition_count = 0;
};

struct AudioInProbeResult {
  bool sdk_import_present = false;
  bool initialized = false;
  bool opened = false;
  bool captured_any = false;
  bool persisted_audio = false;  // Always false (privacy invariant).
  std::string stage;             // e.g. "import_missing", "ok", "open_failed"
  std::string detail;
  std::string sdk_revision = kPinnedSdkCommit;
  std::string title_id = "PPSA94700";
  std::uint32_t sample_rate_hz = 0;
  std::size_t block_frames = 0;
  std::int32_t open_status = 0;
  std::uint32_t silent_state_initial = 0;
  std::uint32_t silent_state_final = 0;
  PcmAnalysis analysis;
  MuteObservation mute;
};

struct AudioOutProbeConfig {
  std::uint32_t sample_rate_hz = kOutputSampleRateHz;
  std::size_t grain_frames = kOutputGrainFrames;
  float tone_hz_first = 440.0f;
  float tone_hz_second = 554.37f;  // C#5, distinct repeat tone
  float amplitude_linear = 0.125f; // ~ -18 dBFS safe test level
  std::uint32_t tone_ms = 180;
  std::uint32_t gap_ms = 120;
  std::uint32_t repeat_count = 2;
  std::uint32_t fade_ms = 15;
  bool model_loaded = false;
  std::string mode_label = "standalone_direct_pcm";
};

struct AudioOutProbeResult {
  bool ok = false;
  bool initialized = false;
  bool opened = false;
  bool closed = false;
  bool drained = false;
  bool model_loaded = false;
  bool used_shared_mixer = false;
  bool persisted_audio = false;  // Always false (privacy invariant).
  std::string stage;             // "ok", "init_failed", "open_failed", "write_failed", "platform_unavailable"
  std::string detail;
  std::string mode;
  std::string sdk_revision = kPinnedSdkCommit;
  std::int32_t init_status = 0;
  std::int32_t open_handle = -1;
  std::uint32_t sample_rate_hz = kOutputSampleRateHz;
  std::size_t grain_frames = kOutputGrainFrames;
  std::uint64_t grains_written = 0;
  std::uint64_t write_errors = 0;
  std::uint64_t underrun_gaps = 0;  // grains taking > 2x nominal grain period
  std::uint64_t min_grain_us = 0;
  std::uint64_t max_grain_us = 0;
  double avg_grain_us = 0.0;
};

// Abstract sink for unit-testing AudioOut probe logic without PS5 hardware.
struct AudioOutBackend {
  std::function<std::int32_t()> init;
  std::function<std::int32_t(std::uint32_t sample_rate_hz, std::size_t grain_frames)> open;
  std::function<std::int32_t(std::int32_t handle, const std::int16_t* interleaved_stereo)> write_grain;
  std::function<std::int32_t(std::int32_t handle)> drain;
  std::function<void(std::int32_t handle)> close;
  std::function<std::uint64_t()> monotonic_us;
};

using LogFn = std::function<void(const std::string& line)>;

// Wipes transient PCM samples in volatile RAM so the compiler cannot elide it.
void secure_zero_pcm16(std::int16_t* samples, std::size_t count);

// Computes metadata-only amplitude metrics for a bounded mono PCM16 buffer.
PcmAnalysis analyze_pcm16_mono(const std::int16_t* samples,
                               std::size_t frames,
                               std::uint32_t sample_rate_hz);

// Tracks silent/active transitions across a sequence of captured blocks.
class MuteTransitionTracker {
 public:
  void observe(bool block_is_silent);
  const MuteObservation& summary() const { return obs_; }

 private:
  MuteObservation obs_;
  bool has_prev_ = false;
  bool prev_silent_ = false;
};

// Generates one bounded grain of interleaved stereo S16 linear PCM (48 kHz)
// for a single-frequency sine tone with smooth linear fade-in/fade-out edges.
void generate_stereo_tone_grain(std::int16_t* out_interleaved_stereo,
                                std::size_t grain_frames,
                                std::size_t start_frame_in_tone,
                                std::size_t total_tone_frames,
                                std::size_t fade_frames,
                                float freq_hz,
                                float amplitude_linear,
                                std::uint32_t sample_rate_hz);

// Runs the honest AudioIn audit/probe. On the pinned SDK (no libSceAudioIn.so),
// this reports import/link absence explicitly without inventing stubs or
// guessing sceAudioInOpen parameters.
AudioInProbeResult run_audio_in_probe(const std::string& orbit_version,
                                      const std::string& content_version,
                                      const std::string& title_id,
                                      const LogFn& log);

// Executes the AudioOut test-tone sequence against the supplied backend.
// Always attempts drain() and close() if open() succeeded.
AudioOutProbeResult run_audio_out_probe_with_backend(const AudioOutProbeConfig& cfg,
                                                     const AudioOutBackend& backend,
                                                     const LogFn& log);

// Runs the standalone PS5 libSceAudioOut 48 kHz stereo S16 probe on hardware
// (__PROSPERO__). Returns stage="platform_unavailable" on desktop hosts.
AudioOutProbeResult run_ps5_standalone_audio_out_probe(const AudioOutProbeConfig& cfg,
                                                       const LogFn& log);

// Formats a single-line human-readable metadata report (no raw PCM data).
std::string format_audio_in_result(const AudioInProbeResult& r);
std::string format_audio_out_result(const AudioOutProbeResult& r);

// Validates that an active probe config stays strictly within safe bounds.
AudioOutProbeConfig clamp_audio_out_config(AudioOutProbeConfig cfg);

}  // namespace orbit::audio_probe
