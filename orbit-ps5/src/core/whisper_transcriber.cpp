// ORBIT Phase 2.7D — Offline CPU-only Speech Recognition (STT) implementation.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/whisper_transcriber.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <limits>
#include <sys/stat.h>
#include <utility>
#include <vector>

#ifdef ORBIT_HAVE_WHISPER_CPP
#include "whisper.h"
#endif

namespace orbit::voice {

namespace {

constexpr std::size_t kMaxModelPathLength = 4096;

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

struct Float32WipeGuard {
  std::vector<float>& buf;
  std::uint64_t& wipe_counter;
  ~Float32WipeGuard() {
    if (!buf.empty()) {
      secure_zero_float32(buf.data(), buf.size());
      buf.clear();
      ++wipe_counter;
    }
  }
};

bool is_cancelled(const std::shared_ptr<std::atomic<bool>>& flag) {
  return flag && flag->load(std::memory_order_acquire);
}

#ifdef ORBIT_HAVE_WHISPER_CPP

void silent_whisper_log(ggml_log_level level, const char* text, void* user_data) {
  (void)level;
  (void)text;
  (void)user_data;
}

struct WhisperAbortPair {
  std::atomic<bool>* caller = nullptr;
  std::atomic<bool>* internal = nullptr;
};

bool whisper_abort_callback(void* user_data) {
  if (user_data == nullptr) {
    return false;
  }
  const auto* pair = static_cast<const WhisperAbortPair*>(user_data);
  if (pair->caller && pair->caller->load(std::memory_order_acquire)) {
    return true;
  }
  if (pair->internal && pair->internal->load(std::memory_order_acquire)) {
    return true;
  }
  return false;
}

class WhisperCppRuntimeBackend final : public IWhisperRuntimeBackend {
 public:
  WhisperCppRuntimeBackend() {
    whisper_log_set(silent_whisper_log, nullptr);
  }

  ~WhisperCppRuntimeBackend() override {
    unload_model();
  }

  bool is_available() const override { return true; }
  const char* backend_id() const override { return "whisper.cpp-cpu-v1.9.6"; }

  bool load_model(const std::string& model_path,
                  std::uint64_t file_bytes,
                  const WhisperConfig& config,
                  std::string* error_out) override {
    (void)file_bytes;
    (void)config;
    unload_model();

    whisper_context_params cparams = whisper_context_default_params();
    // Phase 2.7D strictly enforces CPU-only inference (GGML_VULKAN=OFF).
    cparams.use_gpu = false;
    cparams.flash_attn = false;

    ctx_ = whisper_init_from_file_with_params(model_path.c_str(), cparams);
    if (ctx_ == nullptr) {
      if (error_out) {
        *error_out = "whisper_init_from_file_with_params returned null";
      }
      return false;
    }
    return true;
  }

  void unload_model() override {
    if (ctx_ != nullptr) {
      whisper_free(ctx_);
      ctx_ = nullptr;
    }
  }

  bool is_model_loaded() const override { return ctx_ != nullptr; }

  WhisperRuntimeResult transcribe_float32(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag) override {
    return transcribe_float32_cancellable(pcm16khz_mono, sample_count, config,
                                          cancel_flag, nullptr);
  }

