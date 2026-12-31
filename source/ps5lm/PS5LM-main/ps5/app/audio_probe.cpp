// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio_probe.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#ifdef __PROSPERO__
// Verified against mihawk-99/PS5_PayloadSDK @
// b83202be73e930050e00de0f1b4d9ec46c0391bf (sce_stubs/libSceAudioOut.c,
// ps5-payload-dev/sdk v0.42 target/lib/libSceAudioOut.so, 136 symbols) and
// Phononenom/ps5-homebrew-ui @ bf44d80384d5b8f8f4f213cf98d748887211328d
// (src/platform/ps5/audio_out.cpp).
//
// libSceAudioIn is intentionally NOT declared here because it is absent from
// the pinned SDK and its import stub/enum values are unverified on FW 14.42.
extern "C" {
int sceAudioOutInit();
int sceAudioOutOpen(int user_id,
                    int type,
                    int index,
                    int len,
                    unsigned int freq,
                    unsigned int param);
int sceAudioOutOutput(int handle, const void* samples);
int sceAudioOutClose(int handle);
}
#endif

namespace orbit::audio_probe {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kMinDbfs = -120.0;

double linear_to_dbfs(double linear_norm) {
  if (linear_norm <= 1e-6) {
    return kMinDbfs;
  }
  const double db = 20.0 * std::log10(linear_norm);
  return db < kMinDbfs ? kMinDbfs : db;
}

std::uint64_t steady_monotonic_us() {
  const auto now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

void emit_log(const LogFn& log, const std::string& line) {
  if (log) {
    log(line);
  }
}

std::string hex32(std::int32_t value) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "0x%08x", static_cast<unsigned>(value));
  return buf;
}

}  // namespace

void secure_zero_pcm16(std::int16_t* samples, std::size_t count) {
  if (samples == nullptr || count == 0) {
    return;
  }
  volatile std::int16_t* ptr = samples;
  for (std::size_t i = 0; i < count; ++i) {
    ptr[i] = 0;
  }
}

PcmAnalysis analyze_pcm16_mono(const std::int16_t* samples,
                               std::size_t frames,
                               std::uint32_t sample_rate_hz) {
  PcmAnalysis out;
  out.sample_rate_hz = sample_rate_hz;
  if (samples == nullptr || frames == 0) {
    return out;
  }
  const std::size_t bounded = std::min(frames, kMaxBoundedMonoFrames);
  out.frames = bounded;
  double sum_sq = 0.0;
  std::int32_t peak = 0;
  std::size_t clipped = 0;
  bool any_nonzero = false;

  for (std::size_t i = 0; i < bounded; ++i) {
    const std::int32_t s = static_cast<std::int32_t>(samples[i]);
    const std::int32_t a = s < 0 ? -s : s;
    if (s != 0) {
      any_nonzero = true;
    }
    if (a > peak) {
      peak = a;
    }
    if (s >= 32767 || s <= -32768) {
      ++clipped;
    }
    const double norm = static_cast<double>(s) / 32768.0;
    sum_sq += norm * norm;
  }

  out.all_zero_silent = !any_nonzero;
  out.peak_abs = peak;
  out.clipped_samples = clipped;
  out.rms_norm = std::sqrt(sum_sq / static_cast<double>(bounded));
  out.rms_dbfs = linear_to_dbfs(out.rms_norm);
  out.peak_dbfs = linear_to_dbfs(static_cast<double>(peak) / 32768.0);
  return out;
}

void MuteTransitionTracker::observe(bool block_is_silent) {
  if (block_is_silent) {
    ++obs_.silent_blocks;
  } else {
    ++obs_.active_blocks;
  }
  if (has_prev_ && prev_silent_ != block_is_silent) {
    obs_.transitions_seen = true;
    ++obs_.transition_count;
  }
  has_prev_ = true;
  prev_silent_ = block_is_silent;
}

