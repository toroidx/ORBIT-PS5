// ORBIT Phase 2.7E — Lightweight Offline Text-to-Speech (TTS) implementation.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/tts_engine.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <utility>

#ifdef ORBIT_HAVE_FLITE
extern "C" {
#include "flite.h"
cst_voice* register_cmu_us_kal16(const char* voxdir);
void unregister_cmu_us_kal16(cst_voice* vox);
#ifdef ORBIT_HAVE_FLITE_SLT
cst_voice* register_cmu_us_slt(const char* voxdir);
void unregister_cmu_us_slt(cst_voice* vox);
#endif
}
#endif

namespace orbit::voice {

namespace {

struct Pcm16WipeGuard {
  std::vector<std::int16_t>& buf;
  std::uint64_t& wipe_counter;
  ~Pcm16WipeGuard() {
    if (!buf.empty()) {
      secure_zero_pcm16(buf.data(), buf.size());
      buf.clear();
      ++wipe_counter;
    }
  }
};

bool is_cancelled(const std::shared_ptr<std::atomic<bool>>& flag) {
  return flag && flag->load(std::memory_order_acquire);
}

bool is_any_cancelled(const std::shared_ptr<std::atomic<bool>>& a,
                      const std::shared_ptr<std::atomic<bool>>& b) {
  return is_cancelled(a) || is_cancelled(b);
}

bool is_valid_utf8_strict(const std::string& s) {
  std::size_t i = 0;
  const std::size_t n = s.size();
  while (i < n) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 < 0x80u) {
      ++i;
      continue;
    }
    if ((c0 & 0xE0u) == 0xC0u) {
      if (i + 1 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      if ((c1 & 0xC0u) != 0x80u) return false;
      const std::uint32_t cp = ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
      if (cp < 0x80u) return false;  // Overlong.
      i += 2;
      continue;
    }
    if ((c0 & 0xF0u) == 0xE0u) {
      if (i + 2 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
      const std::uint32_t cp = ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
      if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
      i += 3;
      continue;
    }
    if ((c0 & 0xF8u) == 0xF0u) {
      if (i + 3 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
        return false;
      }
      const std::uint32_t cp =
          ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
      if (cp < 0x10000u || cp > 0x10FFFFu) return false;
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

std::string trim_ascii_whitespace(const std::string& s) {
  std::size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  std::size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(start, end - start);
}

std::size_t utf8_prev_boundary(const std::string& s, std::size_t pos) {
  while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
    --pos;
  }
  return pos;
}

bool is_sentence_terminator(char c) {
  return c == '.' || c == '!' || c == '?' || c == '\n' || c == ';';
}

#ifdef ORBIT_HAVE_FLITE

class FliteRuntimeBackend final : public ITtsRuntimeBackend {
 public:
  FliteRuntimeBackend() = default;
  ~FliteRuntimeBackend() override { shutdown_engine(); }

  bool is_available() const override { return true; }
  const char* backend_id() const override { return "cmu-flite-v2.2"; }

  bool init_engine(const std::string& voice_id,
                   const TtsConfig& config,
                   std::string* error_out) override {
    (void)config;
    shutdown_engine();

    if (!flite_initialized_) {
      if (flite_init() != 0) {
        if (error_out) *error_out = "flite_init failed";
        return false;
      }
      flite_initialized_ = true;
    }

    const std::string selected = voice_id.empty() ? std::string(kDefaultFliteVoice) : voice_id;
    if (selected == "cmu_us_kal16") {
      voice_ = register_cmu_us_kal16(nullptr);
      voice_name_ = "cmu_us_kal16";
#ifdef ORBIT_HAVE_FLITE_SLT
    } else if (selected == "cmu_us_slt") {
      voice_ = register_cmu_us_slt(nullptr);
      voice_name_ = "cmu_us_slt";
#endif
    } else {
      if (error_out) *error_out = "unsupported Flite voice id: " + selected;
      return false;
    }

    if (voice_ == nullptr) {
      voice_name_.clear();
      if (error_out) *error_out = "failed to register Flite voice: " + selected;
      return false;
    }
    return true;
  }

  void shutdown_engine() override {
    if (voice_ != nullptr) {
      if (voice_name_ == "cmu_us_kal16") {
        unregister_cmu_us_kal16(voice_);
#ifdef ORBIT_HAVE_FLITE_SLT
      } else if (voice_name_ == "cmu_us_slt") {
        unregister_cmu_us_slt(voice_);
#endif
      }
      voice_ = nullptr;
      voice_name_.clear();
    }
  }

  bool is_engine_loaded() const override { return voice_ != nullptr; }

  TtsSynthChunk synthesize_chunk(
      const std::string& text_chunk,
      const std::string& voice_id,
      float speaking_rate,
      std::size_t max_frames,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) override {
    (void)voice_id;
    TtsSynthChunk out;
    if (voice_ == nullptr) {
      out.error = "Flite voice not initialized";
      return out;
    }
    if (is_any_cancelled(caller_cancel_flag, internal_cancel_flag)) {
      out.cancelled = true;
      out.error = "cancelled before Flite synthesis";
      return out;
    }

    const float clamped_rate = std::clamp(speaking_rate, 0.5f, 2.0f);
    flite_feat_set_float(voice_->features, "duration_stretch", 1.0f / clamped_rate);

    cst_wave* wave = flite_text_to_wave(text_chunk.c_str(), voice_);
    if (wave == nullptr) {
      out.error = "flite_text_to_wave returned null";
      return out;
    }

    const int n_samples = cst_wave_num_samples(wave);
    const int rate_hz = cst_wave_sample_rate(wave);
    if (wave->samples != nullptr && n_samples > 0) {
      if (is_any_cancelled(caller_cancel_flag, internal_cancel_flag)) {
        out.cancelled = true;
        out.error = "cancelled during Flite synthesis";
      } else if (rate_hz < static_cast<int>(VoiceConfig::kMinSampleRateHz) ||
                 rate_hz > static_cast<int>(VoiceConfig::kMaxSampleRateHz)) {
        out.error = "Flite returned unsupported sample rate";
      } else if (static_cast<std::size_t>(n_samples) > max_frames) {
        out.error = "Flite chunk exceeded max_sentence_frames bound";
      } else {
        out.sample_rate_hz = static_cast<std::uint32_t>(rate_hz);
        out.pcm16_mono.assign(wave->samples, wave->samples + n_samples);
        out.ok = true;
      }
      // Wipe Flite's transient waveform buffer before releasing it.
      secure_zero_pcm16(wave->samples, static_cast<std::size_t>(n_samples));
    } else {
      out.error = "Flite returned empty waveform";
    }

    delete_wave(wave);
    return out;
  }

 private:
  bool flite_initialized_ = false;
  cst_voice* voice_ = nullptr;
  std::string voice_name_;
};

#endif  // ORBIT_HAVE_FLITE

}  // namespace

// ---------------------------------------------------------------------------
// Config, Chunk RAII, Validation & Helpers
// ---------------------------------------------------------------------------

TtsSynthChunk::~TtsSynthChunk() {
  wipe_and_clear();
}

TtsSynthChunk::TtsSynthChunk(TtsSynthChunk&& other) noexcept
    : ok(other.ok),
      cancelled(other.cancelled),
      sample_rate_hz(other.sample_rate_hz),
      pcm16_mono(std::move(other.pcm16_mono)),
      error(std::move(other.error)) {
  other.ok = false;
  other.cancelled = false;
  other.sample_rate_hz = kFliteDefaultSampleRateHz;
}

TtsSynthChunk& TtsSynthChunk::operator=(TtsSynthChunk&& other) noexcept {
  if (this != &other) {
    wipe_and_clear();
    ok = other.ok;
    cancelled = other.cancelled;
    sample_rate_hz = other.sample_rate_hz;
    pcm16_mono = std::move(other.pcm16_mono);
    error = std::move(other.error);
    other.ok = false;
    other.cancelled = false;
    other.sample_rate_hz = kFliteDefaultSampleRateHz;
  }
  return *this;
}

void TtsSynthChunk::wipe_and_clear() {
  if (!pcm16_mono.empty()) {
    secure_zero_pcm16(pcm16_mono.data(), pcm16_mono.size());
    pcm16_mono.clear();
  }
}

bool TtsConfig::is_valid(std::string* error_out) const {
  if (default_voice_id.size() > 64 || default_voice_id.find('\0') != std::string::npos) {
    if (error_out) *error_out = "default_voice_id invalid";
    return false;
  }
  if (default_target_sample_rate_hz < VoiceConfig::kMinSampleRateHz ||
      default_target_sample_rate_hz > VoiceConfig::kMaxSampleRateHz) {
    if (error_out) *error_out = "default_target_sample_rate_hz out of range [8000, 48000]";
    return false;
  }
  if (max_text_bytes == 0 || max_text_bytes > kHardMaxTextBytes) {
    if (error_out) *error_out = "max_text_bytes must be within [1, 8192]";
    return false;
  }
  if (max_chunk_bytes < kMinChunkBytes || max_chunk_bytes > max_text_bytes) {
    if (error_out) *error_out = "max_chunk_bytes must be within [32, max_text_bytes]";
    return false;
  }
  if (output_chunk_frames < 64 || output_chunk_frames > kMaxOutputChunkFrames) {
    if (error_out) *error_out = "output_chunk_frames must be within [64, 8192]";
    return false;
  }
  if (max_total_output_frames == 0 || max_total_output_frames > kHardMaxTotalOutputFrames) {
    if (error_out) *error_out = "max_total_output_frames invalid";
    return false;
  }
  if (max_sentence_frames == 0 || max_sentence_frames > 48000u * 30u) {
    if (error_out) *error_out = "max_sentence_frames invalid";
    return false;
  }
  if (!std::isfinite(min_speaking_rate) || !std::isfinite(max_speaking_rate) ||
      min_speaking_rate <= 0.0f || max_speaking_rate < min_speaking_rate ||
      max_speaking_rate > 4.0f) {
    if (error_out) *error_out = "speaking_rate bounds invalid";
    return false;
  }
  return true;
}

bool validate_tts_text(const std::string& text,
                       std::size_t max_bytes,
                       std::string* error_out) {
  if (text.empty()) {
    if (error_out) *error_out = "TTS text is empty";
    return false;
  }
  if (text.size() > max_bytes) {
    if (error_out) *error_out = "TTS text exceeds maximum byte limit";
    return false;
  }
  if (text.find('\0') != std::string::npos) {
    if (error_out) *error_out = "TTS text contains embedded NUL byte";
    return false;
  }
  bool has_non_ws = false;
  for (const unsigned char ch : text) {
    if (ch < 0x20u && ch != '\t' && ch != '\n' && ch != '\r') {
      if (error_out) *error_out = "TTS text contains disallowed control character";
      return false;
    }
    if (ch == 0x7Fu) {
      if (error_out) *error_out = "TTS text contains DEL control character";
      return false;
    }
    if (!std::isspace(ch)) {
      has_non_ws = true;
    }
  }
  if (!has_non_ws) {
    if (error_out) *error_out = "TTS text is whitespace-only";
    return false;
  }
  if (!is_valid_utf8_strict(text)) {
    if (error_out) *error_out = "TTS text contains invalid UTF-8";
    return false;
  }
  return true;
}

std::vector<std::string> split_tts_sentences(const std::string& text,
                                             std::size_t max_chunk_bytes) {
  std::vector<std::string> chunks;
  if (text.empty() || max_chunk_bytes == 0) {
    return chunks;
  }

  std::size_t start = 0;
  const std::size_t n = text.size();
  while (start < n) {
    while (start < n && std::isspace(static_cast<unsigned char>(text[start]))) {
      ++start;
    }
    if (start >= n) {
      break;
    }

    const std::size_t hard_end = std::min(n, start + max_chunk_bytes);
    std::size_t split_at = 0;

    // Prefer sentence terminator inside [start, hard_end].
    for (std::size_t i = start; i < hard_end; ++i) {
      if (is_sentence_terminator(text[i])) {
        split_at = i + 1;
        break;
      }
    }

    if (split_at == 0) {
      if (hard_end == n) {
        split_at = n;
      } else {
        // Fallback: split at last whitespace <= hard_end, else UTF-8 codepoint boundary.
        std::size_t ws = 0;
        for (std::size_t i = hard_end; i > start; --i) {
          if (std::isspace(static_cast<unsigned char>(text[i - 1]))) {
            ws = i;
            break;
          }
        }
        if (ws > start) {
          split_at = ws;
        } else {
          split_at = utf8_prev_boundary(text, hard_end);
          if (split_at <= start) {
            // Single codepoint larger than max_chunk_bytes: advance one full codepoint.
            split_at = std::min(n, start + 1);
            while (split_at < n &&
                   (static_cast<unsigned char>(text[split_at]) & 0xC0u) == 0x80u) {
              ++split_at;
            }
          }
        }
      }
    }

    std::string part = trim_ascii_whitespace(text.substr(start, split_at - start));
    if (!part.empty()) {
      chunks.push_back(std::move(part));
    }
    start = split_at;
  }

  return chunks;
}

PcmStereoChunkCallback make_audio_output_chunk_callback(
    orbit::platform::IAudioOutput& output) {
  return [&output](const std::int16_t* interleaved_stereo,
                   std::size_t frame_count,
                   std::uint32_t sample_rate_hz) -> bool {
    if (!output.is_supported() || interleaved_stereo == nullptr || frame_count == 0) {
      return false;
    }
    return output.play_pcm16_stereo(interleaved_stereo, frame_count, sample_rate_hz);
  };
}

// ---------------------------------------------------------------------------
// Unavailable Fallback Backend
// ---------------------------------------------------------------------------

bool UnavailableTtsRuntimeBackend::init_engine(const std::string& voice_id,
                                               const TtsConfig& config,
                                               std::string* error_out) {
  (void)voice_id;
  (void)config;
  if (error_out) {
    *error_out = "CMU Flite TTS backend is not linked into this build";
  }
  return false;
}

TtsSynthChunk UnavailableTtsRuntimeBackend::synthesize_chunk(
    const std::string& text_chunk,
    const std::string& voice_id,
    float speaking_rate,
    std::size_t max_frames,
    const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
    const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) {
  (void)text_chunk;
  (void)voice_id;
  (void)speaking_rate;
  (void)max_frames;
  TtsSynthChunk out;
  if (is_any_cancelled(caller_cancel_flag, internal_cancel_flag)) {
    out.cancelled = true;
    out.error = "cancelled";
    return out;
  }
  out.error = "CMU Flite TTS backend is not linked into this build";
  return out;
}

std::unique_ptr<ITtsRuntimeBackend> make_default_tts_backend() {
#ifdef ORBIT_HAVE_FLITE
  return std::make_unique<FliteRuntimeBackend>();
#else
  return std::make_unique<UnavailableTtsRuntimeBackend>();
#endif
}

// ---------------------------------------------------------------------------
// FliteTtsEngine
// ---------------------------------------------------------------------------

FliteTtsEngine::FliteTtsEngine(ResourceManager& resources,
                               TtsConfig config,
                               std::unique_ptr<ITtsRuntimeBackend> backend)
    : resources_(resources),
      backend_(backend ? std::move(backend) : make_default_tts_backend()),
      config_(std::move(config)) {
  std::string err;
  if (!config_.is_valid(&err)) {
    diagnostics_.last_error = err;
  }
  diagnostics_.backend_id = backend_->backend_id();
  diagnostics_.backend_available = backend_->is_available();
  diagnostics_.active_voice_id = config_.default_voice_id;
  diagnostics_.last_pressure = resources_.pressure_level();

  // Never initialize engine or allocate speech buffers at construction / startup.
  resources_.set_voice_tts_budget_bytes(0);

  std::weak_ptr<std::atomic<bool>> alive_weak = alive_;
  resources_.register_cleanup_callback(
      kCleanupHookName,
      [this, alive_weak](PressureLevel level, const std::string& reason) -> std::uint64_t {
        const auto alive = alive_weak.lock();
        if (!alive || !alive->load(std::memory_order_acquire)) {
          return 0;
        }
        return this->on_pressure_level(level, reason);
      });
}

FliteTtsEngine::~FliteTtsEngine() {
  shutdown();
}

bool FliteTtsEngine::is_available() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !is_shutdown_ && backend_ && backend_->is_available();
}

const char* FliteTtsEngine::engine_name() const {
  return backend_ ? backend_->backend_id() : "flite-unavailable";
}

bool FliteTtsEngine::is_pressure_blocked_locked(PressureLevel level,
                                                const TtsConfig& cfg,
                                                std::string* reason_out) const {
  if (level == PressureLevel::Critical) {
    if (reason_out) *reason_out = "blocked by critical memory pressure";
    return true;
  }
  if (level == PressureLevel::Elevated && !cfg.allow_under_elevated_pressure) {
    if (reason_out) *reason_out = "blocked by elevated memory pressure";
    return true;
  }
  return false;
}

bool FliteTtsEngine::wait_for_idle_slot_locked(std::unique_lock<std::mutex>& lock) {
  op_cv_.wait(lock, [this]() { return !op_in_flight_; });
  return !is_shutdown_;
}

void FliteTtsEngine::finish_op_and_notify_locked() {
  op_in_flight_ = false;
  active_cancel_flag_.reset();
  op_cv_.notify_all();
}

void FliteTtsEngine::set_budget_unlocked(std::uint64_t bytes) {
  resources_.set_voice_tts_budget_bytes(bytes);
}

bool FliteTtsEngine::initialize_engine(std::string* error_out) {
  const PressureLevel live_pressure = resources_.pressure_level();

  TtsConfig cfg_copy;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    diagnostics_.last_pressure = live_pressure;
    if (is_shutdown_) {
      if (error_out) *error_out = "TTS engine is shut down";
      diagnostics_.last_error = "TTS engine is shut down";
      return false;
    }
    if (!wait_for_idle_slot_locked(lock)) {
      if (error_out) *error_out = "TTS engine is shut down";
      return false;
    }
    if (engine_loaded_ && backend_->is_engine_loaded()) {
      return true;
    }
    cfg_copy = config_;
    std::string cfg_err;
    if (!cfg_copy.is_valid(&cfg_err)) {
      diagnostics_.last_error = cfg_err;
      if (error_out) *error_out = cfg_err;
      return false;
    }
    if (!backend_->is_available()) {
      const std::string msg = "CMU Flite TTS backend is not linked into this build";
      diagnostics_.last_error = msg;
      if (error_out) *error_out = msg;
      return false;
    }
    std::string p_err;
    if (is_pressure_blocked_locked(live_pressure, cfg_copy, &p_err)) {
      ++diagnostics_.pressure_rejections;
      diagnostics_.last_error = p_err;
      if (error_out) *error_out = p_err;
      return false;
    }
    op_in_flight_ = true;
    evict_requested_ = false;
    ++diagnostics_.init_attempts;
  }

