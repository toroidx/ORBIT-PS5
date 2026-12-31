// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/pcm_resampler.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace orbit::voice {

namespace {

constexpr double kPi = 3.14159265358979323846;
// Half-width of the Hann-windowed sinc anti-aliasing kernel for downsampling.
// Total taps = 2 * kSincHalfTaps + 1 = 17 (fast, low stack usage, good stopband).
constexpr int kSincHalfTaps = 8;

double sinc(double x) {
  if (std::fabs(x) < 1e-8) {
    return 1.0;
  }
  const double px = kPi * x;
  return std::sin(px) / px;
}

std::int16_t clamp_to_pcm16(double value) {
  const double clamped = std::clamp(value, -32768.0, 32767.0);
  return static_cast<std::int16_t>(std::lround(clamped));
}

void wipe_vector_pcm16(std::vector<std::int16_t>& v) {
  if (!v.empty()) {
    secure_zero_pcm16(v.data(), v.size());
    v.clear();
  }
}

void wipe_vector_float32(std::vector<float>& v) {
  if (!v.empty()) {
    secure_zero_float32(v.data(), v.size());
    v.clear();
  }
}

}  // namespace

void secure_zero_float32(float* samples, std::size_t count) {
  if (samples == nullptr || count == 0) {
    return;
  }
  volatile float* ptr = samples;
  for (std::size_t i = 0; i < count; ++i) {
    ptr[i] = 0.0f;
  }
  std::atomic_signal_fence(std::memory_order_seq_cst);
}

bool validate_resample_spec(const VoiceResampleSpec& spec,
                            std::size_t input_frames,
                            const ResampleLimits& limits,
                            std::string* error_out) {
  auto fail = [&](const char* msg) {
    if (error_out) {
      *error_out = msg;
    }
    return false;
  };

  if (spec.channels != 1) {
    return fail("only mono (channels == 1) PCM16 resampling is supported");
  }
  if (spec.source_rate_hz < limits.min_rate_hz || spec.source_rate_hz > limits.max_rate_hz) {
    return fail("source_rate_hz out of supported range");
  }
  if (spec.target_rate_hz < limits.min_rate_hz || spec.target_rate_hz > limits.max_rate_hz) {
    return fail("target_rate_hz out of supported range");
  }
  if (input_frames == 0) {
    return fail("input_frames is empty");
  }
  if (input_frames > limits.max_input_frames) {
    return fail("input_frames exceeds max_input_frames bound");
  }

  // Overflow-safe check of exact expected output frame count.
  const std::uint64_t src = static_cast<std::uint64_t>(spec.source_rate_hz);
  const std::uint64_t dst = static_cast<std::uint64_t>(spec.target_rate_hz);
  const std::uint64_t in_n = static_cast<std::uint64_t>(input_frames);
  const std::uint64_t max_u64 = std::numeric_limits<std::uint64_t>::max();
  if (in_n > (max_u64 - (src - 1ull)) / dst) {
    return fail("output frame count overflow");
  }
  const std::uint64_t out_frames = (in_n * dst + src - 1ull) / src;
  if (out_frames == 0 || out_frames > limits.max_output_frames) {
    return fail("estimated output frames exceed max_output_frames bound");
  }
  return true;
}