void generate_stereo_tone_grain(std::int16_t* out_interleaved_stereo,
                                std::size_t grain_frames,
                                std::size_t start_frame_in_tone,
                                std::size_t total_tone_frames,
                                std::size_t fade_frames,
                                float freq_hz,
                                float amplitude_linear,
                                std::uint32_t sample_rate_hz) {
  if (out_interleaved_stereo == nullptr || grain_frames == 0) {
    return;
  }
  if (sample_rate_hz == 0 || total_tone_frames == 0 || freq_hz <= 0.0f ||
      amplitude_linear <= 0.0f) {
    secure_zero_pcm16(out_interleaved_stereo, grain_frames * 2);
    return;
  }
  const float amp = std::clamp(amplitude_linear, 0.0f, 0.5f);
  const std::size_t eff_fade = std::min(fade_frames, total_tone_frames / 2);
  for (std::size_t i = 0; i < grain_frames; ++i) {
    const std::size_t f = start_frame_in_tone + i;
    double sample = 0.0;
    if (f < total_tone_frames) {
      double env = 1.0;
      if (eff_fade > 0) {
        if (f < eff_fade) {
          env = static_cast<double>(f) / static_cast<double>(eff_fade);
        } else if (f + eff_fade >= total_tone_frames) {
          const std::size_t rem = total_tone_frames - 1 - f;
          env = static_cast<double>(rem) / static_cast<double>(eff_fade);
        }
      }
      const double t = static_cast<double>(f) / static_cast<double>(sample_rate_hz);
      sample = std::sin(kTwoPi * static_cast<double>(freq_hz) * t) *
               static_cast<double>(amp) * env;
    }
    const double scaled = std::clamp(sample * 32767.0, -32767.0, 32767.0);
    const auto s16 = static_cast<std::int16_t>(std::lround(scaled));
    out_interleaved_stereo[i * 2] = s16;
    out_interleaved_stereo[i * 2 + 1] = s16;
  }
}

AudioOutProbeConfig clamp_audio_out_config(AudioOutProbeConfig cfg) {
  if (cfg.sample_rate_hz != kOutputSampleRateHz) {
    cfg.sample_rate_hz = kOutputSampleRateHz;
  }
  if (cfg.grain_frames == 0 || cfg.grain_frames > 1024) {
    cfg.grain_frames = kOutputGrainFrames;
  }
  cfg.tone_hz_first = std::clamp(cfg.tone_hz_first, 100.0f, 4000.0f);
  cfg.tone_hz_second = std::clamp(cfg.tone_hz_second, 100.0f, 4000.0f);
  cfg.amplitude_linear = std::clamp(cfg.amplitude_linear, 0.01f, 0.35f);
  cfg.tone_ms = std::clamp<std::uint32_t>(cfg.tone_ms, 50, 1000);
  cfg.gap_ms = std::clamp<std::uint32_t>(cfg.gap_ms, 0, 1000);
  cfg.repeat_count = std::clamp<std::uint32_t>(cfg.repeat_count, 1, 5);
  cfg.fade_ms = std::clamp<std::uint32_t>(cfg.fade_ms, 0, 100);
  return cfg;
}

AudioInProbeResult run_audio_in_probe(const std::string& orbit_version,
                                      const std::string& content_version,
                                      const std::string& title_id,
                                      const LogFn& log) {
  AudioInProbeResult r;
  r.sdk_import_present = false;
  r.initialized = false;
  r.opened = false;
  r.captured_any = false;
  r.persisted_audio = false;
  r.stage = "import_missing";
  r.title_id = title_id;
  r.sdk_revision = kPinnedSdkCommit;
  r.detail =
      "libSceAudioIn.so, sce_stubs/libSceAudioIn.c, and AudioIn headers are "
      "absent from pinned SDK " +
      std::string(kPinnedSdkRepo) + "@" + std::string(kPinnedSdkCommit) +
      " (" + std::string(kPinnedSdkBaseRelease) +
      "); refusing to invent stubs or guess sceAudioInOpen parameters";

  emit_log(log,
           "audio-probe[in]: version=" + orbit_version +
               " contentVersion=" + content_version + " titleId=" + title_id +
               " sdk=" + std::string(kPinnedSdkRepo) + "@" +
               std::string(kPinnedSdkCommit) +
               " base=" + std::string(kPinnedSdkBaseRelease));
  emit_log(log,
           "audio-probe[in]: evidence=pinned_sdk sdk_import_present=false "
           "failure_class=import_link_unavailable stage=import_missing "
           "persisted_audio=false");
  emit_log(log,
           "audio-probe[in]: evidence=third_party_abi "
           "sceAudioIn{Init,Open,Input,GetSilentState,Close} remain unverified "
           "on FW 14.42; no stub or guessed type/index/param linked");
  return r;
}