  std::string err;
  set_budget_unlocked(cfg_copy.budgeted_runtime_bytes);
  bool ok = backend_->init_engine(cfg_copy.default_voice_id, cfg_copy, &err);
  if (!ok) {
    backend_->shutdown_engine();
    set_budget_unlocked(0);
  }

  bool evicted = false;
  if (ok) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (evict_requested_ || is_shutdown_) {
      evicted = true;
    }
  }
  if (evicted) {
    backend_->shutdown_engine();
    set_budget_unlocked(0);
    ok = false;
    err = "TTS engine init evicted by memory pressure or shutdown";
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ok) {
      engine_loaded_ = true;
      diagnostics_.engine_loaded = true;
      diagnostics_.active_voice_id = cfg_copy.default_voice_id;
      diagnostics_.budgeted_runtime_bytes = cfg_copy.budgeted_runtime_bytes;
      diagnostics_.last_error.clear();
      ++diagnostics_.init_successes;
    } else {
      engine_loaded_ = false;
      diagnostics_.engine_loaded = false;
      diagnostics_.budgeted_runtime_bytes = 0;
      diagnostics_.last_error = err;
      ++diagnostics_.init_failures;
      if (evicted) {
        ++diagnostics_.unloads;
        ++diagnostics_.pressure_evictions;
      }
    }
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }

  if (!ok && error_out) {
    *error_out = err;
  }
  return ok;
}