  WhisperRuntimeResult transcribe_float32_cancellable(
      const float* pcm16khz_mono,
      std::size_t sample_count,
      const WhisperConfig& config,
      const std::shared_ptr<std::atomic<bool>>& caller_cancel_flag,
      const std::shared_ptr<std::atomic<bool>>& internal_cancel_flag) override {
    WhisperRuntimeResult out;
    if (ctx_ == nullptr) {
      out.error = "whisper model not loaded";
      return out;
    }
    if (pcm16khz_mono == nullptr || sample_count == 0) {
      out.error = "empty float32 audio buffer";
      return out;
    }
    if (sample_count > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
      out.error = "audio sample count exceeds whisper API limit";
      return out;
    }
    if (is_cancelled(caller_cancel_flag) || is_cancelled(internal_cancel_flag)) {
      out.cancelled = true;
      out.error = "cancelled before whisper inference";
      return out;
    }

    whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
    params.n_threads = std::clamp(config.cpu_threads,
                                  WhisperConfig::kMinCpuThreads,
                                  WhisperConfig::kMaxCpuThreads);
    params.translate = config.translate;
    params.no_context = true;
    params.no_timestamps = true;
    params.single_segment = false;
    params.print_special = false;
    params.print_progress = false;
    params.print_realtime = false;
    params.print_timestamps = false;
    params.suppress_blank = true;

    const bool auto_lang = config.language.empty() || config.language == "auto";
    params.detect_language = auto_lang;
    params.language = auto_lang ? "auto" : config.language.c_str();

    WhisperAbortPair abort_pair{caller_cancel_flag.get(), internal_cancel_flag.get()};
    params.abort_callback =
        (abort_pair.caller || abort_pair.internal) ? whisper_abort_callback : nullptr;
    params.abort_callback_user_data = &abort_pair;

    const int rc = whisper_full(ctx_, params, pcm16khz_mono, static_cast<int>(sample_count));
    if (is_cancelled(caller_cancel_flag) || is_cancelled(internal_cancel_flag)) {
      out.cancelled = true;
      out.error = "cancelled during whisper inference";
      return out;
    }
    if (rc != 0) {
      out.error = "whisper_full failed with code " + std::to_string(rc);
      return out;
    }

    const int n_segments = whisper_full_n_segments(ctx_);
    std::string combined;
    for (int i = 0; i < n_segments; ++i) {
      if (is_cancelled(caller_cancel_flag) || is_cancelled(internal_cancel_flag)) {
        out.cancelled = true;
        out.error = "cancelled while reading whisper segments";
        return out;
      }
      const char* seg = whisper_full_get_segment_text(ctx_, i);
      if (seg != nullptr && seg[0] != '\0') {
        combined.append(seg);
      }
    }

    const int lang_id = whisper_full_lang_id(ctx_);
    if (lang_id >= 0) {
      const char* lang_str = whisper_lang_str(lang_id);
      if (lang_str != nullptr) {
        out.detected_language = lang_str;
      }
    }
    out.text = std::move(combined);
    out.ok = true;
    return out;
  }