AudioOutProbeResult run_audio_out_probe_with_backend(const AudioOutProbeConfig& raw_cfg,
                                                     const AudioOutBackend& backend,
                                                     const LogFn& log) {
  const AudioOutProbeConfig cfg = clamp_audio_out_config(raw_cfg);
  AudioOutProbeResult r;
  r.model_loaded = cfg.model_loaded;
  r.mode = cfg.mode_label;
  r.sample_rate_hz = cfg.sample_rate_hz;
  r.grain_frames = cfg.grain_frames;
  r.persisted_audio = false;

  if (!backend.init || !backend.open || !backend.write_grain || !backend.close) {
    r.stage = "platform_unavailable";
    r.detail = "AudioOut probe backend is incomplete";
    emit_log(log, "audio-probe[out]: stage=platform_unavailable detail=" + r.detail);
    return r;
  }

  const auto now_us = [&]() -> std::uint64_t {
    return backend.monotonic_us ? backend.monotonic_us() : steady_monotonic_us();
  };

  r.init_status = backend.init();
  if (r.init_status != 0 && r.init_status != kAudioOutAlreadyInitialized) {
    r.stage = "init_failed";
    r.detail = "sceAudioOutInit returned " + hex32(r.init_status);
    emit_log(log, "audio-probe[out]: stage=init_failed status=" + hex32(r.init_status));
    return r;
  }
  r.initialized = true;

  r.open_handle = backend.open(cfg.sample_rate_hz, cfg.grain_frames);
  if (r.open_handle < 0) {
    r.stage = "open_failed";
    r.detail = "sceAudioOutOpen returned " + hex32(r.open_handle);
    emit_log(log, "audio-probe[out]: stage=open_failed status=" + hex32(r.open_handle) +
                      " rate=" + std::to_string(cfg.sample_rate_hz) +
                      " grain=" + std::to_string(cfg.grain_frames));
    return r;
  }
  r.opened = true;

  emit_log(log, "audio-probe[out]: opened mode=" + r.mode +
                    " init=" + hex32(r.init_status) +
                    " handle=" + std::to_string(r.open_handle) +
                    " rate=" + std::to_string(cfg.sample_rate_hz) +
                    " grain=" + std::to_string(cfg.grain_frames) +
                    " repeats=" + std::to_string(cfg.repeat_count) +
                    " model_loaded=" + (cfg.model_loaded ? "true" : "false"));

  const std::size_t tone_frames =
      (static_cast<std::size_t>(cfg.sample_rate_hz) * cfg.tone_ms) / 1000u;
  const std::size_t gap_frames =
      (static_cast<std::size_t>(cfg.sample_rate_hz) * cfg.gap_ms) / 1000u;
  const std::size_t fade_frames =
      (static_cast<std::size_t>(cfg.sample_rate_hz) * cfg.fade_ms) / 1000u;
  const std::uint64_t nominal_grain_us =
      (static_cast<std::uint64_t>(cfg.grain_frames) * 1000000ull) /
      static_cast<std::uint64_t>(cfg.sample_rate_hz);
  const std::uint64_t underrun_threshold_us = nominal_grain_us * 2ull;

  std::vector<std::int16_t> grain(cfg.grain_frames * 2, 0);
  std::uint64_t total_us = 0;
  std::uint64_t min_us = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t max_us = 0;
  bool write_failed = false;
  std::int32_t last_err = 0;

  auto submit_grain = [&]() -> bool {
    const std::uint64_t t0 = now_us();
    const std::int32_t rc = backend.write_grain(r.open_handle, grain.data());
    const std::uint64_t dt = now_us() - t0;
    if (rc < 0) {
      ++r.write_errors;
      last_err = rc;
      return false;
    }
    ++r.grains_written;
    total_us += dt;
    if (dt < min_us) min_us = dt;
    if (dt > max_us) max_us = dt;
    if (nominal_grain_us > 0 && dt > underrun_threshold_us) {
      ++r.underrun_gaps;
    }
    return true;
  };

  for (std::uint32_t rep = 0; rep < cfg.repeat_count && !write_failed; ++rep) {
    const float freq = (rep % 2 == 0) ? cfg.tone_hz_first : cfg.tone_hz_second;
    for (std::size_t off = 0; off < tone_frames; off += cfg.grain_frames) {
      generate_stereo_tone_grain(grain.data(),
                                 cfg.grain_frames,
                                 off,
                                 tone_frames,
                                 fade_frames,
                                 freq,
                                 cfg.amplitude_linear,
                                 cfg.sample_rate_hz);
      if (!submit_grain()) {
        write_failed = true;
        break;
      }
    }
    if (!write_failed && gap_frames > 0 && rep + 1 < cfg.repeat_count) {
      secure_zero_pcm16(grain.data(), grain.size());
      for (std::size_t off = 0; off < gap_frames; off += cfg.grain_frames) {
        if (!submit_grain()) {
          write_failed = true;
          break;
        }
      }
    }
  }

  secure_zero_pcm16(grain.data(), grain.size());

  if (r.grains_written > 0) {
    r.min_grain_us = min_us;
    r.max_grain_us = max_us;
    r.avg_grain_us = static_cast<double>(total_us) / static_cast<double>(r.grains_written);
  }

  if (backend.drain) {
    r.drained = (backend.drain(r.open_handle) >= 0);
  }
  backend.close(r.open_handle);
  r.closed = true;

  if (write_failed) {
    r.stage = "write_failed";
    r.detail = "sceAudioOutOutput returned " + hex32(last_err);
    r.ok = false;
  } else {
    r.stage = "ok";
    r.detail = "generated 48 kHz stereo S16 PCM played without AJM";
    r.ok = true;
  }

  emit_log(log, format_audio_out_result(r));
  return r;
}