void FliteTtsEngine::unload_engine() {
  bool should_unload = false;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (op_in_flight_ && active_cancel_flag_) {
      active_cancel_flag_->store(true, std::memory_order_release);
    }
    evict_requested_ = true;
    op_cv_.wait(lock, [this]() { return !op_in_flight_; });
    if (engine_loaded_ || (backend_ && backend_->is_engine_loaded())) {
      op_in_flight_ = true;
      should_unload = true;
    } else {
      evict_requested_ = false;
    }
  }

  if (!should_unload) {
    set_budget_unlocked(0);
    return;
  }

  backend_->shutdown_engine();
  set_budget_unlocked(0);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    engine_loaded_ = false;
    diagnostics_.engine_loaded = false;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }
}

bool FliteTtsEngine::is_engine_loaded() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return engine_loaded_;
}

bool FliteTtsEngine::set_config(const TtsConfig& config, std::string* error_out) {
  if (!config.is_valid(error_out)) {
    return false;
  }
  bool need_unload = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "TTS engine is shut down";
      return false;
    }
    if (op_in_flight_) {
      if (error_out) *error_out = "cannot update TTS config while synthesis is in flight";
      return false;
    }
    need_unload = engine_loaded_ && config.default_voice_id != config_.default_voice_id;
    config_ = config;
    diagnostics_.active_voice_id = config_.default_voice_id;
  }
  if (need_unload) {
    unload_engine();
  }
  return true;
}