 private:
  whisper_context* ctx_ = nullptr;
};

#endif  // ORBIT_HAVE_WHISPER_CPP

}  // namespace

// ---------------------------------------------------------------------------
// WhisperConfig & Unavailable Backend
// ---------------------------------------------------------------------------

bool WhisperConfig::is_valid(std::string* error_out) const {
  if (cpu_threads < kMinCpuThreads || cpu_threads > kMaxCpuThreads) {
    if (error_out) *error_out = "cpu_threads must be within [1, 8]";
    return false;
  }
  if (min_utterance_ms == 0 || max_utterance_ms < min_utterance_ms || max_utterance_ms > 60000u) {
    if (error_out) *error_out = "utterance duration bounds invalid";
    return false;
  }
  if (max_model_file_bytes == 0 || max_model_file_bytes > kHardMaxModelFileBytes) {
    if (error_out) *error_out = "max_model_file_bytes must be within [1, 2 GiB]";
    return false;
  }
  if (model_path.size() > kMaxModelPathLength || model_path.find('\0') != std::string::npos) {
    if (error_out) *error_out = "model_path invalid";
    return false;
  }
  if (language.size() > 16 || language.find('\0') != std::string::npos) {
    if (error_out) *error_out = "language hint invalid";
    return false;
  }
  return true;
}

bool UnavailableWhisperRuntimeBackend::load_model(const std::string& model_path,
                                                  std::uint64_t file_bytes,
                                                  const WhisperConfig& config,
                                                  std::string* error_out) {
  (void)model_path;
  (void)file_bytes;
  (void)config;
  if (error_out) {
    *error_out = "whisper.cpp backend is not linked into this build";
  }
  return false;
}

WhisperRuntimeResult UnavailableWhisperRuntimeBackend::transcribe_float32(
    const float* pcm16khz_mono,
    std::size_t sample_count,
    const WhisperConfig& config,
    const std::shared_ptr<std::atomic<bool>>& cancel_flag) {
  (void)pcm16khz_mono;
  (void)sample_count;
  (void)config;
  WhisperRuntimeResult out;
  if (is_cancelled(cancel_flag)) {
    out.cancelled = true;
    out.error = "cancelled";
    return out;
  }
  out.error = "whisper.cpp backend is not linked into this build";
  return out;
}

std::unique_ptr<IWhisperRuntimeBackend> make_default_whisper_backend() {
#ifdef ORBIT_HAVE_WHISPER_CPP
  return std::make_unique<WhisperCppRuntimeBackend>();
#else
  return std::make_unique<UnavailableWhisperRuntimeBackend>();
#endif
}

// ---------------------------------------------------------------------------
// WhisperTranscriber
// ---------------------------------------------------------------------------

WhisperTranscriber::WhisperTranscriber(ResourceManager& resources,
                                       WhisperConfig config,
                                       std::unique_ptr<IWhisperRuntimeBackend> backend)
    : resources_(resources),
      backend_(backend ? std::move(backend) : make_default_whisper_backend()),
      config_(std::move(config)) {
  std::string err;
  if (!config_.is_valid(&err)) {
    diagnostics_.last_error = err;
  }
  diagnostics_.backend_id = backend_->backend_id();
  diagnostics_.backend_available = backend_->is_available();
  diagnostics_.model_path = config_.model_path;
  diagnostics_.last_pressure = resources_.pressure_level();

  // Never load a model during construction / startup.
  resources_.set_voice_stt_budget_bytes(0);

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

WhisperTranscriber::~WhisperTranscriber() {
  shutdown();
}

bool WhisperTranscriber::is_available() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !is_shutdown_ && backend_ && backend_->is_available();
}

const char* WhisperTranscriber::engine_name() const {
  return backend_ ? backend_->backend_id() : "whisper.cpp-unavailable";
}

bool WhisperTranscriber::validate_model_path(const std::string& path,
                                             std::uint64_t max_file_bytes,
                                             std::uint64_t& file_bytes_out,
                                             std::string* error_out) {
  file_bytes_out = 0;
  if (path.empty()) {
    if (error_out) *error_out = "whisper model path is empty";
    return false;
  }
  if (path.size() > kMaxModelPathLength || path.find('\0') != std::string::npos) {
    if (error_out) *error_out = "whisper model path is invalid";
    return false;
  }
  if (max_file_bytes == 0 || max_file_bytes > WhisperConfig::kHardMaxModelFileBytes) {
    if (error_out) *error_out = "invalid max_model_file_bytes limit";
    return false;
  }

  struct stat st {};
  if (::lstat(path.c_str(), &st) != 0) {
    if (error_out) {
      *error_out = std::string("whisper model file not accessible: ") + std::strerror(errno);
    }
    return false;
  }
  if (S_ISLNK(st.st_mode)) {
    if (error_out) *error_out = "whisper model path must not be a symlink";
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    if (error_out) *error_out = "whisper model path must be a regular file";
    return false;
  }
  if (st.st_size <= 0) {
    if (error_out) *error_out = "whisper model file is empty";
    return false;
  }
  const std::uint64_t sz = static_cast<std::uint64_t>(st.st_size);
  if (sz > max_file_bytes) {
    if (error_out) *error_out = "whisper model file exceeds configured size limit";
    return false;
  }

  file_bytes_out = sz;
  return true;
}

std::uint64_t WhisperTranscriber::compute_budgeted_runtime_bytes(std::uint64_t file_bytes,
                                                                 const WhisperConfig& config) {
  if (config.budgeted_runtime_bytes > 0) {
    return config.budgeted_runtime_bytes;
  }
  // Safe overflow-checked 4x file size estimate floored at tiny.en-q5_1 planned envelope.
  std::uint64_t scaled = kTinyEnQ5_1PlannedRuntimeBytes;
  if (file_bytes <= (std::numeric_limits<std::uint64_t>::max() / static_cast<std::uint64_t>(4))) {
    scaled = std::max<std::uint64_t>(scaled, file_bytes * static_cast<std::uint64_t>(4));
  }
  return scaled;
}

bool WhisperTranscriber::is_pressure_blocked_locked(PressureLevel level,
                                                    const WhisperConfig& cfg,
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

bool WhisperTranscriber::wait_for_idle_slot_locked(std::unique_lock<std::mutex>& lock) {
  op_cv_.wait(lock, [this]() { return !op_in_flight_; });
  return !is_shutdown_;
}

void WhisperTranscriber::finish_op_and_notify_locked() {
  op_in_flight_ = false;
  active_cancel_flag_.reset();
  op_cv_.notify_all();
}

void WhisperTranscriber::set_budget_unlocked(std::uint64_t bytes) {
  resources_.set_voice_stt_budget_bytes(bytes);
}

std::string WhisperTranscriber::trim_transcript(const std::string& raw) {
  std::size_t start = 0;
  while (start < raw.size() && std::isspace(static_cast<unsigned char>(raw[start]))) {
    ++start;
  }
  std::size_t end = raw.size();
  while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
    --end;
  }
  return raw.substr(start, end - start);
}

std::int64_t WhisperTranscriber::now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool WhisperTranscriber::load_model(std::string* error_out) {
  const PressureLevel live_pressure = resources_.pressure_level();

  WhisperConfig cfg_copy;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    diagnostics_.last_pressure = live_pressure;
    if (is_shutdown_) {
      if (error_out) *error_out = "whisper transcriber is shut down";
      diagnostics_.last_error = "whisper transcriber is shut down";
      return false;
    }
    if (!wait_for_idle_slot_locked(lock)) {
      if (error_out) *error_out = "whisper transcriber is shut down";
      return false;
    }
    if (model_info_.loaded && backend_->is_model_loaded()) {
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
      const std::string msg = "whisper.cpp backend is not linked into this build";
      diagnostics_.last_error = msg;
      if (error_out) *error_out = msg;
      return false;
    }
    std::string pressure_err;
    if (is_pressure_blocked_locked(live_pressure, cfg_copy, &pressure_err)) {
      ++diagnostics_.pressure_rejections;
      diagnostics_.last_error = pressure_err;
      if (error_out) *error_out = pressure_err;
      return false;
    }
    op_in_flight_ = true;
    evict_requested_ = false;
    ++diagnostics_.load_attempts;
  }

