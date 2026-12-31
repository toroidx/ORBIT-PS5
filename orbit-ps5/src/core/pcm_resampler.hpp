// ORBIT Phase 2.7D — Portable, dependency-free C++17 mono PCM16 resampler.
//
// Builds directly on orbit::voice::VoiceResampleSpec (voice_core.hpp).
// Designed for converting supported microphone/client capture rates
// ([8000, 48000] Hz, mono signed PCM16) into the 16 kHz mono format expected
// by Whisper STT (and symmetrically supporting future TTS rate conversion).
//
// Uses a bounded Hann-windowed sinc anti-aliasing filter for downsampling
// and clean linear interpolation for upsampling — zero external libraries,
// zero unbounded allocations, volatile buffer clearing on error/helpers.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/voice_core.hpp"

namespace orbit::voice {

// Volatile best-effort clearing of transient float32 audio buffers
// (e.g., normalized [-1.0f, 1.0f] PCM fed to Whisper). Same userland
// clearing caveats apply as secure_zero_pcm16().
void secure_zero_float32(float* samples, std::size_t count);

struct ResampleLimits {
  std::uint32_t min_rate_hz = VoiceConfig::kMinSampleRateHz;   // 8000 Hz
  std::uint32_t max_rate_hz = VoiceConfig::kMaxSampleRateHz;   // 48000 Hz
  // Default cap: 30 s @ 48 kHz mono = 1,440,000 samples (~2.75 MiB PCM16).
  std::size_t max_input_frames = 48000u * 30u;
  std::size_t max_output_frames = 48000u * 30u;
};

struct ResampleResult {
  bool ok = false;
  std::uint32_t source_rate_hz = 0;
  std::uint32_t target_rate_hz = 0;
  std::size_t input_frames = 0;
  std::size_t output_frames = 0;
  std::string error;
};

// Validates a VoiceResampleSpec and input frame count against safe bounds.
bool validate_resample_spec(const VoiceResampleSpec& spec,
                            std::size_t input_frames,
                            const ResampleLimits& limits = {},
                            std::string* error_out = nullptr);

// Resamples mono signed PCM16 according to `spec` into `out_samples`.
// Always wipes `out_samples` before clearing on failure.
// When source_rate_hz == target_rate_hz, performs a validated bounded copy.
ResampleResult resample_pcm16_mono(const std::int16_t* input_samples,
                                   std::size_t input_frames,
                                   const VoiceResampleSpec& spec,
                                   std::vector<std::int16_t>& out_samples,
                                   const ResampleLimits& limits = {});

// Convenience overload consuming a bounded vector (never mutates input).
ResampleResult resample_pcm16_mono(const std::vector<std::int16_t>& input_samples,
                                   const VoiceResampleSpec& spec,
                                   std::vector<std::int16_t>& out_samples,
                                   const ResampleLimits& limits = {});

// Converts mono signed PCM16 samples into normalized float32 in [-1.0f, 1.0f]
// (Whisper's native sample format). Strictly bounded by max_frames.
bool pcm16_to_float32(const std::int16_t* input_samples,
                      std::size_t frame_count,
                      std::vector<float>& out_float32,
                      std::size_t max_frames = 16000u * 30u,
                      std::string* error_out = nullptr);

}  // namespace orbit::voice