ResampleResult resample_pcm16_mono(const std::int16_t* input_samples,
                                   std::size_t input_frames,
                                   const VoiceResampleSpec& spec,
                                   std::vector<std::int16_t>& out_samples,
                                   const ResampleLimits& limits) {
  ResampleResult res;
  res.source_rate_hz = spec.source_rate_hz;
  res.target_rate_hz = spec.target_rate_hz;
  res.input_frames = input_frames;

  wipe_vector_pcm16(out_samples);

  if (input_samples == nullptr) {
    res.error = "input_samples pointer is null";
    return res;
  }

  std::string err;
  if (!validate_resample_spec(spec, input_frames, limits, &err)) {
    res.error = std::move(err);
    return res;
  }

  const std::size_t out_frames = spec.estimated_output_frames(input_frames);
  out_samples.assign(out_frames, 0);

  if (!spec.needs_resample()) {
    const std::size_t copy_n = std::min(input_frames, out_frames);
    std::copy_n(input_samples, copy_n, out_samples.begin());
    res.ok = true;
    res.output_frames = copy_n;
    return res;
  }

  const double ratio =
      static_cast<double>(spec.source_rate_hz) / static_cast<double>(spec.target_rate_hz);

  if (spec.target_rate_hz < spec.source_rate_hz) {
    // Downsampling: anti-aliased Hann-windowed sinc filter.
    // Cutoff slightly below the target Nyquist to suppress aliasing cleanly.
    const double cutoff = 0.90 * (static_cast<double>(spec.target_rate_hz) /
                                  static_cast<double>(spec.source_rate_hz));
    const double radius = static_cast<double>(kSincHalfTaps) / cutoff;

    for (std::size_t i = 0; i < out_frames; ++i) {
      const double center = static_cast<double>(i) * ratio;
      const std::ptrdiff_t start =
          static_cast<std::ptrdiff_t>(std::floor(center - radius));
      const std::ptrdiff_t end =
          static_cast<std::ptrdiff_t>(std::ceil(center + radius));

      double acc = 0.0;
      double weight_sum = 0.0;
      for (std::ptrdiff_t j = start; j <= end; ++j) {
        if (j < 0 || static_cast<std::size_t>(j) >= input_frames) {
          continue;
        }
        const double d = static_cast<double>(j) - center;
        const double u = d / radius;
        if (std::fabs(u) >= 1.0) {
          continue;
        }
        // Hann window over [-1, 1] scaled by normalized sinc kernel.
        const double win = 0.5 * (1.0 + std::cos(kPi * u));
        const double w = sinc(d * cutoff) * win;
        acc += static_cast<double>(input_samples[static_cast<std::size_t>(j)]) * w;
        weight_sum += w;
      }

      const double sample = (weight_sum > 1e-12) ? (acc / weight_sum) : 0.0;
      out_samples[i] = clamp_to_pcm16(sample);
    }
  } else {
    // Upsampling: linear interpolation between adjacent bounded samples.
    for (std::size_t i = 0; i < out_frames; ++i) {
      const double pos = static_cast<double>(i) * ratio;
      const std::size_t idx0 = std::min(
          static_cast<std::size_t>(std::floor(pos)), input_frames - 1);
      const std::size_t idx1 = std::min(idx0 + 1, input_frames - 1);
      const double frac = pos - static_cast<double>(idx0);
      const double s0 = static_cast<double>(input_samples[idx0]);
      const double s1 = static_cast<double>(input_samples[idx1]);
      out_samples[i] = clamp_to_pcm16(s0 + (s1 - s0) * frac);
    }
  }

  res.ok = true;
  res.output_frames = out_frames;
  return res;
}

ResampleResult resample_pcm16_mono(const std::vector<std::int16_t>& input_samples,
                                   const VoiceResampleSpec& spec,
                                   std::vector<std::int16_t>& out_samples,
                                   const ResampleLimits& limits) {
  return resample_pcm16_mono(input_samples.data(), input_samples.size(), spec, out_samples, limits);
}

bool pcm16_to_float32(const std::int16_t* input_samples,
                      std::size_t frame_count,
                      std::vector<float>& out_float32,
                      std::size_t max_frames,
                      std::string* error_out) {
  wipe_vector_float32(out_float32);
  if (input_samples == nullptr || frame_count == 0) {
    if (error_out) *error_out = "input PCM16 buffer is empty";
    return false;
  }
  if (frame_count > max_frames) {
    if (error_out) *error_out = "PCM16 frame count exceeds max_frames limit";
    return false;
  }
  out_float32.resize(frame_count, 0.0f);
  constexpr float kScale = 1.0f / 32768.0f;
  for (std::size_t i = 0; i < frame_count; ++i) {
    out_float32[i] = static_cast<float>(input_samples[i]) * kScale;
  }
  return true;
}

}  // namespace orbit::voice