  std::uint64_t file_bytes = 0;
  std::string err;
  bool ok = validate_model_path(cfg_copy.model_path, cfg_copy.max_model_file_bytes, file_bytes, &err);
  std::uint64_t budget_bytes = 0;
  if (ok) {
    budget_bytes = compute_budgeted_runtime_bytes(file_bytes, cfg_copy);
    // Account budget before loading so pressure snapshots see planned STT footprint.
    set_budget_unlocked(budget_bytes);
    ok = backend_->load_model(cfg_copy.model_path, file_bytes, cfg_copy, &err);
    if (!ok) {
      backend_->unload_model();
      set_budget_unlocked(0);
    }
  }

  bool evicted_during_load = false;
  if (ok) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (evict_requested_ || is_shutdown_) {
      evicted_during_load = true;
    }
  }
  if (evicted_during_load) {
    backend_->unload_model();
    set_budget_unlocked(0);
    ok = false;
    err = "model load evicted by memory pressure or shutdown";
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ok) {
      model_info_.path = cfg_copy.model_path;
      model_info_.file_bytes = file_bytes;
      model_info_.budgeted_runtime_bytes = budget_bytes;
      model_info_.loaded = true;
      diagnostics_.model_loaded = true;
      diagnostics_.model_path = cfg_copy.model_path;
      diagnostics_.model_file_bytes = file_bytes;
      diagnostics_.budgeted_runtime_bytes = budget_bytes;
      diagnostics_.last_error.clear();
      ++diagnostics_.load_successes;
    } else {
      model_info_.file_bytes = 0;
      model_info_.budgeted_runtime_bytes = 0;
      model_info_.loaded = false;
      diagnostics_.model_loaded = false;
      diagnostics_.model_file_bytes = 0;
      diagnostics_.budgeted_runtime_bytes = 0;
      diagnostics_.last_error = err;
      ++diagnostics_.load_failures;
      if (evicted_during_load) {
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

void WhisperTranscriber::unload_model() {
  bool should_unload = false;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    if (op_in_flight_ && active_cancel_flag_) {
      active_cancel_flag_->store(true, std::memory_order_release);
    }
    evict_requested_ = true;
    op_cv_.wait(lock, [this]() { return !op_in_flight_; });
    if (model_info_.loaded || (backend_ && backend_->is_model_loaded())) {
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

  backend_->unload_model();
  set_budget_unlocked(0);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    model_info_.loaded = false;
    model_info_.file_bytes = 0;
    model_info_.budgeted_runtime_bytes = 0;
    diagnostics_.model_loaded = false;
    diagnostics_.model_file_bytes = 0;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }
}

bool WhisperTranscriber::is_model_loaded() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return model_info_.loaded;
}

bool WhisperTranscriber::set_config(const WhisperConfig& config, std::string* error_out) {
  if (!config.is_valid(error_out)) {
    return false;
  }

  bool need_unload = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (is_shutdown_) {
      if (error_out) *error_out = "whisper transcriber is shut down";
      return false;
    }
    if (op_in_flight_) {
      if (error_out) *error_out = "cannot update whisper config while operation is in flight";
      return false;
    }
    need_unload = model_info_.loaded &&
                  (config.model_path != config_.model_path ||
                   config.max_model_file_bytes != config_.max_model_file_bytes ||
                   config.budgeted_runtime_bytes != config_.budgeted_runtime_bytes);
    config_ = config;
    diagnostics_.model_path = config_.model_path;
  }

  if (need_unload) {
    unload_model();
  }
  return true;
}