TtsConfig FliteTtsEngine::config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

std::uint64_t FliteTtsEngine::on_pressure_level(PressureLevel level,
                                                const std::string& reason) {
  (void)reason;
  bool unload_now = false;
  std::uint64_t estimated_freed = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    diagnostics_.last_pressure = level;
    const bool must_evict =
        level == PressureLevel::Critical ||
        (level == PressureLevel::Elevated && !config_.allow_under_elevated_pressure);
    if (!must_evict) {
      return 0;
    }
    if (op_in_flight_) {
      evict_requested_ = true;
      if (active_cancel_flag_) {
        active_cancel_flag_->store(true, std::memory_order_release);
      }
      return 0;
    }
    if (engine_loaded_ || (backend_ && backend_->is_engine_loaded())) {
      op_in_flight_ = true;
      unload_now = true;
      estimated_freed = diagnostics_.budgeted_runtime_bytes;
    }
  }
  if (!unload_now) {
    return 0;
  }
  backend_->shutdown_engine();
  set_budget_unlocked(0);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    engine_loaded_ = false;
    diagnostics_.engine_loaded = false;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    ++diagnostics_.pressure_evictions;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }
  return estimated_freed;
}

void FliteTtsEngine::shutdown() {
  bool should_unload = false;
  bool already_shutdown = false;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    already_shutdown = is_shutdown_;
    is_shutdown_ = true;
    evict_requested_ = true;
    diagnostics_.is_shutdown = true;
    if (op_in_flight_ && active_cancel_flag_) {
      active_cancel_flag_->store(true, std::memory_order_release);
    }
    op_cv_.wait(lock, [this]() { return !op_in_flight_; });
    if (engine_loaded_ || (backend_ && backend_->is_engine_loaded())) {
      op_in_flight_ = true;
      should_unload = true;
    }
  }

  if (!already_shutdown) {
    alive_->store(false, std::memory_order_release);
    resources_.unregister_cleanup_callback(kCleanupHookName);
  }

  if (should_unload) {
    backend_->shutdown_engine();
    set_budget_unlocked(0);
    std::lock_guard<std::mutex> lock(mutex_);
    engine_loaded_ = false;
    diagnostics_.engine_loaded = false;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  } else {
    set_budget_unlocked(0);
  }
}