AudioOutProbeResult run_ps5_standalone_audio_out_probe(const AudioOutProbeConfig& cfg,
                                                       const LogFn& log) {
#ifdef __PROSPERO__
  AudioOutBackend backend;
  backend.init = []() -> std::int32_t { return sceAudioOutInit(); };
  backend.open = [](std::uint32_t sample_rate_hz, std::size_t grain_frames) -> std::int32_t {
    return sceAudioOutOpen(kOutputSystemUser,
                           kOutputPortMain,
                           0,
                           static_cast<int>(grain_frames),
                           sample_rate_hz,
                           kOutputFormatS16Stereo);
  };
  backend.write_grain = [](std::int32_t handle, const std::int16_t* stereo) -> std::int32_t {
    return sceAudioOutOutput(handle, stereo);
  };
  backend.drain = [](std::int32_t handle) -> std::int32_t {
    return sceAudioOutOutput(handle, nullptr);
  };
  backend.close = [](std::int32_t handle) { sceAudioOutClose(handle); };
  backend.monotonic_us = &steady_monotonic_us;
  return run_audio_out_probe_with_backend(cfg, backend, log);
#else
  AudioOutProbeResult r;
  r.ok = false;
  r.model_loaded = cfg.model_loaded;
  r.mode = cfg.mode_label;
  r.sample_rate_hz = cfg.sample_rate_hz;
  r.grain_frames = cfg.grain_frames;
  r.stage = "platform_unavailable";
  r.detail = "PS5 libSceAudioOut probe requires __PROSPERO__ runtime";
  emit_log(log, format_audio_out_result(r));
  return r;
#endif
}

std::string format_audio_in_result(const AudioInProbeResult& r) {
  char buf[512];
  std::snprintf(buf,
                sizeof(buf),
                "audio-probe[in] summary: stage=%s sdk_import_present=%s "
                "init=%s open=%s captured=%s persisted_audio=%s "
                "rate=%u block=%zu rms=%.4f(%.1fdBFS) peak=%d(%.1fdBFS) "
                "silent_init=0x%x silent_final=0x%x transitions=%u",
                r.stage.c_str(),
                r.sdk_import_present ? "true" : "false",
                r.initialized ? "true" : "false",
                r.opened ? "true" : "false",
                r.captured_any ? "true" : "false",
                r.persisted_audio ? "true" : "false",
                r.sample_rate_hz,
                r.block_frames,
                r.analysis.rms_norm,
                r.analysis.rms_dbfs,
                r.analysis.peak_abs,
                r.analysis.peak_dbfs,
                r.silent_state_initial,
                r.silent_state_final,
                r.mute.transition_count);
  return std::string(buf);
}

std::string format_audio_out_result(const AudioOutProbeResult& r) {
  char buf[512];
  std::snprintf(buf,
                sizeof(buf),
                "audio-probe[out] summary: ok=%s stage=%s mode=%s "
                "init=0x%08x handle=%d rate=%u grain=%zu grains=%llu "
                "errors=%llu underrun_gaps=%llu grain_us(min=%llu avg=%.0f max=%llu) "
                "drained=%s closed=%s model_loaded=%s persisted_audio=%s",
                r.ok ? "true" : "false",
                r.stage.c_str(),
                r.mode.c_str(),
                static_cast<unsigned>(r.init_status),
                r.open_handle,
                r.sample_rate_hz,
                r.grain_frames,
                static_cast<unsigned long long>(r.grains_written),
                static_cast<unsigned long long>(r.write_errors),
                static_cast<unsigned long long>(r.underrun_gaps),
                static_cast<unsigned long long>(r.min_grain_us),
                r.avg_grain_us,
                static_cast<unsigned long long>(r.max_grain_us),
                r.drained ? "true" : "false",
                r.closed ? "true" : "false",
                r.model_loaded ? "true" : "false",
                r.persisted_audio ? "true" : "false");
  return std::string(buf);
}

}  // namespace orbit::audio_probe