WhisperConfig WhisperTranscriber::config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

std::uint64_t WhisperTranscriber::on_pressure_level(PressureLevel level,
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
      // Never block inside ResourceManager cleanup callbacks; flag cooperative eviction.
      evict_requested_ = true;
      if (active_cancel_flag_) {
        active_cancel_flag_->store(true, std::memory_order_release);
      }
      return 0;
    }
    if (model_info_.loaded || (backend_ && backend_->is_model_loaded())) {
      op_in_flight_ = true;
      unload_now = true;
      estimated_freed = model_info_.budgeted_runtime_bytes;
    }
  }

  if (!unload_now) {
    return 0;
  }

  backend_->unload_model();
  set_budget_unlocked(0);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    model_info_.loaded = false;
    model_info_.file_bytes = 0;
    model_info_.budgeted_runtime_bytes = 0;
    diagnostics_.model_loaded = false;
    diagnostics_.model_file_bytes = 0;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    ++diagnostics_.pressure_evictions;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }

  return estimated_freed;
}

void WhisperTranscriber::shutdown() {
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
    if (model_info_.loaded || (backend_ && backend_->is_model_loaded())) {
      op_in_flight_ = true;
      should_unload = true;
    }
  }

  if (!already_shutdown) {
    alive_->store(false, std::memory_order_release);
    resources_.unregister_cleanup_callback(kCleanupHookName);
  }

  if (should_unload) {
    backend_->unload_model();
    set_budget_unlocked(0);
    std::lock_guard<std::mutex> lock(mutex_);
    model_info_.loaded = false;
    model_info_.file_bytes = 0;
    model_info_.budgeted_runtime_bytes = 0;
    diagnostics_.model_loaded = false;
    diagnostics_.model_file_bytes = 0;
    diagnostics_.budgeted_runtime_bytes = 0;
    ++diagnostics_.unloads;
    evict_requested_ = false;
    finish_op_and_notify_locked();
  } else {
    set_budget_unlocked(0);
  }
}