TtsDiagnostics FliteTtsEngine::diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diagnostics_;
}

SpeechSynthesisResult FliteTtsEngine::synthesize(
    const SpeechSynthesisRequest& request,
    const PcmStereoChunkCallback& on_chunk,
    const std::shared_ptr<std::atomic<bool>>& cancel_flag) {
  const PressureLevel live_pressure = resources_.pressure_level();
  auto local_cancel = std::make_shared<std::atomic<bool>>(is_cancelled(cancel_flag));

  SpeechSynthesisResult result;
  result.engine_id = engine_name();

  TtsConfig cfg_copy;
  std::string voice_id;
  bool loaded_before_call = false;
  bool need_init = false;

  {
    std::unique_lock<std::mutex> lock(mutex_);
    diagnostics_.last_pressure = live_pressure;
    ++diagnostics_.synth_attempts;

    if (is_shutdown_) {
      result.error = "TTS engine is shut down";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_failures;
      return result;
    }
    if (!wait_for_idle_slot_locked(lock)) {
      result.error = "TTS engine is shut down";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_failures;
      return result;
    }

    cfg_copy = config_;
    std::string cfg_err;
    if (!cfg_copy.is_valid(&cfg_err)) {
      result.error = cfg_err;
      diagnostics_.last_error = cfg_err;
      ++diagnostics_.synth_validation_rejected;
      return result;
    }

    if (is_cancelled(cancel_flag)) {
      result.cancelled = true;
      result.error = "synthesis cancelled before start";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_cancelled;
      return result;
    }

    if (!on_chunk) {
      result.error = "TTS output callback is null";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_validation_rejected;
      return result;
    }

    if (!backend_ || !backend_->is_available()) {
      result.error = "CMU Flite TTS backend is not linked into this build";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_failures;
      return result;
    }

    std::string p_err;
    if (is_pressure_blocked_locked(live_pressure, cfg_copy, &p_err)) {
      result.error = p_err;
      diagnostics_.last_error = p_err;
      ++diagnostics_.pressure_rejections;
      ++diagnostics_.synth_failures;
      return result;
    }

    // Validate request text, target rate, and speaking rate BEFORE engine init.
    std::string val_err;
    if (!validate_tts_text(request.text, cfg_copy.max_text_bytes, &val_err)) {
      result.error = val_err;
      diagnostics_.last_error = val_err;
      ++diagnostics_.synth_validation_rejected;
      return result;
    }
    if (request.target_sample_rate_hz < VoiceConfig::kMinSampleRateHz ||
        request.target_sample_rate_hz > VoiceConfig::kMaxSampleRateHz) {
      result.error = "target_sample_rate_hz out of supported range [8000, 48000]";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_validation_rejected;
      return result;
    }
    if (!std::isfinite(request.speaking_rate) ||
        request.speaking_rate < cfg_copy.min_speaking_rate ||
        request.speaking_rate > cfg_copy.max_speaking_rate) {
      result.error = "speaking_rate out of allowed range";
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_validation_rejected;
      return result;
    }

    voice_id = request.voice_id.empty() ? cfg_copy.default_voice_id : request.voice_id;
    op_in_flight_ = true;
    evict_requested_ = false;
    active_cancel_flag_ = local_cancel;
    loaded_before_call = engine_loaded_ && backend_->is_engine_loaded();
    need_init = !loaded_before_call;
  }

  std::uint64_t local_wipes = 0;
  std::uint64_t local_chunks = 0;
  std::uint64_t local_frames = 0;
  std::uint32_t last_src_rate = 0;
  bool init_attempted = false;
  bool init_succeeded = false;
  bool loaded_now = loaded_before_call;
  bool unloaded_at_end = false;
  bool callback_stopped = false;
  bool pressure_evicted = false;

  // Bounded reusable stereo grain buffer wiped deterministically on exit.
  std::vector<std::int16_t> stereo_buf(cfg_copy.output_chunk_frames * 2u, 0);
  {
    Pcm16WipeGuard stereo_guard{stereo_buf, local_wipes};

    bool ok = true;
    if (need_init) {
      init_attempted = true;
      std::string init_err;
      set_budget_unlocked(cfg_copy.budgeted_runtime_bytes);
      if (!backend_->init_engine(voice_id, cfg_copy, &init_err)) {
        backend_->shutdown_engine();
        set_budget_unlocked(0);
        result.error = init_err.empty() ? "failed to initialize TTS engine" : init_err;
        ok = false;
      } else {
        init_succeeded = true;
        loaded_now = true;
      }
    }

    if (ok) {
      const auto sentences = split_tts_sentences(request.text, cfg_copy.max_chunk_bytes);
      if (sentences.empty()) {
        result.error = "no speakable chunks after text segmentation";
        ok = false;
      }

      std::vector<std::int16_t> resampled_mono;
      Pcm16WipeGuard resampled_guard{resampled_mono, local_wipes};

      for (const std::string& sentence : sentences) {
        if (!ok) {
          break;
        }
        if (is_any_cancelled(cancel_flag, local_cancel)) {
          result.cancelled = true;
          result.error = "synthesis cancelled";
          ok = false;
          break;
        }
        const PressureLevel mid_pressure = resources_.pressure_level();
        if (mid_pressure == PressureLevel::Critical ||
            (mid_pressure == PressureLevel::Elevated && !cfg_copy.allow_under_elevated_pressure)) {
          pressure_evicted = true;
          result.error = mid_pressure == PressureLevel::Critical
                             ? "aborted by critical memory pressure"
                             : "aborted by elevated memory pressure";
          ok = false;
          break;
        }

        TtsSynthChunk chunk = backend_->synthesize_chunk(
            sentence, voice_id, request.speaking_rate,
            cfg_copy.max_sentence_frames, cancel_flag, local_cancel);

        if (chunk.cancelled || is_any_cancelled(cancel_flag, local_cancel)) {
          result.cancelled = true;
          result.error = chunk.error.empty() ? "synthesis cancelled" : chunk.error;
          chunk.wipe_and_clear();
          ++local_wipes;
          ok = false;
          break;
        }
        if (!chunk.ok) {
          result.error = chunk.error.empty() ? "TTS synthesis chunk failed" : chunk.error;
          chunk.wipe_and_clear();
          ++local_wipes;
          ok = false;
          break;
        }
        if (chunk.pcm16_mono.empty()) {
          continue;
        }

        last_src_rate = chunk.sample_rate_hz;
        const std::int16_t* mono_ptr = chunk.pcm16_mono.data();
        std::size_t mono_frames = chunk.pcm16_mono.size();

        if (chunk.sample_rate_hz != request.target_sample_rate_hz) {
          VoiceResampleSpec spec;
          spec.source_rate_hz = chunk.sample_rate_hz;
          spec.target_rate_hz = request.target_sample_rate_hz;
          spec.channels = 1;

          ResampleLimits limits;
          limits.max_input_frames = cfg_copy.max_sentence_frames;
          limits.max_output_frames =
              static_cast<std::size_t>(std::min<std::uint64_t>(
                  cfg_copy.max_total_output_frames,
                  static_cast<std::uint64_t>(48000u * 30u)));

          const ResampleResult rr = resample_pcm16_mono(
              chunk.pcm16_mono, spec, resampled_mono, limits);
          if (!rr.ok) {
            result.error = rr.error;
            chunk.wipe_and_clear();
            ++local_wipes;
            ok = false;
            break;
          }
          mono_ptr = resampled_mono.data();
          mono_frames = resampled_mono.size();
        }

        if (local_frames > cfg_copy.max_total_output_frames ||
            mono_frames > cfg_copy.max_total_output_frames - local_frames) {
          result.error = "synthesized audio exceeds max_total_output_frames bound";
          chunk.wipe_and_clear();
          ++local_wipes;
          ok = false;
          break;
        }

        // Stream out in strictly bounded interleaved stereo PCM16 grains.
        std::size_t offset = 0;
        while (offset < mono_frames) {
          if (is_any_cancelled(cancel_flag, local_cancel)) {
            result.cancelled = true;
            result.error = "synthesis cancelled during output";
            ok = false;
            break;
          }
          const std::size_t take = std::min(cfg_copy.output_chunk_frames, mono_frames - offset);
          for (std::size_t i = 0; i < take; ++i) {
            const std::int16_t s = mono_ptr[offset + i];
            stereo_buf[i * 2u] = s;
            stereo_buf[i * 2u + 1u] = s;
          }
          const bool keep_going = on_chunk(stereo_buf.data(), take, request.target_sample_rate_hz);
          secure_zero_pcm16(stereo_buf.data(), take * 2u);
          ++local_wipes;
          if (!keep_going) {
            result.cancelled = true;
            result.error = "output callback stopped synthesis";
            callback_stopped = true;
            ok = false;
            break;
          }
          offset += take;
          local_frames += take;
        }

        if (!resampled_mono.empty()) {
          secure_zero_pcm16(resampled_mono.data(), resampled_mono.size());
          resampled_mono.clear();
          ++local_wipes;
        }
        chunk.wipe_and_clear();
        ++local_wipes;
        if (ok) {
          ++local_chunks;
        }
      }
    }

    if (ok) {
      result.ok = true;
      result.frames_generated = local_frames;
    } else {
      result.frames_generated = local_frames;
    }
  }  // stereo_guard deterministically wipes remaining stereo scratch buffer.

  bool force_evict = pressure_evicted;
  bool was_pressure_evict = pressure_evicted;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (evict_requested_ || is_shutdown_) {
      force_evict = true;
      if (evict_requested_ && !is_shutdown_) {
        was_pressure_evict = true;
      }
    }
  }
  if (loaded_now && (cfg_copy.unload_after_synthesize || force_evict)) {
    backend_->shutdown_engine();
    set_budget_unlocked(0);
    loaded_now = false;
    unloaded_at_end = true;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (init_attempted) {
      ++diagnostics_.init_attempts;
      if (init_succeeded) {
        ++diagnostics_.init_successes;
      } else {
        ++diagnostics_.init_failures;
      }
    }
    if (loaded_now) {
      engine_loaded_ = true;
      diagnostics_.engine_loaded = true;
      diagnostics_.active_voice_id = voice_id;
      diagnostics_.budgeted_runtime_bytes = cfg_copy.budgeted_runtime_bytes;
    } else {
      engine_loaded_ = false;
      diagnostics_.engine_loaded = false;
      diagnostics_.budgeted_runtime_bytes = 0;
    }
    if (unloaded_at_end) {
      ++diagnostics_.unloads;
      if (was_pressure_evict) {
        ++diagnostics_.pressure_evictions;
      }
    }
    if (callback_stopped) {
      ++diagnostics_.output_callback_stopped;
    }
    diagnostics_.chunks_synthesized += local_chunks;
    diagnostics_.total_frames_emitted += local_frames;
    diagnostics_.last_frames_emitted = local_frames;
    diagnostics_.last_source_rate_hz = last_src_rate;
    diagnostics_.last_target_rate_hz = request.target_sample_rate_hz;
    diagnostics_.buffers_wiped += local_wipes;
    if (result.ok) {
      diagnostics_.last_error.clear();
      ++diagnostics_.synth_successes;
    } else if (result.cancelled) {
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_cancelled;
    } else {
      diagnostics_.last_error = result.error;
      ++diagnostics_.synth_failures;
    }
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }

  return result;
}

}  // namespace orbit::voice