WhisperModelInfo WhisperTranscriber::model_info() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return model_info_;
}

WhisperDiagnostics WhisperTranscriber::diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return diagnostics_;
}

TranscriptionResult WhisperTranscriber::transcribe(
    const CompletedAudioUtterance& utterance,
    const std::shared_ptr<std::atomic<bool>>& cancel_flag) {
  const std::int64_t t_start_ms = now_ms();
  const PressureLevel live_pressure = resources_.pressure_level();

  TranscriptionResult result;
  result.engine_id = engine_name();

  // Combined cooperative cancellation flag (caller + internal pressure/shutdown flag).
  auto local_cancel = std::make_shared<std::atomic<bool>>(is_cancelled(cancel_flag));

  WhisperConfig cfg_copy;
  bool need_load = false;
  bool loaded_before_call = false;

  {
    std::unique_lock<std::mutex> lock(mutex_);
    diagnostics_.last_pressure = live_pressure;
    ++diagnostics_.transcribe_attempts;
    diagnostics_.last_input_frames = utterance.pcm16_mono.size();
    diagnostics_.last_input_rate_hz = utterance.sample_rate_hz;

    if (is_shutdown_) {
      result.error = "whisper transcriber is shut down";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
      return result;
    }
    if (!wait_for_idle_slot_locked(lock)) {
      result.error = "whisper transcriber is shut down";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
      return result;
    }

    cfg_copy = config_;
    std::string cfg_err;
    if (!cfg_copy.is_valid(&cfg_err)) {
      result.error = cfg_err;
      diagnostics_.last_error = cfg_err;
      ++diagnostics_.transcribe_failures;
      return result;
    }

    if (is_cancelled(cancel_flag)) {
      result.cancelled = true;
      result.error = "transcription cancelled before start";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_cancelled;
      return result;
    }

    if (!backend_ || !backend_->is_available()) {
      result.error = "whisper.cpp backend is not linked into this build";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
      return result;
    }

    std::string pressure_err;
    if (is_pressure_blocked_locked(live_pressure, cfg_copy, &pressure_err)) {
      result.error = pressure_err;
      diagnostics_.last_error = pressure_err;
      ++diagnostics_.pressure_rejections;
      ++diagnostics_.transcribe_failures;
      return result;
    }

    // Validate utterance BEFORE resampling or loading any model.
    if (utterance.empty() || utterance.channels != 1) {
      result.error = utterance.empty() ? "utterance is empty" : "utterance must be mono PCM16";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_empty_rejected;
      return result;
    }
    if (utterance.sample_rate_hz < VoiceConfig::kMinSampleRateHz ||
        utterance.sample_rate_hz > VoiceConfig::kMaxSampleRateHz) {
      result.error = "utterance sample rate out of supported range [8000, 48000] Hz";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
      return result;
    }
    if (cfg_copy.require_speech_activity && !utterance.had_speech_activity) {
      result.error = "utterance rejected: no speech activity detected";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_empty_rejected;
      return result;
    }

    const std::uint64_t duration_ms =
        (static_cast<std::uint64_t>(utterance.pcm16_mono.size()) * 1000ull) /
        static_cast<std::uint64_t>(utterance.sample_rate_hz);
    if (duration_ms < cfg_copy.min_utterance_ms) {
      result.error = "utterance shorter than minimum duration";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_empty_rejected;
      return result;
    }
    if (duration_ms > cfg_copy.max_utterance_ms) {
      result.error = "utterance exceeds maximum duration";
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
      return result;
    }

    op_in_flight_ = true;
    evict_requested_ = false;
    active_cancel_flag_ = local_cancel;
    loaded_before_call = model_info_.loaded && backend_->is_model_loaded();
    need_load = !loaded_before_call;
  }

  // RAII-wiped transient audio buffers (never persisted, never logged).
  std::uint64_t local_wipes = 0;
  std::vector<std::int16_t> resampled_pcm;
  std::vector<float> float_pcm;
  std::uint64_t resampled_frames = 0;

  bool loaded_now = loaded_before_call;
  std::uint64_t loaded_file_bytes = 0;
  std::uint64_t loaded_budget_bytes = 0;
  bool model_load_attempted = false;
  bool model_load_succeeded = false;
  bool unloaded_at_end = false;
  bool pressure_evicted = false;

  {
    Pcm16WipeGuard pcm_guard{resampled_pcm, local_wipes};
    Float32WipeGuard f32_guard{float_pcm, local_wipes};

    const auto sync_cancel = [&]() {
      if (is_cancelled(cancel_flag)) {
        local_cancel->store(true, std::memory_order_release);
      }
      return local_cancel->load(std::memory_order_acquire);
    };

    // Step 1: Resample to Whisper 16 kHz mono if needed (bounded Hann-sinc/linear).
    const std::int16_t* pcm16_src = utterance.pcm16_mono.data();
    std::size_t pcm16_frames = utterance.pcm16_mono.size();
    bool prep_ok = true;

    if (utterance.sample_rate_hz != kWhisperSampleRateHz) {
      VoiceResampleSpec spec;
      spec.source_rate_hz = utterance.sample_rate_hz;
      spec.target_rate_hz = kWhisperSampleRateHz;
      spec.channels = utterance.channels;

      ResampleLimits limits;
      limits.max_input_frames =
          (static_cast<std::size_t>(cfg_copy.max_utterance_ms) * utterance.sample_rate_hz) / 1000u + 1u;
      limits.max_output_frames =
          (static_cast<std::size_t>(cfg_copy.max_utterance_ms) * kWhisperSampleRateHz) / 1000u + 16u;

      const ResampleResult rr = resample_pcm16_mono(utterance.pcm16_mono, spec, resampled_pcm, limits);
      if (!rr.ok) {
        result.error = rr.error;
        prep_ok = false;
      } else {
        pcm16_src = resampled_pcm.data();
        pcm16_frames = resampled_pcm.size();
      }
    }
    resampled_frames = pcm16_frames;

    // Step 2: Convert PCM16 mono -> normalized float32 [-1.0f, 1.0f].
    if (prep_ok && !sync_cancel()) {
      const std::size_t max_f32_frames =
          (static_cast<std::size_t>(cfg_copy.max_utterance_ms) * kWhisperSampleRateHz) / 1000u + 16u;
      if (!pcm16_to_float32(pcm16_src, pcm16_frames, float_pcm, max_f32_frames, &result.error)) {
        prep_ok = false;
      }
    }

    // Release transient PCM16 buffer immediately before loading/running inference.
    if (!resampled_pcm.empty()) {
      secure_zero_pcm16(resampled_pcm.data(), resampled_pcm.size());
      resampled_pcm.clear();
      ++local_wipes;
    }

    if (sync_cancel()) {
      result.cancelled = true;
      result.error = "transcription cancelled before inference";
      prep_ok = false;
    }

    // Step 3: Lazy load model if not already resident.
    if (prep_ok && need_load) {
      model_load_attempted = true;
      std::string load_err;
      if (!validate_model_path(cfg_copy.model_path,
                               cfg_copy.max_model_file_bytes,
                               loaded_file_bytes,
                               &load_err)) {
        result.error = load_err;
        prep_ok = false;
      } else {
        loaded_budget_bytes = compute_budgeted_runtime_bytes(loaded_file_bytes, cfg_copy);
        set_budget_unlocked(loaded_budget_bytes);
        if (!backend_->load_model(cfg_copy.model_path, loaded_file_bytes, cfg_copy, &load_err)) {
          backend_->unload_model();
          set_budget_unlocked(0);
          result.error = load_err.empty() ? "failed to load whisper model" : load_err;
          prep_ok = false;
        } else {
          loaded_now = true;
          model_load_succeeded = true;
        }
      }
    }

    // Step 4: Re-check cancellation & pressure right before CPU inference.
    if (prep_ok && sync_cancel()) {
      result.cancelled = true;
      result.error = "transcription cancelled before inference";
      prep_ok = false;
    }
    const PressureLevel post_load_pressure = resources_.pressure_level();
    if (prep_ok) {
      std::string p_err;
      if (post_load_pressure == PressureLevel::Critical ||
          (post_load_pressure == PressureLevel::Elevated && !cfg_copy.allow_under_elevated_pressure)) {
        pressure_evicted = true;
        result.error = post_load_pressure == PressureLevel::Critical
                           ? "aborted by critical memory pressure"
                           : "aborted by elevated memory pressure";
        prep_ok = false;
      }
    }

    // Step 5: Run CPU inference through backend seam.
    if (prep_ok) {
      WhisperRuntimeResult r = backend_->transcribe_float32_cancellable(
          float_pcm.data(), float_pcm.size(), cfg_copy, cancel_flag, local_cancel);

      if (r.cancelled || local_cancel->load(std::memory_order_acquire) || is_cancelled(cancel_flag)) {
        result.cancelled = true;
        result.error = r.error.empty() ? "transcription cancelled" : r.error;
      } else if (!r.ok) {
        result.error = r.error.empty() ? "whisper inference failed" : r.error;
      } else {
        result.text = trim_transcript(r.text);
        result.detected_language = r.detected_language;
        result.confidence = std::clamp(r.confidence, 0.0f, 1.0f);
        result.ok = true;
      }
    }
  }  // pcm_guard & f32_guard deterministically wipe buffers on every exit path.

  // Step 6: Unload if configured to release memory when inactive, or on eviction/shutdown.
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
  if (loaded_now && (cfg_copy.unload_after_transcribe || force_evict)) {
    backend_->unload_model();
    set_budget_unlocked(0);
    loaded_now = false;
    unloaded_at_end = true;
  }

  result.processing_ms = std::max<std::int64_t>(0, now_ms() - t_start_ms);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (model_load_attempted) {
      if (model_load_succeeded) {
        ++diagnostics_.load_successes;
      } else {
        ++diagnostics_.load_failures;
      }
      ++diagnostics_.load_attempts;
    }
    if (loaded_now) {
      if (model_load_succeeded) {
        model_info_.path = cfg_copy.model_path;
        model_info_.file_bytes = loaded_file_bytes;
        model_info_.budgeted_runtime_bytes = loaded_budget_bytes;
      }
      model_info_.loaded = true;
      diagnostics_.model_loaded = true;
      diagnostics_.model_path = model_info_.path;
      diagnostics_.model_file_bytes = model_info_.file_bytes;
      diagnostics_.budgeted_runtime_bytes = model_info_.budgeted_runtime_bytes;
    } else {
      model_info_.loaded = false;
      model_info_.file_bytes = 0;
      model_info_.budgeted_runtime_bytes = 0;
      diagnostics_.model_loaded = false;
      diagnostics_.model_file_bytes = 0;
      diagnostics_.budgeted_runtime_bytes = 0;
    }
    if (unloaded_at_end) {
      ++diagnostics_.unloads;
      if (was_pressure_evict) {
        ++diagnostics_.pressure_evictions;
      }
    }
    diagnostics_.buffers_wiped += local_wipes;
    diagnostics_.last_resampled_frames = resampled_frames;
    diagnostics_.last_processing_ms = result.processing_ms;
    if (result.ok) {
      diagnostics_.last_detected_language = result.detected_language;
      diagnostics_.last_error.clear();
      ++diagnostics_.transcribe_successes;
    } else if (result.cancelled) {
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_cancelled;
    } else {
      diagnostics_.last_error = result.error;
      ++diagnostics_.transcribe_failures;
    }
    evict_requested_ = false;
    finish_op_and_notify_locked();
  }

  return result;
}

}  // namespace orbit::voice
