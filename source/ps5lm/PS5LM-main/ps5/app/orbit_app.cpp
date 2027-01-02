// SPDX-License-Identifier: GPL-3.0-or-later
#include "orbit_app.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/json_min.hpp"

#if defined(__PROSPERO__)
#include <pthread.h>
#else
#include <thread>
#endif

namespace orbit::ps5 {

namespace {

bool atomic_write_text(const std::string& path, const std::string& contents, std::string& error_out) {
  const std::string tmp = path + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) {
      error_out = "Unable to open temp file for writing: " + tmp;
      return false;
    }
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    out.flush();
    if (!out) {
      error_out = "Failed while writing temp file: " + tmp;
      std::remove(tmp.c_str());
      return false;
    }
  }
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    error_out = "Failed to rename temp file into place: " + path;
    std::remove(tmp.c_str());
    return false;
  }
  return true;
}

bool file_exists(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return static_cast<bool>(in);
}

std::string truncate_for_log(const std::string& text, std::size_t max_len) {
  std::string out;
  out.reserve(text.size() < max_len ? text.size() : max_len);
  for (char c : text) {
    if (out.size() >= max_len) {
      out += "...";
      break;
    }
    out.push_back((c == '\n' || c == '\r') ? ' ' : c);
  }
  return out;
}

std::int64_t steady_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::int64_t wall_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string trim_copy_ascii(const std::string& s) {
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  std::size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

std::string snippet_preview(const std::string& text, std::size_t max_bytes = 96) {
  std::string out;
  out.reserve(std::min(text.size(), max_bytes + 3));
  for (char c : text) {
    const char clean = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    if (clean == ' ' && !out.empty() && out.back() == ' ') continue;
    if (out.size() >= max_bytes) {
      out += "...";
      break;
    }
    out.push_back(clean);
  }
  return out;
}

class AtomicBoolGuard {
 public:
  explicit AtomicBoolGuard(std::atomic<bool>& flag) : flag_(flag) {
    acquired_ = !flag_.exchange(true);
  }
  ~AtomicBoolGuard() {
    if (acquired_) flag_.store(false);
  }
  bool acquired() const { return acquired_; }

 private:
  std::atomic<bool>& flag_;
  bool acquired_ = false;
};

std::string lower_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string join_path_simple(const std::string& base, const std::string& leaf) {
  if (base.empty()) return leaf;
  if (base.back() == '/') return base + leaf;
  return base + "/" + leaf;
}

// Strict basename check for inbox files (no slashes, traversal, or control chars).
bool is_safe_inbox_filename(const std::string& name) {
  if (name.empty() || name.size() > 180 || name[0] == '.') return false;
  if (name == "." || name == "..") return false;
  for (unsigned char c : name) {
    if (c == '/' || c == '\\' || c < 0x20u || c == 0x7Fu) return false;
  }
  return true;
}

// PS5-safe regular-file inspection using O_NOFOLLOW | O_NONBLOCK + fstat() (never lstat()).
bool safe_stat_regular_file(const std::string& path, std::uint64_t* size_out) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) return false;
  struct stat st {};
  const bool ok = (::fstat(fd, &st) == 0) && S_ISREG(st.st_mode);
  if (ok && size_out) {
    *size_out = st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0;
  }
  ::close(fd);
  return ok;
}

// Reads a bounded regular file safely (O_NOFOLLOW + fstat; no lstat).
bool safe_read_small_file(const std::string& path, std::size_t max_bytes, std::string& out) {
  out.clear();
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) return false;
  struct stat st {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
      static_cast<std::size_t>(st.st_size) > max_bytes) {
    ::close(fd);
    return false;
  }
  out.resize(static_cast<std::size_t>(st.st_size));
  std::size_t off = 0;
  while (off < out.size()) {
    const ssize_t n = ::read(fd, &out[off], out.size() - off);
    if (n <= 0) {
      ::close(fd);
      out.clear();
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  ::close(fd);
  return true;
}

bool detect_pack_format(const std::string& filename,
                        orbit::KnowledgeImportFormat& format_out,
                        std::string& label_out) {
  const std::size_t dot = filename.find_last_of('.');
  const std::string ext = dot == std::string::npos ? std::string() : lower_copy(filename.substr(dot));
  if (ext == ".json") {
    format_out = orbit::KnowledgeImportFormat::JsonPack;
    label_out = "JSON pack";
    return true;
  }
  if (ext == ".jsonl" || ext == ".ndjson") {
    format_out = orbit::KnowledgeImportFormat::Jsonl;
    label_out = "JSONL";
    return true;
  }
  if (ext == ".md" || ext == ".markdown") {
    format_out = orbit::KnowledgeImportFormat::Markdown;
    label_out = "Markdown";
    return true;
  }
  if (ext == ".txt" || ext == ".text") {
    format_out = orbit::KnowledgeImportFormat::PlainText;
    label_out = "Plain text";
    return true;
  }
  format_out = orbit::KnowledgeImportFormat::Auto;
  label_out = ext.empty() ? "Unknown" : ("Unsupported (" + ext + ")");
  return false;
}

std::string derive_fallback_game_id(const std::string& filename) {
  const std::size_t dot = filename.find_last_of('.');
  std::string stem = dot == std::string::npos ? filename : filename.substr(0, dot);
  std::string out;
  out.reserve(stem.size());
  bool prev_dash = true;
  for (unsigned char c : stem) {
    if (std::isalnum(c)) {
      out.push_back(static_cast<char>(std::tolower(c)));
      prev_dash = false;
    } else if (!prev_dash && (c == '-' || c == '_' || c == ' ' || c == '.')) {
      out.push_back('-');
      prev_dash = true;
    }
    if (out.size() >= orbit::kMaxGameIdLength) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out;
}

std::string derive_fallback_display_name(const std::string& filename) {
  const std::size_t dot = filename.find_last_of('.');
  std::string stem = dot == std::string::npos ? filename : filename.substr(0, dot);
  std::string out;
  out.reserve(stem.size());
  bool cap_next = true;
  for (unsigned char c : stem) {
    if (c == '_' || c == '-') {
      if (!out.empty() && out.back() != ' ') out.push_back(' ');
      cap_next = true;
    } else {
      out.push_back(cap_next ? static_cast<char>(std::toupper(c)) : static_cast<char>(c));
      cap_next = (c == ' ');
    }
    if (out.size() >= orbit::kMaxDisplayNameLength) break;
  }
  return out;
}

// Inspects index.dat / index.meta.json on disk without loading the index into RAM.
void inspect_disk_index_status(const std::string& knowledge_root,
                               const std::string& game_id,
                               const std::string& expected_entries_sha256,
                               std::uint64_t expected_entry_count,
                               std::uint64_t& index_disk_bytes_out,
                               std::string& index_status_out) {
  index_disk_bytes_out = 0;
  index_status_out = "none";
  if (knowledge_root.empty() || !orbit::is_valid_game_id(game_id)) return;
  const std::string gdir = join_path_simple(join_path_simple(knowledge_root, "games"), game_id);
  const std::string dat_path = join_path_simple(gdir, "index.dat");
  const std::string meta_path = join_path_simple(gdir, "index.meta.json");
  std::uint64_t dat_bytes = 0;
  if (!safe_stat_regular_file(dat_path, &dat_bytes)) {
    return;
  }
  index_disk_bytes_out = dat_bytes;
  std::string meta_text;
  if (!safe_read_small_file(meta_path, orbit::kMaxIndexMetaBytes, meta_text)) {
    index_status_out = "unavailable";
    return;
  }
  const auto parsed = orbit::json::parse(meta_text);
  if (!parsed.ok || !parsed.value.is_object()) {
    index_status_out = "unavailable";
    return;
  }
  const auto& obj = parsed.value;
  const std::string src_sha = obj.get_string("source_entries_sha256");
  const auto* count_val = obj.get("source_entry_count");
  const auto* bytes_val = obj.get("index_dat_bytes");
  if (!expected_entries_sha256.empty() && !src_sha.empty() && src_sha != expected_entries_sha256) {
    index_status_out = "stale";
    return;
  }
  if (count_val && count_val->is_number() &&
      static_cast<std::uint64_t>(count_val->num_val) != expected_entry_count) {
    index_status_out = "stale";
    return;
  }
  if (bytes_val && bytes_val->is_number() &&
      static_cast<std::uint64_t>(bytes_val->num_val) != dat_bytes) {
    index_status_out = "unavailable";
    return;
  }
  index_status_out = "ready";
}

std::string format_import_error(const orbit::KnowledgeImportError& e) {
  std::string s = orbit::to_string(e.code);
  if (e.line_or_chunk > 0) {
    s += " (line/chunk " + std::to_string(e.line_or_chunk) + ")";
  }
  if (!e.field.empty()) {
    s += " [" + e.field + "]";
  }
  if (!e.message.empty()) {
    s += ": " + e.message;
  }
  return s;
}

}  // namespace

struct OrbitApp::WorkerState {
#if defined(__PROSPERO__)
  pthread_t thread{};
  bool joinable = false;
  std::function<void()> fn;

  static void* entry(void* arg) {
    auto* self = static_cast<WorkerState*>(arg);
    if (self && self->fn) self->fn();
    return nullptr;
  }

  bool start(std::function<void()> task) {
    fn = std::move(task);
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0) return false;
    // Console default pthread stack is small; allocate 2 MiB for HTTP + JSON + conversation work.
    pthread_attr_setstacksize(&attr, 2u << 20);
    const int rc = pthread_create(&thread, &attr, &WorkerState::entry, this);
    pthread_attr_destroy(&attr);
    if (rc != 0) return false;
    joinable = true;
    return true;
  }

  void join() {
    if (joinable) {
      pthread_join(thread, nullptr);
      joinable = false;
    }
    fn = nullptr;
  }
#else
  std::thread thread;

  bool start(std::function<void()> task) {
    thread = std::thread(std::move(task));
    return true;
  }

  void join() {
    if (thread.joinable()) {
      thread.join();
    }
  }
#endif
};

OrbitApp::OrbitApp() = default;

OrbitApp::~OrbitApp() {
  shutdown();
}

bool OrbitApp::init(const std::string& data_root,
                    std::uint16_t server_port,
                    Ps5HostCallbacks callbacks,
                    std::string& error_out) {
  shutdown();
  shutting_down_.store(false);

  std::lock_guard<std::mutex> lock(mutex_);
  platform_.configure(data_root, std::move(callbacks));
  server_port_ = server_port;
  runtime_api_key_.clear();
  loaded_model_hint_.clear();
  server_serving_.store(false);
  last_error_.clear();

  const auto& paths = platform_.paths();

  // Initialize platform adapters (audio honestly reports unverified capabilities).
  std::string adapter_note;
  platform_.input().init(adapter_note);
  if (!platform_.audio_output().init(adapter_note)) {
    platform_.log("audio_out adapter: " + adapter_note);
  }
  if (!platform_.audio_input().init(adapter_note)) {
    platform_.log("audio_in adapter: " + adapter_note);
  }

  // Load or initialize portable ORBIT runtime config.
  config_ = orbit::RuntimeConfig{};
  config_.memory_path = paths.memory_file;
  config_.games_path = paths.game_notes_file;
  config_.conversation_id = "ps5-main";
  config_.provider.host = "127.0.0.1";
  config_.provider.port = server_port_;
  config_.provider.path_prefix = "/v1";
  config_.provider.model.clear();  // Always auto-discover via /v1/models on loopback.
  config_.provider.api_key.clear();
  config_.provider.connect_timeout_ms = 2000;
  config_.provider.read_timeout_ms = 30000;
  config_.provider.max_retries = 1;
  config_.provider.retry_backoff_ms = 250;
  config_.provider.auto_fallback_offline = true;
  config_.active_target_mode = orbit::ProviderTargetMode::LocalPs5;
  config_.remote_host = orbit::RemoteHostConfig{};

  if (file_exists(paths.config_file)) {
    std::string cfg_err;
    if (!orbit::load_runtime_config(paths.config_file, config_, cfg_err)) {
      platform_.log("config load warning (" + paths.config_file + "): " + cfg_err + "; using defaults");
    }
  }

  // Enforce integrated local runtime ownership WITHOUT clobbering persisted remote_host settings.
  config_.memory_path = paths.memory_file;
  config_.games_path = paths.game_notes_file;
  config_.conversation_id = "ps5-main";
  config_.provider.host = "127.0.0.1";
  config_.provider.port = server_port_;
  config_.provider.path_prefix = "/v1";
  config_.provider.model.clear();
  config_.provider.api_key.clear();  // Never loaded from or persisted to orbit_config.json.
  orbit::sanitize_remote_host_config(config_.remote_host);

  // Load remote API key from dedicated 0600 token file first, else env var fallback.
  remote_api_key_.clear();
  remote_api_key_source_ = "none";
  if (file_exists(paths.remote_token_file)) {
    std::string tok_err;
    if (orbit::load_secret_token_file(paths.remote_token_file, remote_api_key_, tok_err)) {
      remote_api_key_source_ = "token-file";
    } else {
      platform_.log("remote token file warning: " + tok_err);
    }
  }
  if (remote_api_key_.empty()) {
    std::string env_key = orbit::resolve_remote_api_key_from_env(config_.remote_host);
    if (!env_key.empty()) {
      remote_api_key_ = std::move(env_key);
      remote_api_key_source_ = "env";
    }
  }

  // Reset transient remote runtime status on boot (never assume Connected before testing).
  remote_discovered_model_.clear();
  remote_discovered_models_.clear();
  remote_endpoint_status_ = orbit::EndpointStatus{};
  remote_endpoint_status_.state = orbit::EndpointState::Disconnected;
  remote_status_message_ = config_.remote_host.enabled ? "Disconnected (not tested)"
                                                       : "Disconnected (disabled)";
  remote_last_test_ok_ = false;
  remote_last_test_ms_ = -1;
  remote_last_error_category_ = "none";
  remote_last_error_.clear();
  remote_last_latency_ms_ = -1;
  remote_last_http_status_ = 0;
  remote_last_prompt_tokens_ = 0;
  remote_last_completion_tokens_ = 0;
  remote_last_total_tokens_ = 0;
  remote_last_usage_reported_ = false;
  remote_last_finish_reason_.clear();

  // Persist initial defaults if config file does not yet exist.
  if (!file_exists(paths.config_file)) {
    std::string save_err;
    if (!save_config_without_secret_locked(save_err)) {
      platform_.log("config save warning: " + save_err);
    }
  }

  // Open atomic JSON game notes store.
  game_notes_ = std::make_unique<orbit::GameNotesManager>();
  if (!game_notes_->open(paths.game_notes_file, error_out)) {
    last_error_ = error_out;
    platform_.log("game notes init failed: " + error_out);
    return false;
  }

  // Resolve canonical active_game_id_ before constructing V2 ConversationManager.
  active_game_id_ = game_notes_->active_game() != nullptr ? game_notes_->active_game()->id : std::string();

  // Phase 2.6D.1: Initialize authoritative V2 persistent memory store under
  // <root>/memory and run restart-safe, idempotent, read-only migration from
  // legacy orbit_memory.json. Never overwrites or deletes the legacy file, and
  // never falls back silently to legacy writes on V2 or migration failure.
  memory_store_v2_ = std::make_unique<orbit::FilesystemPersistentMemoryStore>();
  memory_migration_verified_ = false;
  memory_migrated_from_v1_ = false;
  legacy_writes_retired_ = false;
  memory_migration_error_.clear();
  last_memory_error_.clear();

  const auto m2init = memory_store_v2_->init(paths.memory_root());
  if (!m2init.ok) {
    last_memory_error_ = m2init.error;
    platform_.log("memory v2 init warning (" + paths.memory_root() + "): " + m2init.error);
  }
  const auto m2mig = memory_store_v2_->migrate_from_legacy_json(paths.memory_file);
  if (!m2mig.ok) {
    memory_migration_error_ = m2mig.error;
    last_memory_error_ = m2mig.error;
    platform_.log("memory v2 legacy migration warning: " + m2mig.error);
  }
  const auto m2schema = memory_store_v2_->schema_metadata();
  memory_migration_verified_ = m2schema.migration_verified;
  memory_migrated_from_v1_ = m2schema.migrated_from_v1;
  // Legacy writes are retired strictly when V2 schema verification succeeded
  // (fresh install or verified legacy migration). Even when false, OrbitApp
  // never mutates or deletes the original legacy file.
  legacy_writes_retired_ = m2schema.migration_verified;

  memory_retriever_ = std::make_unique<orbit::MemoryRetriever>(
      *memory_store_v2_, orbit::kDefaultMemoryCacheBudgetBytes);
  memory_ctx_builder_ = std::make_unique<orbit::MemoryContextBuilder>(
      memory_retriever_.get(), &resources_);
  orbit::register_memory_retriever_cleanup(resources_, *memory_retriever_);
  memory_config_ = orbit::MemoryContextConfig{};

  // Initialize ConversationManager with authoritative V2 store + context builder.
  conversation_ = std::make_unique<orbit::ConversationManager>(
      *memory_store_v2_, *game_notes_, config_.conversation_id, memory_ctx_builder_.get());
  conversation_->set_personality(config_.personality);
  conversation_->set_memory_context_config(memory_config_);
  conversation_->set_active_game_id(active_game_id_);
  std::string conv_load_err;
  if (!conversation_->load(conv_load_err)) {
    // Non-fatal: corrupt/unreadable persistent memory must never crash app startup.
    last_memory_error_ = conv_load_err;
    platform_.log("conversation load warning (v2): " + conv_load_err);
  }

  // Create HTTP transport + separate OpenAI-compatible providers for LocalPs5 loopback
  // and optional RemoteLanHost Android API (zero duplicate provider implementation).
  transport_ = std::make_unique<orbit::PosixHttpTransport>();
  llm_provider_ = std::make_unique<orbit::OpenAiHttpProvider>(*transport_, config_.provider);
  remote_provider_ = std::make_unique<orbit::OpenAiHttpProvider>(
      *transport_, orbit::build_remote_provider_config(config_.remote_host, remote_api_key_));
  offline_provider_ = std::make_unique<orbit::OfflineFallbackProvider>();

  // Phase 2.5E: initialize offline game knowledge store, retriever, importer, and
  // bounded context builder under <root>/knowledge. Non-fatal if unavailable so
  // normal chat always continues.
  knowledge_store_ = std::make_unique<orbit::FilesystemKnowledgeStore>();
  const auto kinit = knowledge_store_->init(paths.knowledge_root());
  if (!kinit.ok) {
    platform_.log("knowledge store init warning (" + paths.knowledge_root() + "): " + kinit.error);
  }
  knowledge_retriever_ = std::make_unique<orbit::Bm25KnowledgeRetriever>(*knowledge_store_);
  knowledge_importer_ = std::make_unique<orbit::KnowledgeImporter>(
      *knowledge_store_, knowledge_retriever_.get(), &resources_);
  knowledge_ctx_builder_ = std::make_unique<orbit::KnowledgeContextBuilder>(
      knowledge_store_.get(), knowledge_retriever_.get(), &resources_);
  orbit::register_knowledge_cache_cleanup(resources_, *knowledge_store_);
  orbit::register_knowledge_retriever_cleanup(resources_, *knowledge_retriever_);
  knowledge_config_ = orbit::KnowledgeContextConfig{};
  orbit::SpoilerLevel saved_spoiler = orbit::SpoilerLevel::None;
  if (!orbit::parse_spoiler_level(config_.knowledge_max_spoiler, saved_spoiler)) {
    saved_spoiler = orbit::SpoilerLevel::None;
    config_.knowledge_max_spoiler = "none";
  }
  knowledge_config_.max_spoiler_level = saved_spoiler;

  last_retrieved_refs_ = 0;
  last_retrieval_skipped_ = false;
  last_retrieval_reason_.clear();
  cached_inbox_validation_ = InboxValidationView{};
  cached_import_state_ = KnowledgeImportUiState{};
  knowledge_last_action_message_.clear();
  knowledge_last_action_error_ = false;
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  scan_knowledge_inbox_locked();

  // Wire replaceable local capture adapter targeting /data/ORBIT/captures/ and
  // hook ResourceManager cleanup callbacks into the rolling visual buffer.
  visual_buffer_.attach_resource_manager(&resources_);
  visual_adapter_ = std::make_shared<orbit::DirectoryVisualCaptureAdapter>(paths.capture_dir);
  photo_probe_.set_opt_in_enabled(false);
  vision_model_capable_.store(false);
  multimodal_ = std::make_unique<orbit::MultimodalInferenceAdapter>(
      *llm_provider_, resources_, scheduler_, visual_buffer_);
  multimodal_->set_pre_request_sync_callback([this](orbit::OpenAiHttpProvider& provider) {
    orbit::ProviderConfig live_cfg;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      live_cfg = config_.provider;
      live_cfg.api_key = runtime_api_key_;  // Strictly in-memory; never persisted.
    }
    provider.update_config(live_cfg);
  });
  resources_.register_cleanup_callback(
      "visual_context_buffer",
      [this](orbit::PressureLevel level, const std::string& /*reason*/) -> std::uint64_t {
        const std::size_t before = visual_buffer_.stats().total_bytes;
        if (level == orbit::PressureLevel::Critical) {
          scheduler_.cancel_active_background("critical_memory_pressure");
          visual_buffer_.on_pressure_level(level);
        } else {
          visual_buffer_.clear();
        }
        const std::size_t after = visual_buffer_.stats().total_bytes;
        return before > after ? static_cast<std::uint64_t>(before - after) : 0ull;
      });

  // Phase 2.4C/2.4D: configure central ObservationController using the single existing
  // llama-server-impl loopback slot via MultimodalInferenceAdapter.
  observation_.set_log_callback(
      [this](const std::string& category, const std::string& message) {
        platform_.log("obs[" + category + "]: " + message);
      });
  observation_.set_source_available(visual_adapter_ && visual_adapter_->is_available());
  observation_.set_vision_ready(false, "No compatible vision model/projector (mmproj) ready");
  observation_.set_analyze_callback(
      [this](const orbit::VisualFrame& frame,
             const std::shared_ptr<std::atomic<bool>>& cancel_flag,
             std::string& summary_out,
             std::string& error_out) -> bool {
        orbit::MultimodalInferenceAdapter* mm = nullptr;
        std::string sys_prompt;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          if (shutting_down_.load() || !multimodal_ || !conversation_ || !game_notes_) {
            error_out = "ORBIT shutting down";
            return false;
          }
          mm = multimodal_.get();
          // Phase 2.6C: background observation NEVER receives personal memories or game notes.
          sys_prompt = orbit::build_system_prompt(
              conversation_->personality(), {}, nullptr, false, false);
        }
        orbit::MultimodalPromptConfig mm_cfg;
        mm_cfg.max_frames = 1;
        mm_cfg.allow_text_only_fallback = false;
        const std::int64_t now_ms = frame.timestamp_ms > 0 ? frame.timestamp_ms : steady_now_ms();
        const auto res = mm->infer_background(
            sys_prompt, "Briefly describe any notable change in this frame.",
            frame, cancel_flag, mm_cfg, now_ms);
        if (res.response.ok && res.response.status.state == orbit::EndpointState::Connected &&
            res.response.error.empty()) {
          summary_out = truncate_for_log(res.response.text, 120);
          return true;
        }
        error_out = !res.diagnostics.reason.empty()
                        ? res.diagnostics.reason
                        : (!res.response.error.empty() ? res.response.error
                                                       : "Observation inference failed");
        return false;
      });

  // Phase 2.7F: wire portable VoiceCore, WhisperTranscriber, FliteTtsEngine, and
  // VoiceUiController strictly to the honest platform audio adapters. Zero model
  // load and zero audio capture happen at startup; voice output defaults to OFF.
  voice_core_ = std::make_unique<orbit::voice::VoiceCore>(
      resources_, orbit::voice::VoiceConfig{}, &platform_.audio_input());
  voice_stt_ = std::make_unique<orbit::voice::WhisperTranscriber>(
      resources_, orbit::voice::WhisperConfig{});
  voice_tts_ = std::make_unique<orbit::voice::FliteTtsEngine>(
      resources_, orbit::voice::TtsConfig{});
  voice_ui_ = std::make_unique<orbit::voice::VoiceUiController>(
      resources_, *voice_core_, *voice_stt_, *voice_tts_,
      &platform_.audio_input(), &platform_.audio_output());

  last_endpoint_status_ = orbit::EndpointStatus{};
  last_endpoint_status_.state = orbit::EndpointState::Disconnected;
  last_endpoint_status_.message = "Waiting for local llama-server runtime";
  set_status_banner_locked(
      config_.active_target_mode == orbit::ProviderTargetMode::RemoteLanHost
          ? (config_.remote_host.enabled ? "Remote host selected (not tested)"
                                         : "Remote host disabled")
          : "ORBIT core ready (waiting for local model)");

  refresh_snapshot_locked();
  initialized_.store(true);
  platform_.log("core initialized: backend=" +
                std::string(conversation_ ? conversation_->memory_backend_name() : "none") +
                " migration_verified=" + (memory_migration_verified_ ? "yes" : "no") +
                " legacy_writes_retired=" + (legacy_writes_retired_ ? "yes" : "no") +
                " active_provider=" + orbit::to_string(config_.active_target_mode) +
                " local_endpoint=127.0.0.1:" + std::to_string(server_port_) +
                "/v1 remote_enabled=" + (config_.remote_host.enabled ? "yes" : "no") +
                " remote_auth=" + remote_api_key_source_ +
                " memories=" + std::to_string(cached_memories_count_) +
                " messages=" + std::to_string(cached_messages_count_) +
                " games=" + std::to_string(cached_games_count_) +
                " tone=" + orbit::tone_to_string(config_.personality.tone));

  std::string status_err;
  if (!atomic_write_text(paths.status_file, write_status_report_locked(), status_err)) {
    platform_.log("status write warning: " + status_err);
  }
  return true;
}

void OrbitApp::sync_runtime_endpoint(std::uint16_t port,
                                     const std::string& loaded_model_hint,
                                     const std::string& runtime_api_key,
                                     bool server_serving) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) return;

  server_port_ = port;
  loaded_model_hint_ = loaded_model_hint;
  runtime_api_key_ = runtime_api_key;
  const bool was_serving = server_serving_.exchange(server_serving);

  config_.provider.host = "127.0.0.1";
  config_.provider.port = server_port_;
  config_.provider.path_prefix = "/v1";
  config_.provider.model.clear();  // Discover live server model ID via /v1/models.

  orbit::ProviderConfig live_cfg = config_.provider;
  live_cfg.api_key = runtime_api_key_;  // In-memory only.
  if (llm_provider_ && !busy_.load()) {
    llm_provider_->update_config(live_cfg);
  }

  if (server_serving) {
    last_endpoint_status_.state = orbit::EndpointState::Connected;
    last_endpoint_status_.active_model = !loaded_model_hint_.empty() ? loaded_model_hint_
                                       : discovered_model_;
    last_endpoint_status_.message = "Local llama-server ready on 127.0.0.1:" + std::to_string(server_port_);
    if (config_.active_target_mode == orbit::ProviderTargetMode::LocalPs5) {
      set_status_banner_locked("Local inference ready");
    }
    if (multimodal_) {
      auto cap = multimodal_->capability();
      cap.server_serving = true;
      if (!last_endpoint_status_.active_model.empty()) {
        cap.model_id = last_endpoint_status_.active_model;
      }
      cap.reason.clear();
      multimodal_->update_capability(cap);
    }
    if (!was_serving) {
      platform_.log("runtime endpoint ready: 127.0.0.1:" + std::to_string(server_port_) +
                    "/v1 model=" + (loaded_model_hint_.empty() ? "(auto)" : loaded_model_hint_) +
                    " auth=" + (runtime_api_key_.empty() ? "none" : "bearer-in-memory"));
    }
  } else {
    discovered_model_.clear();
    last_endpoint_status_.state = orbit::EndpointState::Disconnected;
    last_endpoint_status_.message = loaded_model_hint_.empty()
                                        ? "No local model loaded (offline fallback available)"
                                        : "Loading local model (" + loaded_model_hint_ + ")";
    if (config_.active_target_mode == orbit::ProviderTargetMode::LocalPs5) {
      set_status_banner_locked(last_endpoint_status_.message);
    }
    if (was_serving) {
      vision_model_capable_.store(false);
      if (llm_provider_) llm_provider_->set_vision_supported(false);
      if (multimodal_) {
        orbit::MultimodalCapability cap;
        cap.server_serving = false;
        cap.reason = "Local inference endpoint stopped";
        multimodal_->update_capability(cap);
      }
      observation_.set_vision_ready(false, "Local inference endpoint stopped");
      platform_.log("runtime endpoint offline; fallback recall active");
    }
  }
}

orbit::platform::InputAction OrbitApp::process_input() {
  if (!initialized_.load()) return orbit::platform::InputAction::None;
  const auto action = platform_.input().poll_action();
  return action;
}

orbit::SendTurnResult OrbitApp::ask_sync(const std::string& user_text,
                                         std::function<void(const std::string&)> on_delta) {
  orbit::SendTurnResult result;
  if (!initialized_.load() || shutting_down_.load()) {
    result.ok = false;
    result.error = "ORBIT core is not active";
    return result;
  }
  if (user_text.empty()) {
    result.ok = false;
    result.error = "Empty prompt";
    return result;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  emit_core_state(orbit::CoreState::Thinking);

  orbit::ConversationManager* conv = nullptr;
  orbit::IInferenceProvider* primary = nullptr;
  orbit::IInferenceProvider* fallback = nullptr;
  orbit::KnowledgeContextBuilder* kb_builder = nullptr;
  orbit::KnowledgeContextConfig kb_cfg;
  orbit::MemoryContextBuilder* mem_builder = nullptr;
  orbit::MemoryContextConfig mem_cfg;
  std::string auth_game_id;
  std::string active_game_id;
  std::string conv_id;
  bool auto_fallback = true;
  bool need_probe = false;
  bool use_remote = false;
  std::string remote_config_err;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_.load() || !conversation_ || !llm_provider_ || !remote_provider_ ||
        !offline_provider_) {
      result.ok = false;
      result.error = "ORBIT core shutting down";
      return result;
    }

    use_remote = (config_.active_target_mode == orbit::ProviderTargetMode::RemoteLanHost);
    if (use_remote) {
      if (!config_.remote_host.enabled) {
        remote_config_err = "Remote Android host is disabled (enable it in Settings -> Connectivity)";
      } else {
        std::string label;
        if (!orbit::build_remote_endpoint_label(config_.remote_host, label, &remote_config_err)) {
          if (remote_config_err.empty()) {
            remote_config_err = "Invalid remote host or port configuration";
          }
        }
      }
      if (!remote_config_err.empty()) {
        // Explicit remote failure: NEVER fall back silently to LocalPs5 or offline recall.
        result.ok = false;
        result.error = remote_config_err;
        result.provider_status.state = orbit::EndpointState::Disconnected;
        result.provider_status.message = remote_config_err;
        last_error_ = remote_config_err;
        remote_last_error_ = remote_config_err;
        remote_last_error_category_ = "invalid_config";
        remote_endpoint_status_ = result.provider_status;
        remote_status_message_ = remote_config_err;
        set_status_banner_locked("Remote host error: " + truncate_for_log(remote_config_err, 56));
        refresh_snapshot_locked();
        std::string status_err;
        atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
        emit_core_state(orbit::CoreState::Idle);
        return result;
      }
      // Snapshot-sync only if idle so in-flight remote calls are never mutated concurrently.
      if (!remote_provider_->is_request_in_flight()) {
        remote_provider_->update_config_if_idle(
            orbit::build_remote_provider_config(config_.remote_host, remote_api_key_));
      }
      primary = remote_provider_.get();
      fallback = nullptr;
      auto_fallback = false;
      need_probe = false;  // Never run model discovery per inference request.
      set_status_banner_locked("Thinking (remote)...");
    } else {
      orbit::ProviderConfig live_cfg = config_.provider;
      live_cfg.api_key = runtime_api_key_;
      llm_provider_->update_config(live_cfg);
      primary = server_serving_.load() ? static_cast<orbit::IInferenceProvider*>(llm_provider_.get())
                                       : static_cast<orbit::IInferenceProvider*>(offline_provider_.get());
      fallback = offline_provider_.get();
      auto_fallback = config_.provider.auto_fallback_offline;
      need_probe = server_serving_.load() && discovered_model_.empty();
      set_status_banner_locked("Thinking...");
    }

    conversation_->set_core_state(orbit::CoreState::Thinking);
    cached_core_state_ = orbit::CoreState::Thinking;
    active_prompt_ = user_text;
    streaming_text_.clear();
    last_error_.clear();
    conv = conversation_.get();
    kb_builder = knowledge_ctx_builder_.get();
    kb_cfg = knowledge_config_;
    mem_builder = memory_ctx_builder_.get();
    mem_cfg = memory_config_;
    // Phase 2.6C: OrbitApp::active_game_id_ is authoritative for strict game isolation.
    auth_game_id = active_game_id_;
    active_game_id = !active_game_id_.empty()
                         ? active_game_id_
                         : (game_notes_ && game_notes_->active_game() != nullptr
                                ? game_notes_->active_game()->id
                                : std::string());
    conv_id = config_.conversation_id;
  }

  // Retrieve bounded personal memory using OrbitApp::active_game_id_ strictly.
  orbit::MemoryContextResult mem_ctx;
  if (mem_builder != nullptr) {
    mem_ctx = mem_builder->build_for_query(auth_game_id, conv_id, user_text, mem_cfg);
  }

  // Retrieve bounded offline game knowledge for the active game only (unlocked; non-fatal).
  orbit::KnowledgeContextResult kb_ctx;
  if (kb_builder != nullptr) {
    kb_ctx = kb_builder->build_for_query(active_game_id, user_text, kb_cfg);
  }

  bool needs_gpu = false;
  std::string prompt_label = truncate_for_log(user_text, 40);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    needs_gpu = (!use_remote && primary != offline_provider_.get());
  }

  struct TicketGuard {
    orbit::InferenceScheduler* sched = nullptr;
    orbit::ScheduledTicket ticket;
    ~TicketGuard() {
      if (sched && ticket.resource_ticket_id != 0) {
        sched->release(ticket);
      }
    }
  } ticket_guard;

  if (needs_gpu) {
    // Interactive user requests always preempt background visual work on the single -np 1 slot.
    ticket_guard.ticket = scheduler_.acquire_interactive(prompt_label, true, 2000);
    if (!ticket_guard.ticket.allowed()) {
      platform_.log("resource scheduler rejected GPU inference: " + ticket_guard.ticket.reason);
      if (auto_fallback && fallback != nullptr) {
        primary = fallback;
        needs_gpu = false;
      } else {
        result.ok = false;
        result.error = ticket_guard.ticket.reason;
        std::lock_guard<std::mutex> lock(mutex_);
        active_prompt_.clear();
        streaming_text_.clear();
        last_error_ = result.error;
        if (conversation_) {
          conversation_->set_core_state(orbit::CoreState::Idle);
        }
        set_status_banner_locked("Deferred: " + truncate_for_log(result.error, 56));
        refresh_snapshot_locked();
        std::string status_err;
        atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
        emit_core_state(orbit::CoreState::Idle);
        return result;
      }
    } else {
      ticket_guard.sched = &scheduler_;
    }
  }

  // Probe /v1/models off the 60 Hz UI loop on the first turn after a model starts serving.
  if (need_probe && needs_gpu && llm_provider_) {
    const auto probed = llm_provider_->probe();
    std::lock_guard<std::mutex> lock(mutex_);
    last_endpoint_status_ = probed;
    if (probed.state == orbit::EndpointState::Connected) {
      discovered_model_ = llm_provider_->discovered_model();
    }
  }

  bool spoke = false;
  auto wrapped_delta = [&](const std::string& chunk) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      streaming_text_.append(chunk);
      if (!spoke) {
        cached_core_state_ = orbit::CoreState::Speaking;
        set_status_banner_locked("Responding...");
      }
    }
    if (!spoke) {
      spoke = true;
      emit_core_state(orbit::CoreState::Speaking);
    }
    if (on_delta) on_delta(chunk);
  };

  result = conv->send_user_message(user_text, *primary, fallback, auto_fallback, wrapped_delta,
                                   kb_builder != nullptr ? &kb_ctx : nullptr,
                                   mem_builder != nullptr ? &mem_ctx : nullptr);
  if (ticket_guard.sched != nullptr && ticket_guard.ticket.resource_ticket_id != 0) {
    ticket_guard.sched->release(ticket_guard.ticket);
  }
  const auto post_pressure = resources_.pressure_level();
  if (post_pressure == orbit::PressureLevel::Elevated ||
      post_pressure == orbit::PressureLevel::Critical) {
    resources_.run_cleanup("post_inference_pressure");
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    active_prompt_.clear();
    streaming_text_.clear();
    if (conversation_) {
      conversation_->set_core_state(orbit::CoreState::Idle);
    }
    if (use_remote) {
      if (remote_provider_) {
        const auto diag = remote_provider_->diagnostics();
        remote_last_error_category_ = diag.last_error_category;
        remote_last_error_ = orbit::OpenAiHttpProvider::redact_secret(
            diag.last_error_message, remote_api_key_);
        remote_last_latency_ms_ = diag.last_latency_ms;
        remote_last_http_status_ = diag.last_http_status;
        if (diag.last_usage_reported) {
          remote_last_prompt_tokens_ = diag.last_prompt_tokens;
          remote_last_completion_tokens_ = diag.last_completion_tokens;
          remote_last_total_tokens_ = diag.last_total_tokens;
          remote_last_usage_reported_ = true;
        }
        if (!diag.last_finish_reason.empty()) {
          remote_last_finish_reason_ = diag.last_finish_reason;
        }
      }
      remote_endpoint_status_ = result.provider_status;
    } else if (llm_provider_) {
      discovered_model_ = llm_provider_->discovered_model();
    }
    last_retrieved_refs_ = kb_ctx.has_context() ? kb_ctx.entries_included : 0;
    last_retrieval_skipped_ = kb_ctx.skipped;
    last_retrieval_reason_ = kb_ctx.reason;
    refresh_knowledge_status_locked();
    if (result.ok) {
      last_error_.clear();
      last_assistant_reply_ = result.assistant_message.content;
      if (use_remote) {
        remote_last_error_.clear();
        remote_last_error_category_ = "none";
        remote_status_message_ = "Connected";
        set_status_banner_locked("Android remote host replied");
      } else {
        last_endpoint_status_ = result.provider_status;
        if (result.assistant_message.is_fallback) {
          set_status_banner_locked("Offline fallback replied");
        } else {
          set_status_banner_locked("Local model replied");
        }
        if (!server_serving_.load() && primary == offline_provider_.get()) {
          // Make fallback labeling explicit even when offline provider acted as primary.
          last_endpoint_status_.state = orbit::EndpointState::Disconnected;
          last_endpoint_status_.message = "Served by offline recall (no local model loaded)";
        }
      }
    } else {
      const std::string safe_err = use_remote
                                       ? orbit::OpenAiHttpProvider::redact_secret(
                                             result.error, remote_api_key_)
                                       : orbit::OpenAiHttpProvider::redact_secret(
                                             result.error, runtime_api_key_);
      last_error_ = safe_err;
      result.error = safe_err;
      if (use_remote) {
        remote_last_error_ = safe_err;
        remote_status_message_ = safe_err;
        set_status_banner_locked("Remote host error: " + truncate_for_log(safe_err, 56));
      } else {
        last_endpoint_status_ = result.provider_status;
        set_status_banner_locked("Inference error: " + truncate_for_log(safe_err, 64));
      }
    }
    if (result.storage_warning) {
      last_memory_error_ = result.storage_error;
      platform_.log("memory v2 storage warning during turn: " + result.storage_error);
    }
    refresh_snapshot_locked();
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }

  emit_core_state(orbit::CoreState::Idle);

  // Phase 2.7F: opt-in spoken response via ITextToSpeech + IAudioOutput.
  // Skips immediately with zero TTS init when disabled, unsupported, or unavailable.
  // Never affects manual text-chat completion or error state.
  if (result.ok && !shutting_down_.load()) {
    orbit::voice::VoiceUiController* vui = nullptr;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      vui = voice_ui_.get();
    }
    if (vui != nullptr && vui->is_voice_output_enabled()) {
      std::string tts_err;
      if (!vui->speak_text(result.assistant_message.content, /*async=*/true, &tts_err) &&
          !tts_err.empty()) {
        platform_.log("voice tts skipped: " + tts_err);
      }
    }
  }

  if (result.ok) {
    platform_.log("ask ok: provider=" + result.assistant_message.provider_id +
                  " model=" + (result.assistant_message.model_id.empty() ? "(none)" : result.assistant_message.model_id) +
                  " fallback=" + (result.assistant_message.is_fallback ? "yes" : "no") +
                  " reply=\"" + truncate_for_log(result.assistant_message.content, 160) + "\"");
  } else {
    platform_.log("ask failed: " + result.error);
  }
  return result;
}

bool OrbitApp::submit_ask_async(const std::string& user_text, std::string* rejected_reason) {
  if (!initialized_.load() || shutting_down_.load()) {
    if (rejected_reason) *rejected_reason = "ORBIT core is not active";
    return false;
  }
  if (user_text.empty()) {
    if (rejected_reason) *rejected_reason = "Empty prompt";
    return false;
  }

  // Reap a previously finished worker before starting a new one.
  if (!busy_.load() && worker_active_.load()) {
    join_worker_if_needed();
  }

  bool expected = false;
  if (!busy_.compare_exchange_strong(expected, true)) {
    if (rejected_reason) *rejected_reason = "ORBIT is already answering a request";
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    active_prompt_ = user_text;
    streaming_text_.clear();
    cached_core_state_ = orbit::CoreState::Thinking;
    set_status_banner_locked("Thinking...");
  }

  join_worker_if_needed();
  worker_ = std::make_unique<WorkerState>();
  worker_active_.store(true);

  const bool started = worker_->start([this, user_text]() {
    const auto res = ask_sync(user_text);
    const bool is_remote = (provider_mode() == orbit::ProviderTargetMode::RemoteLanHost);
    if (res.ok) {
      platform_.notify(is_remote ? "ORBIT (remote): reply ready"
                                 : (res.assistant_message.is_fallback
                                        ? "ORBIT (offline): reply ready"
                                        : "ORBIT: reply ready"));
    } else {
      platform_.notify(is_remote ? "ORBIT (remote): request failed, see app.log"
                                 : "ORBIT: request failed, see app.log");
    }
    busy_.store(false);
  });

  if (!started) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      active_prompt_.clear();
      streaming_text_.clear();
      cached_core_state_ = orbit::CoreState::Idle;
    }
    worker_active_.store(false);
    busy_.store(false);
    worker_.reset();
    if (rejected_reason) *rejected_reason = "Failed to spawn ORBIT worker thread";
    return false;
  }
  return true;
}

bool OrbitApp::remember(const std::string& text,
                        const std::string& category,
                        bool pinned,
                        std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  error_out.clear();
  if (!initialized_.load() || !conversation_ || !memory_store_v2_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  const bool wants_game = (category == "game");
  if (wants_game && (active_game_id_.empty() || !orbit::is_valid_game_id(active_game_id_))) {
    error_out = "Cannot save game-scoped memory: no active game selected";
    last_memory_error_ = error_out;
    platform_.log("memory v2 save rejected (invalid_game_id): " + error_out);
    return false;
  }
  const orbit::MemoryScope scope =
      wants_game ? orbit::MemoryScope::Game : orbit::MemoryScope::General;
  const std::string target_game = wants_game ? active_game_id_ : std::string();

  const orbit::MemoryResult mres = conversation_->add_memory_v2(
      text, category, pinned, scope, target_game, orbit::MemorySource::UserExplicit, nullptr);
  if (!mres.ok) {
    last_memory_error_ = mres.error;
    error_out = mres.error;
    platform_.log("memory v2 save failed (" +
                  std::string(orbit::to_string(mres.status)) + "): " + mres.error);
    return false;
  }
  last_memory_error_.clear();
  refresh_snapshot_locked();
  platform_.log("memory saved v2 (" + std::string(orbit::to_string(scope)) +
                "/" + category + "): \"" + truncate_for_log(text, 96) + "\"");
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  return true;
}

bool OrbitApp::forget_memory(const std::string& id, std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  error_out.clear();
  if (!initialized_.load() || !conversation_ || !memory_store_v2_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  const orbit::MemoryResult mres = conversation_->delete_memory_v2(id, active_game_id_);
  if (!mres.ok) {
    last_memory_error_ = mres.error;
    error_out = mres.error;
    platform_.log("memory v2 delete failed (" +
                  std::string(orbit::to_string(mres.status)) + "): " + mres.error);
    return false;
  }
  last_memory_error_.clear();
  refresh_snapshot_locked();
  platform_.log("memory deleted v2: id=" + id);
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  return true;
}

bool OrbitApp::set_active_game(const std::string& id_or_title, std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !game_notes_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }

  std::string target_id;
  std::string target_title;
  bool in_game_notes = false;

  if (const auto* g = game_notes_->find_game(id_or_title); g != nullptr) {
    target_id = g->id;
    target_title = g->title;
    in_game_notes = true;
  } else {
    for (const auto& gp : game_notes_->games()) {
      if (gp.title == id_or_title) {
        target_id = gp.id;
        target_title = gp.title;
        in_game_notes = true;
        break;
      }
    }
  }

  if (target_id.empty() && knowledge_store_) {
    std::vector<orbit::KnowledgeRegistryEntry> games;
    if (knowledge_store_->list_games(games).ok) {
      for (const auto& entry : games) {
        if (entry.game_id == id_or_title || entry.display_name == id_or_title) {
          target_id = entry.game_id;
          target_title = entry.display_name.empty() ? entry.game_id : entry.display_name;
          break;
        }
      }
    }
  }

  if (target_id.empty()) {
    error_out = "Game profile not found: " + id_or_title;
    return false;
  }

  const bool changed = (active_game_id_ != target_id);
  active_game_id_ = target_id;
  if (in_game_notes) {
    game_notes_->set_active_game(target_id);
  } else {
    // Avoid leaving game_notes_ pointing at a different stale game when activating
    // a knowledge-only imported pack.
    game_notes_->clear_active_game();
  }
  cached_active_game_title_ = target_title;

  if (conversation_) {
    conversation_->set_active_game_id(active_game_id_);
  }
  if (changed && knowledge_retriever_) {
    // Unload prior game's index so stale cross-game results can never surface.
    // The new game's index loads lazily on demand without violating memory pressure limits.
    knowledge_retriever_->clear_active_game();
  }
  last_retrieved_refs_ = 0;
  last_retrieval_skipped_ = false;
  last_retrieval_reason_.clear();
  set_knowledge_action_message_locked("Active game: " + target_title, false);
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  refresh_snapshot_locked();
  return true;
}

bool OrbitApp::clear_active_game(std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !game_notes_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  active_game_id_.clear();
  game_notes_->clear_active_game();
  cached_active_game_title_.clear();
  if (conversation_) {
    conversation_->set_active_game_id({});
  }
  if (knowledge_retriever_) {
    knowledge_retriever_->clear_active_game();
  }
  last_retrieved_refs_ = 0;
  last_retrieval_skipped_ = false;
  last_retrieval_reason_.clear();
  set_knowledge_action_message_locked("Active game cleared", false);
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  refresh_snapshot_locked();
  return true;
}

bool OrbitApp::set_tone(const std::string& tone_name, std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !conversation_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  orbit::TonePreset parsed{};
  if (!orbit::parse_tone_preset(tone_name, parsed)) {
    error_out = "Unknown tone preset: " + tone_name;
    return false;
  }
  config_.personality.tone = parsed;
  conversation_->set_personality(config_.personality);
  refresh_snapshot_locked();
  const bool ok = save_config_without_secret_locked(error_out);
  if (ok) {
    platform_.log("tone updated: " + std::string(orbit::tone_to_string(parsed)));
  }
  return ok;
}

std::string OrbitApp::tone() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return orbit::tone_to_string(config_.personality.tone);
}

orbit::platform::UiFrameModel OrbitApp::build_frame_model() const {
  std::lock_guard<std::mutex> lock(mutex_);
  orbit::platform::UiFrameModel model;
  model.endpoint_label = "127.0.0.1:" + std::to_string(server_port_) + "/v1";
  model.endpoint_state = last_endpoint_status_.state;
  model.status_banner = status_banner_;
  model.active_model = !discovered_model_.empty() ? discovered_model_ : loaded_model_hint_;
  model.active_game_title = cached_active_game_title_;
  model.core_state = cached_core_state_;
  model.visible_messages = cached_visible_messages_;
  return model;
}

OrbitUiSnapshot OrbitApp::ui_snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  OrbitUiSnapshot snap;
  snap.initialized = initialized_.load();
  snap.busy = busy_.load();
  snap.server_serving = server_serving_.load();
  snap.core_state = cached_core_state_;
  snap.endpoint_state = last_endpoint_status_.state;
  snap.endpoint_label = "127.0.0.1:" + std::to_string(server_port_) + "/v1";
  snap.active_model = !discovered_model_.empty() ? discovered_model_ : loaded_model_hint_;
  snap.tone = orbit::tone_to_string(config_.personality.tone);
  snap.backend_name = conversation_ ? conversation_->memory_backend_name() : "none";
  snap.status_banner = status_banner_;
  snap.last_error = last_error_;
  snap.active_prompt = active_prompt_;
  snap.streaming_text = streaming_text_;
  snap.active_game_id = active_game_id_;
  snap.active_game_title = cached_active_game_title_;
  snap.games_count = cached_games_count_;
  snap.messages_count = cached_messages_count_;
  snap.visible_messages = cached_visible_messages_;
  snap.memories = cached_memories_;
  const auto vst = visual_buffer_.stats();
  snap.visual_mode = vst.mode;
  snap.visual_pressure_suspended = vst.pressure_suspended;
  snap.vision_model_ready = server_serving_.load() && vision_model_capable_.load();
  snap.lan_ingest_running = lan_ingest_.is_running();
  snap.photo_probe_opt_in = photo_probe_.opt_in_enabled();
  snap.visual_frame_count = vst.frame_count;
  snap.visual_total_bytes = vst.total_bytes;
  snap.visual_source_name =
      visual_adapter_ ? visual_adapter_->name() : std::string("none");
  const auto ost = observation_.stats();
  snap.observation_state = ost.state;
  snap.observation_memory_limited = ost.memory_limited;
  snap.observation_elevated_pressure = ost.elevated_pressure;
  snap.observation_configured_interval_ms = ost.configured_interval_ms;
  snap.observation_effective_interval_ms = ost.effective_interval_ms;
  snap.observation_frames_received = ost.frames_received;
  snap.observation_frames_processed = ost.frames_processed;
  snap.observation_frames_deduplicated = ost.frames_deduplicated;
  snap.observation_scene_changes = ost.scene_changes_detected;
  snap.observation_event_candidates = ost.event_candidates_count;
  snap.observation_last_received_ms = ost.last_received_timestamp_ms;
  snap.observation_last_processed_ms = ost.last_processed_timestamp_ms;
  snap.observation_reason = ost.status_reason;
  if (multimodal_) {
    const auto cap = multimodal_->capability();
    const auto agg = multimodal_->aggregate_diagnostics();
    snap.projector_loaded = cap.projector_loaded;
    snap.projector_id = cap.projector_id;
    snap.vision_status_reason = cap.reason;
    snap.multimodal_requests = agg.multimodal_requests;
    snap.multimodal_fallbacks = agg.text_only_fallbacks;
    snap.multimodal_cancelled = agg.cancelled_requests;
  }
  snap.active_game_knowledge_status = cached_knowledge_status_;
  snap.knowledge_entry_count = cached_knowledge_entry_count_;
  snap.last_retrieved_refs = last_retrieved_refs_;
  snap.last_retrieval_skipped = last_retrieval_skipped_;
  snap.last_retrieval_reason = last_retrieval_reason_;
  snap.library_games = cached_library_games_;
  snap.inbox_packs = cached_inbox_packs_;
  snap.inbox_validation = cached_inbox_validation_;
  snap.knowledge_import = cached_import_state_;
  snap.knowledge_spoiler_level = knowledge_config_.max_spoiler_level;
  snap.knowledge_inbox_dir = platform_.paths().knowledge_inbox_dir();
  snap.knowledge_last_action_message = knowledge_last_action_message_;
  snap.knowledge_last_action_error = knowledge_last_action_error_;
  snap.memory_v2_authoritative = (conversation_ && conversation_->is_v2_authoritative());
  snap.memory_only_mode = (memory_store_v2_ && memory_store_v2_->is_memory_only_mode());
  snap.memory_migration_verified = memory_migration_verified_;
  snap.memory_migrated_from_v1 = memory_migrated_from_v1_;
  snap.legacy_writes_retired = legacy_writes_retired_;
  snap.memory_migration_error = memory_migration_error_;
  snap.last_memory_error = last_memory_error_;
  snap.memory_overview = cached_memory_overview_;
  snap.memory_diagnostics = cached_memory_diagnostics_;
  snap.memory_last_action_message = memory_last_action_message_;
  snap.memory_last_action_status = memory_last_action_status_;
  snap.memory_op_in_progress = memory_op_in_progress_.load();
  if (voice_ui_) {
    snap.voice = voice_ui_->snapshot();
  }
  snap.active_provider_mode = config_.active_target_mode;
  snap.remote_enabled = config_.remote_host.enabled;
  snap.remote_host = config_.remote_host.host;
  snap.remote_port = config_.remote_host.port;
  snap.remote_path_prefix = config_.remote_host.path_prefix;
  if (!orbit::build_remote_endpoint_label(config_.remote_host, snap.remote_endpoint_label)) {
    snap.remote_endpoint_label.clear();
  }
  snap.remote_model = config_.remote_host.model;
  snap.remote_discovered_model = remote_discovered_model_;
  snap.remote_discovered_models = remote_discovered_models_;
  snap.remote_api_key_configured = !remote_api_key_.empty();
  snap.remote_api_key_source = remote_api_key_source_;
  snap.remote_endpoint_state = remote_endpoint_status_.state;
  snap.remote_status_message = remote_status_message_;
  snap.remote_op_in_flight = remote_op_active_.load();
  snap.remote_request_in_flight = remote_provider_ && remote_provider_->is_request_in_flight();
  snap.remote_last_test_ok = remote_last_test_ok_;
  snap.remote_last_test_ms = remote_last_test_ms_;
  snap.remote_last_error_category = remote_last_error_category_;
  snap.remote_last_error = remote_last_error_;
  snap.remote_last_latency_ms = remote_last_latency_ms_;
  snap.remote_last_http_status = remote_last_http_status_;
  snap.remote_last_prompt_tokens = remote_last_prompt_tokens_;
  snap.remote_last_completion_tokens = remote_last_completion_tokens_;
  snap.remote_last_total_tokens = remote_last_total_tokens_;
  snap.remote_last_usage_reported = remote_last_usage_reported_;
  snap.remote_last_finish_reason = remote_last_finish_reason_;
  snap.remote_cancel_verified = false;
  return snap;
}

std::string OrbitApp::status_summary() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::string remote_ep;
  if (!orbit::build_remote_endpoint_label(config_.remote_host, remote_ep)) {
    remote_ep = "(unconfigured)";
  }
  std::ostringstream oss;
  oss << "init=" << (initialized_.load() ? "yes" : "no")
      << " active_provider=" << orbit::to_string(config_.active_target_mode)
      << " serving=" << (server_serving_.load() ? "yes" : "no")
      << " busy=" << (busy_.load() ? "yes" : "no")
      << " endpoint=127.0.0.1:" << server_port_ << "/v1"
      << " state=" << orbit::to_string(last_endpoint_status_.state)
      << " model=" << (loaded_model_hint_.empty() ? "(none)" : loaded_model_hint_)
      << " remote_enabled=" << (config_.remote_host.enabled ? "yes" : "no")
      << " remote_endpoint=" << remote_ep
      << " remote_state=" << orbit::to_string(remote_endpoint_status_.state)
      << " remote_model="
      << (!config_.remote_host.model.empty()
              ? config_.remote_host.model
              : (remote_discovered_model_.empty() ? "(auto)" : remote_discovered_model_))
      << " remote_auth=" << remote_api_key_source_
      << " remote_err=" << remote_last_error_category_
      << " remote_cancel_verified=no"
      << " tone=" << orbit::tone_to_string(config_.personality.tone)
      << " memories=" << cached_memories_count_
      << " messages=" << cached_messages_count_
      << " games=" << cached_games_count_
      << " backend=" << (conversation_ ? conversation_->memory_backend_name() : "none")
      << " mem_migrated=" << (memory_migration_verified_ ? "yes" : "no")
      << " legacy_retired=" << (legacy_writes_retired_ ? "yes" : "no")
      << " visual=" << orbit::to_string(visual_buffer_.mode())
      << " obs=" << orbit::to_string(observation_.state())
      << " vframes=" << visual_buffer_.stats().frame_count
      << " " << resources_.status_line();
  return oss.str();
}

orbit::PressureLevel OrbitApp::update_memory_snapshot(const orbit::MemorySnapshot& snapshot) {
  const auto prev = resources_.pressure_level();
  const auto next = resources_.update_memory_snapshot(snapshot);
  if (next == orbit::PressureLevel::Critical) {
    scheduler_.cancel_active_background("critical_memory_pressure");
  }
  observation_.on_pressure_level(next);
  if (next != prev && initialized_.load()) {
    platform_.log("resource pressure transition: " + std::string(orbit::to_string(prev)) +
                  " -> " + orbit::to_string(next) + " (" + resources_.status_line() + ")");
  }
  return next;
}

void OrbitApp::set_model_vision_capable(bool capable) {
  orbit::MultimodalCapability cap;
  cap.server_serving = server_serving_.load();
  cap.vision_model_loaded = capable;
  cap.projector_loaded = capable;
  cap.architecture_supported = true;
  cap.image_input_supported = capable;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cap.model_id = !discovered_model_.empty() ? discovered_model_ : loaded_model_hint_;
  }
  cap.reason = capable ? "Vision model ready"
                       : "No compatible vision model/projector (mmproj) ready";
  set_multimodal_capability(cap);
}

void OrbitApp::set_multimodal_capability(const orbit::MultimodalCapability& cap) {
  const bool ready = cap.is_vision_ready();
  std::string reason;
  vision_model_capable_.store(ready);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (llm_provider_) {
      llm_provider_->set_vision_supported(ready);
    }
    if (multimodal_) {
      multimodal_->update_capability(cap);
      reason = multimodal_->capability().reason;
    } else {
      reason = orbit::MultimodalCapability::derive_reason(cap);
    }
  }
  observation_.set_vision_ready(ready, reason);
}

orbit::MultimodalCapability OrbitApp::multimodal_capability() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (multimodal_) return multimodal_->capability();
  return orbit::MultimodalCapability{};
}

std::string OrbitApp::multimodal_diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (multimodal_) return multimodal_->diagnostics_report();
  return "ORBIT Multimodal Inference Diagnostics\nvision_model_available: no\n";
}

orbit::MultimodalAggregateDiagnostics OrbitApp::multimodal_aggregate_diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (multimodal_) return multimodal_->aggregate_diagnostics();
  return orbit::MultimodalAggregateDiagnostics{};
}

orbit::MultimodalInferenceAdapter& OrbitApp::multimodal_adapter() {
  return *multimodal_;
}

const orbit::MultimodalInferenceAdapter& OrbitApp::multimodal_adapter() const {
  return *multimodal_;
}

void OrbitApp::set_visual_adapter(std::unique_ptr<orbit::IVisualInputAdapter> adapter) {
  bool source_ok = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    visual_adapter_ = std::shared_ptr<orbit::IVisualInputAdapter>(std::move(adapter));
    source_ok = (visual_adapter_ && visual_adapter_->is_available()) || lan_ingest_.is_running();
  }
  observation_.set_source_available(source_ok);
}

bool OrbitApp::start_observation(std::string* reason_out) {
  const bool has_source =
      (visual_adapter_ && visual_adapter_->is_available()) || lan_ingest_.is_running();
  observation_.set_source_available(has_source);
  observation_.set_vision_ready(server_serving_.load() && vision_model_capable_.load());
  return observation_.start(reason_out);
}

void OrbitApp::pause_observation() {
  observation_.pause();
}

bool OrbitApp::resume_observation(std::string* reason_out) {
  return observation_.resume(reason_out);
}

void OrbitApp::stop_observation() {
  observation_.stop();
}

void OrbitApp::set_observation_interval_ms(std::uint32_t interval_ms) {
  observation_.set_sample_interval_ms(interval_ms);
}

void OrbitApp::enable_visual_input() {
  visual_buffer_.enable();
  platform_.log("visual input enabled");
}

void OrbitApp::pause_visual_input() {
  scheduler_.cancel_active_background("visual_paused");
  visual_buffer_.pause();
  platform_.log("visual input paused");
}

void OrbitApp::resume_visual_input() {
  visual_buffer_.resume();
  platform_.log("visual input resumed");
}

void OrbitApp::clear_visual_input() {
  visual_buffer_.clear();
  platform_.log("visual input buffer cleared");
}

void OrbitApp::disable_visual_input() {
  scheduler_.cancel_active_background("visual_disabled");
  visual_buffer_.disable();
  platform_.log("visual input disabled and buffers released");
}

bool OrbitApp::poll_visual_input(std::string* status_out) {
  if (!initialized_.load() || shutting_down_.load()) {
    if (status_out) *status_out = "ORBIT core is not active";
    return false;
  }
  if (visual_buffer_.mode() != orbit::VisualBufferMode::Active) {
    if (status_out) *status_out = "Visual input is not active";
    return false;
  }
  if (visual_buffer_.is_pressure_suspended() ||
      resources_.pressure_level() == orbit::PressureLevel::Critical) {
    if (status_out) *status_out = "Suspended under critical memory pressure";
    return false;
  }
  std::shared_ptr<orbit::IVisualInputAdapter> adapter;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    adapter = visual_adapter_;
  }
  if (!adapter) {
    if (status_out) *status_out = "No visual input adapter configured";
    return false;
  }
  auto poll = adapter->poll_next_frame(&resources_);
  if (!poll.has_frame) {
    if (!poll.error.empty()) {
      observation_.record_frame_rejected(poll.error);
    }
    if (status_out) *status_out = !poll.error.empty() ? poll.error : poll.status;
    return false;
  }
  std::string reason;
  bool pushed = false;
  if (observation_.state() != orbit::ObservationState::Disabled) {
    pushed = observation_.notify_frame_received(std::move(poll.frame), &reason);
  } else {
    pushed = visual_buffer_.push(std::move(poll.frame), &reason);
  }
  if (status_out) *status_out = pushed ? poll.status : reason;
  return pushed;
}

bool OrbitApp::start_lan_frame_ingest(std::uint16_t port,
                                      const std::string& auth_token,
                                      std::string& error_out,
                                      const std::string& bind_host,
                                      std::uint16_t* bound_port_out) {
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  orbit::LanFrameIngestConfig cfg;
  cfg.bind_host = bind_host;
  cfg.port = port;
  cfg.capture_dir = platform_.paths().capture_dir;
  cfg.auth_token = auth_token;
  const bool ok = lan_ingest_.start(
      cfg,
      [this](orbit::VisualFrame&& frame) {
        if (observation_.state() != orbit::ObservationState::Disabled) {
          std::string reason;
          observation_.notify_frame_received(std::move(frame), &reason);
        } else if (visual_buffer_.mode() == orbit::VisualBufferMode::Active) {
          std::string reason;
          visual_buffer_.push(std::move(frame), &reason);
        }
      },
      error_out);
  if (ok) {
    observation_.set_source_available(true);
    if (bound_port_out) *bound_port_out = lan_ingest_.bound_port();
    platform_.log("LAN frame ingest started on " + bind_host + ":" +
                  std::to_string(lan_ingest_.bound_port()) + " (Bearer auth required)");
  }
  return ok;
}

bool OrbitApp::rotate_lan_ingest_token(std::string& error_out) {
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  std::string new_token;
  if (!orbit::LanFrameIngestServer::generate_secure_auth_token(new_token, error_out)) {
    return false;
  }
  std::string token_path;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    token_path = platform_.paths().ingest_token_file;
  }
  if (!orbit::LanFrameIngestServer::save_auth_token_file(token_path, new_token, error_out)) {
    std::fill(new_token.begin(), new_token.end(), '\0');
    return false;
  }
  const bool ok = lan_ingest_.rotate_auth_token(new_token, error_out);
  std::fill(new_token.begin(), new_token.end(), '\0');
  if (ok) {
    platform_.log("LAN frame ingest token rotated (value redacted)");
  }
  return ok;
}

void OrbitApp::invalidate_lan_ingest_token() {
  lan_ingest_.invalidate_auth_token();
  std::string token_path;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    token_path = platform_.paths().ingest_token_file;
  }
  if (!token_path.empty()) {
    std::remove(token_path.c_str());
  }
  platform_.log("LAN frame ingest token invalidated");
}

void OrbitApp::stop_lan_frame_ingest() {
  if (lan_ingest_.is_running()) {
    lan_ingest_.stop();
    platform_.log("LAN frame ingest stopped");
  }
}

void OrbitApp::set_photo_probe_opt_in(bool enabled) {
  photo_probe_.set_opt_in_enabled(enabled);
  platform_.log(std::string("experimental photo-library probe opt-in: ") +
                (enabled ? "enabled (read-only)" : "disabled"));
}

orbit::PhotoProbeResult OrbitApp::probe_photo_library_read_only() const {
  return photo_probe_.probe_read_only();
}

orbit::MultimodalInferenceResult OrbitApp::ask_with_visual_context_full(
    const std::string& user_text,
    const orbit::MultimodalPromptConfig& cfg,
    std::int64_t now_ms,
    std::function<void(const std::string&)> on_delta,
    const std::vector<orbit::VisualFrame>* explicit_frames,
    const std::shared_ptr<std::atomic<bool>>& external_cancel) {
  orbit::MultimodalInferenceResult result;
  result.response.provider_id = "openai-http";
  if (!initialized_.load() || shutting_down_.load()) {
    result.diagnostics.failed = true;
    result.diagnostics.reason = "ORBIT core is not active";
    result.response.status.state = orbit::EndpointState::Disconnected;
    result.response.error = result.diagnostics.reason;
    return result;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  orbit::MultimodalInferenceAdapter* mm = nullptr;
  orbit::KnowledgeContextBuilder* kb_builder = nullptr;
  orbit::KnowledgeContextConfig kb_cfg;
  orbit::MemoryContextBuilder* mem_builder = nullptr;
  orbit::MemoryContextConfig mem_cfg;
  std::string auth_game_id;
  std::string active_game_id;
  std::string conv_id;
  std::string sys_prompt;
  std::vector<orbit::ChatMessage> history;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_.load() || !conversation_ || !multimodal_ || !game_notes_) {
      result.diagnostics.failed = true;
      result.diagnostics.reason = "ORBIT core shutting down";
      result.response.status.state = orbit::EndpointState::Disconnected;
      result.response.error = result.diagnostics.reason;
      return result;
    }
    mm = multimodal_.get();
    kb_builder = knowledge_ctx_builder_.get();
    kb_cfg = knowledge_config_;
    mem_builder = memory_ctx_builder_.get();
    mem_cfg = memory_config_;
    // Phase 2.6C: OrbitApp::active_game_id_ is authoritative for strict game isolation.
    auth_game_id = active_game_id_;
    active_game_id = !active_game_id_.empty()
                         ? active_game_id_
                         : (game_notes_ && game_notes_->active_game() != nullptr
                                ? game_notes_->active_game()->id
                                : std::string());
    conv_id = config_.conversation_id;
    // Strictly static text-only system prompt + text-only history preserves patch 0104 prefix KV cache.
    sys_prompt = orbit::build_system_prompt(
        conversation_->personality(), {}, nullptr, false, false);
    history = conversation_->build_context_window();
  }

  // Retrieve bounded personal memory using OrbitApp::active_game_id_ strictly.
  orbit::MemoryContextResult mem_ctx;
  if (mem_builder != nullptr) {
    mem_ctx = mem_builder->build_for_query(auth_game_id, conv_id, user_text, mem_cfg,
                                           now_ms, external_cancel);
  }

  // Retrieve bounded offline game knowledge for the active game so visual + memory + knowledge
  // contexts coexist strictly in the trailing user turn (never in system prompt or history).
  orbit::KnowledgeContextResult kb_ctx;
  if (kb_builder != nullptr) {
    kb_ctx = kb_builder->build_for_query(active_game_id, user_text, kb_cfg, external_cancel);
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    last_retrieved_refs_ = kb_ctx.has_context() ? kb_ctx.entries_included : 0;
    last_retrieval_skipped_ = kb_ctx.skipped;
    last_retrieval_reason_ = kb_ctx.reason;
    refresh_knowledge_status_locked();
  }

  const std::int64_t effective_now = now_ms > 0 ? now_ms : steady_now_ms();
  return mm->infer_interactive(sys_prompt, history, user_text, cfg, effective_now,
                               std::move(on_delta), explicit_frames, external_cancel,
                               kb_ctx.has_context() ? kb_ctx.formatted_block : std::string(),
                               mem_ctx.has_context() ? mem_ctx.formatted_block : std::string());
}

orbit::InferenceResponse OrbitApp::ask_with_visual_context_sync(
    const std::string& user_text,
    std::size_t max_frames,
    std::function<void(const std::string&)> on_delta) {
  orbit::InferenceResponse resp;
  resp.provider_id = "openai-http";
  if (!initialized_.load() || shutting_down_.load()) {
    resp.status.state = orbit::EndpointState::Disconnected;
    resp.error = "ORBIT core is not active";
    return resp;
  }
  if (!server_serving_.load() || !vision_model_capable_.load()) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error =
        "Multimodal input unavailable: no compatible vision model/projector (mmproj) is loaded";
    return resp;
  }
  if (visual_buffer_.snapshot_latest(max_frames).empty()) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error = "No visual frames available in buffer";
    return resp;
  }
  orbit::MultimodalPromptConfig cfg;
  cfg.max_frames = max_frames;
  cfg.allow_text_only_fallback = false;
  return ask_with_visual_context_full(user_text, cfg, 0, std::move(on_delta)).response;
}

orbit::InferenceResponse OrbitApp::run_background_visual_check_sync(
    const std::string& prompt,
    std::size_t max_frames) {
  orbit::InferenceResponse resp;
  resp.provider_id = "openai-http";
  if (!initialized_.load() || shutting_down_.load()) {
    resp.status.state = orbit::EndpointState::Disconnected;
    resp.error = "ORBIT core is not active";
    return resp;
  }
  if (visual_buffer_.mode() != orbit::VisualBufferMode::Active) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error = "Background visual observation is paused or disabled";
    return resp;
  }
  if (resources_.pressure_level() == orbit::PressureLevel::Critical ||
      visual_buffer_.is_pressure_suspended()) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error = "Background visual processing disabled under critical memory pressure";
    return resp;
  }
  if (!server_serving_.load() || !vision_model_capable_.load()) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error =
        "Multimodal input unavailable: no compatible vision model/projector (mmproj) is loaded";
    return resp;
  }
  const auto frames = visual_buffer_.snapshot_latest(max_frames > 0 ? 1 : 0);
  if (frames.empty()) {
    resp.status.state = orbit::EndpointState::ModelUnavailable;
    resp.error = "No visual frames available for background check";
    return resp;
  }

  auto ticket = scheduler_.try_acquire_background("bg_visual_check", true);
  if (!ticket.allowed()) {
    resp.status.state = orbit::EndpointState::Disconnected;
    resp.error = ticket.reason;
    return resp;
  }

  orbit::MultimodalInferenceAdapter* mm = nullptr;
  std::string sys_prompt;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!conversation_ || !multimodal_ || !game_notes_) {
      scheduler_.release(ticket);
      resp.error = "ORBIT core shutting down";
      return resp;
    }
    mm = multimodal_.get();
    // Phase 2.6C: background visual checks NEVER receive personal memories or game notes.
    sys_prompt = orbit::build_system_prompt(
        conversation_->personality(), {}, nullptr, false, false);
  }

  orbit::MultimodalPromptConfig cfg;
  cfg.max_frames = 1;
  cfg.allow_text_only_fallback = false;
  const std::int64_t now_ms = frames.back().timestamp_ms > 0 ? frames.back().timestamp_ms : steady_now_ms();
  resp = mm->infer_background(sys_prompt, prompt, frames.back(), ticket.cancel_flag, cfg, now_ms).response;
  scheduler_.release(ticket);
  return resp;
}

void OrbitApp::set_model_budget(const orbit::ModelBudget& budget) {
  orbit::ModelBudget effective = budget;
  if (effective.memory_cache_bytes == 0) {
    effective.memory_cache_bytes = orbit::kDefaultMemoryCacheBudgetBytes;
  }
  if (effective.memory_search_buffer_bytes == 0) {
    effective.memory_search_buffer_bytes = orbit::kDefaultMemorySearchBufferBudgetBytes;
  }
  resources_.set_model_budget(effective);
}

void OrbitApp::clear_model_budget() {
  resources_.clear_model_budget();
}

std::string OrbitApp::resource_diagnostics() const {
  return resources_.diagnostics_report();
}

orbit::ResourceSnapshot OrbitApp::resource_snapshot() const {
  return resources_.snapshot();
}

bool OrbitApp::write_status_file(std::string& error_out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  return atomic_write_text(platform_.paths().status_file, write_status_report_locked(), error_out);
}

void OrbitApp::shutdown() {
  if (!initialized_.load() && !worker_active_.load() && !import_worker_active_.load() &&
      !remote_op_active_.load() && !lan_ingest_.is_running()) {
    return;
  }
  shutting_down_.store(true);
  cancel_knowledge_import();
  observation_.stop();
  scheduler_.cancel_active_background("shutdown");
  lan_ingest_.stop();
  visual_buffer_.disable();
  if (voice_ui_) voice_ui_->shutdown();
  if (voice_tts_) voice_tts_->shutdown();
  if (voice_stt_) voice_stt_->shutdown();
  if (voice_core_) voice_core_->shutdown();
  join_worker_if_needed();
  join_import_worker_if_needed();
  join_remote_op_worker_if_needed();

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (initialized_.load()) {
    std::string err;
    save_config_without_secret_locked(err);
    if (game_notes_) {
      game_notes_->save(err);
    }
    if (memory_retriever_) {
      memory_retriever_->release_cache(orbit::PressureLevel::Critical, "shutdown");
    }
    if (knowledge_retriever_) {
      knowledge_retriever_->release_cache(orbit::PressureLevel::Critical, "shutdown");
    }
    if (knowledge_store_) {
      knowledge_store_->evict_cache(orbit::PressureLevel::Critical, "shutdown");
    }
    refresh_snapshot_locked();
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), err);
    platform_.input().shutdown();
    platform_.audio_output().shutdown();
    platform_.audio_input().shutdown();
    platform_.log("core shutdown complete");
  }
  runtime_api_key_.clear();
  remote_api_key_.clear();
  initialized_.store(false);
}

void OrbitApp::join_worker_if_needed() {
  if (worker_) {
    worker_->join();
    worker_.reset();
  }
  worker_active_.store(false);
}

void OrbitApp::join_import_worker_if_needed() {
  if (import_worker_) {
    import_worker_->join();
    import_worker_.reset();
  }
  import_worker_active_.store(false);
}

void OrbitApp::join_remote_op_worker_if_needed() {
  if (remote_op_worker_) {
    remote_op_worker_->join();
    remote_op_worker_.reset();
  }
  remote_op_active_.store(false);
}

void OrbitApp::set_status_banner_locked(const std::string& banner) {
  status_banner_ = banner;
}

void OrbitApp::set_knowledge_action_message_locked(const std::string& msg, bool is_error) {
  knowledge_last_action_message_ = msg;
  knowledge_last_action_error_ = is_error;
}

void OrbitApp::refresh_snapshot_locked() {
  if (conversation_) {
    cached_core_state_ = conversation_->core_state();
    cached_memories_ = conversation_->memories();
    cached_memories_count_ = cached_memories_.size();
    const auto& hist = conversation_->history();
    cached_messages_count_ = hist.size();
    const std::size_t kMaxVisible = 24;
    const std::size_t start = hist.size() > kMaxVisible ? hist.size() - kMaxVisible : 0;
    cached_visible_messages_.assign(hist.begin() + static_cast<std::ptrdiff_t>(start), hist.end());
  } else {
    cached_core_state_ = orbit::CoreState::Idle;
    cached_memories_.clear();
    cached_memories_count_ = 0;
    cached_messages_count_ = 0;
    cached_visible_messages_.clear();
  }
  if (game_notes_) {
    cached_games_count_ = std::max(game_notes_->games().size(), cached_library_games_.size());
    if (!active_game_id_.empty()) {
      if (const auto* gp = game_notes_->find_game(active_game_id_); gp != nullptr) {
        cached_active_game_title_ = gp->title;
      } else {
        std::string found_title = active_game_id_;
        for (const auto& entry : cached_library_games_) {
          if (entry.game_id == active_game_id_ && !entry.display_name.empty()) {
            found_title = entry.display_name;
            break;
          }
        }
        cached_active_game_title_ = found_title;
      }
    } else {
      cached_active_game_title_.clear();
    }
  } else {
    cached_games_count_ = cached_library_games_.size();
    cached_active_game_title_.clear();
  }
  refresh_memory_views_locked();
}

void OrbitApp::set_knowledge_context_config(const orbit::KnowledgeContextConfig& cfg) {
  std::lock_guard<std::mutex> lock(mutex_);
  knowledge_config_ = cfg;
  config_.knowledge_max_spoiler = orbit::to_string(cfg.max_spoiler_level);
}

orbit::KnowledgeContextConfig OrbitApp::knowledge_context_config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return knowledge_config_;
}

void OrbitApp::set_memory_context_config(const orbit::MemoryContextConfig& cfg) {
  std::lock_guard<std::mutex> lock(mutex_);
  memory_config_ = cfg;
  if (conversation_) {
    conversation_->set_memory_context_config(cfg);
  }
}

orbit::MemoryContextConfig OrbitApp::memory_context_config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return memory_config_;
}

void OrbitApp::refresh_active_game_knowledge_status() {
  std::lock_guard<std::mutex> lock(mutex_);
  refresh_knowledge_status_locked();
}

void OrbitApp::refresh_knowledge_status_locked() {
  cached_knowledge_status_ = "none";
  cached_knowledge_entry_count_ = 0;
  std::string gid = active_game_id_;
  if (gid.empty() && game_notes_ && game_notes_->active_game() != nullptr) {
    gid = game_notes_->active_game()->id;
  }
  if (!knowledge_store_ || gid.empty()) {
    return;
  }
  if (!orbit::is_valid_game_id(gid)) {
    cached_knowledge_status_ = "none";
    return;
  }
  orbit::GameKnowledgeManifest manifest;
  const auto res = knowledge_store_->get_manifest(gid, manifest);
  if (!res.ok) {
    if (res.status == orbit::KnowledgeStoreStatus::NotFound) {
      cached_knowledge_status_ = "none";
    } else if (res.status == orbit::KnowledgeStoreStatus::CacheSuspended) {
      cached_knowledge_status_ = "skipped";
    } else {
      cached_knowledge_status_ = "unavailable";
    }
    return;
  }
  cached_knowledge_entry_count_ = manifest.entry_count;
  if (manifest.status == orbit::ManifestStatus::Ready && manifest.entry_count > 0) {
    cached_knowledge_status_ = "ready";
  } else if (manifest.status == orbit::ManifestStatus::Empty || manifest.entry_count == 0) {
    cached_knowledge_status_ = "empty";
  } else {
    cached_knowledge_status_ = "unavailable";
  }
}

void OrbitApp::refresh_game_library_locked() {
  cached_library_games_.clear();
  if (!knowledge_store_) return;
  std::vector<orbit::KnowledgeRegistryEntry> entries;
  if (!knowledge_store_->list_games(entries).ok) {
    return;
  }
  const std::string kroot = knowledge_store_->knowledge_root();
  orbit::KnowledgeRetrieverStatus rst;
  if (knowledge_retriever_) {
    rst = knowledge_retriever_->status();
  }
  cached_library_games_.reserve(entries.size());
  for (const auto& reg_entry : entries) {
    GameLibraryEntryView v;
    v.game_id = reg_entry.game_id;
    v.display_name = reg_entry.display_name.empty() ? reg_entry.game_id : reg_entry.display_name;
    v.content_version = reg_entry.content_version;
    v.entry_count = reg_entry.entry_count;
    v.storage_bytes = reg_entry.storage_bytes;
    v.updated_at_ms = reg_entry.updated_at_ms;
    v.manifest_status = reg_entry.status;
    v.is_active = (!active_game_id_.empty() && active_game_id_ == reg_entry.game_id);

    orbit::GameKnowledgeManifest manifest;
    std::string entries_sha;
    if (knowledge_store_->get_manifest(reg_entry.game_id, manifest).ok) {
      if (!manifest.display_name.empty()) v.display_name = manifest.display_name;
      v.platform = manifest.platform;  // Left empty if pack did not supply one.
      if (!manifest.content_version.empty()) v.content_version = manifest.content_version;
      v.entry_count = manifest.entry_count;
      v.storage_bytes = manifest.storage_bytes;
      v.updated_at_ms = manifest.updated_at_ms;
      v.manifest_status = manifest.status;
      entries_sha = manifest.entries_sha256;
    }

    inspect_disk_index_status(kroot, reg_entry.game_id, entries_sha, v.entry_count,
                              v.index_disk_bytes, v.index_status);
    if (rst.initialized && rst.active_game_id == reg_entry.game_id && rst.index_stale) {
      v.index_status = "stale";
    }
    cached_library_games_.push_back(std::move(v));
  }
  std::sort(cached_library_games_.begin(), cached_library_games_.end(),
            [](const GameLibraryEntryView& a, const GameLibraryEntryView& b) {
              if (a.is_active != b.is_active) return a.is_active;
              return lower_copy(a.display_name) < lower_copy(b.display_name);
            });
  if (game_notes_) {
    cached_games_count_ = std::max(game_notes_->games().size(), cached_library_games_.size());
  } else {
    cached_games_count_ = cached_library_games_.size();
  }
}

void OrbitApp::scan_knowledge_inbox_locked() {
  cached_inbox_packs_.clear();
  const std::string inbox_dir = platform_.paths().knowledge_inbox_dir();
  if (inbox_dir.empty()) return;

  int dflags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  dflags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  dflags |= O_NOFOLLOW;
#endif
  const int dfd = ::open(inbox_dir.c_str(), dflags);
  if (dfd < 0) {
    return;
  }
  DIR* dir = ::fdopendir(dfd);
  if (!dir) {
    ::close(dfd);
    return;
  }
  while (struct dirent* ent = ::readdir(dir)) {
    const std::string name = ent->d_name;
    if (!is_safe_inbox_filename(name)) continue;
    const std::string full = join_path_simple(inbox_dir, name);
    std::uint64_t fsize = 0;
    if (!safe_stat_regular_file(full, &fsize)) continue;  // Rejects symlinks, dirs, special files.
    InboxPackItem item;
    item.filename = name;
    item.full_path = full;
    item.size_bytes = fsize;
    item.supported_format = detect_pack_format(name, item.format, item.format_label);
    cached_inbox_packs_.push_back(std::move(item));
  }
  ::closedir(dir);
  std::sort(cached_inbox_packs_.begin(), cached_inbox_packs_.end(),
            [](const InboxPackItem& a, const InboxPackItem& b) {
              return lower_copy(a.filename) < lower_copy(b.filename);
            });
}

void OrbitApp::refresh_game_library() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) return;
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  scan_knowledge_inbox_locked();
  refresh_snapshot_locked();
}

std::vector<InboxPackItem> OrbitApp::scan_knowledge_inbox() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) return {};
  scan_knowledge_inbox_locked();
  return cached_inbox_packs_;
}

InboxValidationView OrbitApp::validate_inbox_pack(const std::string& filename,
                                                    const std::string& fallback_game_id,
                                                    const std::string& fallback_display_name) {
  InboxValidationView view;
  view.has_result = true;
  view.filename = filename;

  if (!initialized_.load() || !knowledge_importer_ || !knowledge_store_) {
    view.status = InboxPackStatus::Invalid;
    view.summary = "Knowledge subsystem is not initialized";
    view.errors.push_back(view.summary);
    return view;
  }
  if (is_knowledge_import_active()) {
    view.status = InboxPackStatus::Invalid;
    view.summary = "Another knowledge import is currently in progress";
    view.errors.push_back(view.summary);
    return view;
  }
  if (!is_safe_inbox_filename(filename)) {
    view.status = InboxPackStatus::Invalid;
    view.summary = "Unsafe or invalid pack filename";
    view.errors.push_back(view.summary);
    std::lock_guard<std::mutex> lock(mutex_);
    cached_inbox_validation_ = view;
    set_knowledge_action_message_locked(view.summary, true);
    return view;
  }

  orbit::KnowledgeImportFormat fmt = orbit::KnowledgeImportFormat::Auto;
  std::string fmt_label;
  if (!detect_pack_format(filename, fmt, fmt_label)) {
    view.status = InboxPackStatus::UnsupportedFormat;
    view.summary = "Unsupported pack format: " + fmt_label;
    view.errors.push_back("Supported formats: .json, .jsonl, .ndjson, .md, .markdown, .txt, .text");
    std::lock_guard<std::mutex> lock(mutex_);
    cached_inbox_validation_ = view;
    set_knowledge_action_message_locked(view.summary, true);
    return view;
  }

  const std::string inbox_dir = platform_.paths().knowledge_inbox_dir();
  const std::string full_path = join_path_simple(inbox_dir, filename);

  orbit::KnowledgeImportRequest req;
  req.platform.clear();
  req.input_path = full_path;
  req.allowed_root_dir = inbox_dir;
  req.format = fmt;
  req.validate_only = true;
  req.allow_update = true;  // Inspect metadata even if game already exists.
  if (fmt != orbit::KnowledgeImportFormat::JsonPack) {
    req.game_id = fallback_game_id.empty() ? derive_fallback_game_id(filename) : fallback_game_id;
    req.display_name =
        fallback_display_name.empty() ? derive_fallback_display_name(filename) : fallback_display_name;
    req.content_version = "1.0.0";
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Validating;
    cached_import_state_.filename = filename;
    cached_import_state_.message = "Validating " + filename + "...";
    cached_import_state_.errors.clear();
  }

  const auto res = knowledge_importer_->validate_pack(req);
  view.game_id = res.game_id;
  view.display_name = req.display_name;
  view.content_version = res.content_version;
  view.description = res.description;
  view.entry_count = res.entries_imported;
  view.chunks_created = res.chunks_created;
  view.staged_bytes = res.staged_bytes;
  view.duplicate_count = res.duplicate_count;
  view.input_sha256 = res.input_sha256;

  if (!res.ok) {
    view.status = InboxPackStatus::Invalid;
    view.summary = res.summary.empty() ? "Validation failed" : res.summary;
    for (const auto& e : res.errors) {
      view.errors.push_back(format_import_error(e));
    }
  } else {
    orbit::GameKnowledgeManifest existing;
    const auto ex = knowledge_store_->get_manifest(res.game_id, existing);
    if (ex.ok) {
      view.existing_game = true;
      view.existing_version = existing.content_version;
      if (view.display_name.empty()) view.display_name = existing.display_name;
      const bool same_input =
          !existing.input_sha256.empty() && !res.input_sha256.empty() &&
          existing.input_sha256 == res.input_sha256;
      const bool same_entries =
          !existing.entries_sha256.empty() && existing.entries_sha256 == res.entries_sha256;
      if (same_input || same_entries) {
        view.status = InboxPackStatus::DuplicatePack;
        view.summary = "Identical pack already installed for " + res.game_id;
      } else {
        view.status = InboxPackStatus::UpdateAvailable;
        view.summary = "Existing game found; explicit update confirmation required";
      }
    } else {
      view.status = InboxPackStatus::Valid;
      view.summary = "Valid pack ready to import (" + std::to_string(res.entries_imported) + " entries)";
    }
  }

  std::lock_guard<std::mutex> lock(mutex_);
  cached_inbox_validation_ = view;
  if (cached_import_state_.phase == KnowledgeImportUiPhase::Validating) {
    cached_import_state_.phase = KnowledgeImportUiPhase::Idle;
    cached_import_state_.message.clear();
  }
  set_knowledge_action_message_locked(view.summary, view.status == InboxPackStatus::Invalid ||
                                                        view.status == InboxPackStatus::UnsupportedFormat);
  return view;
}

orbit::KnowledgeImportResult OrbitApp::import_inbox_pack_sync(
    const std::string& filename,
    bool allow_update,
    const std::string& fallback_game_id,
    const std::string& fallback_display_name) {
  orbit::KnowledgeImportResult fail;
  fail.final_stage = orbit::KnowledgeImportStage::Failed;

  if (!initialized_.load() || !knowledge_importer_ || !knowledge_store_) {
    fail.primary_error = orbit::KnowledgeImportErrorCode::InvalidRequest;
    fail.summary = "Knowledge subsystem is not initialized";
    return fail;
  }
  if (!is_safe_inbox_filename(filename)) {
    fail.primary_error = orbit::KnowledgeImportErrorCode::PathUnsafe;
    fail.summary = "Unsafe or invalid pack filename";
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Failed;
    cached_import_state_.filename = filename;
    cached_import_state_.message = fail.summary;
    cached_import_state_.errors = {fail.summary};
    set_knowledge_action_message_locked(fail.summary, true);
    return fail;
  }
  if (resources_.pressure_level() == orbit::PressureLevel::Critical) {
    fail.aborted_memory_pressure = true;
    fail.primary_error = orbit::KnowledgeImportErrorCode::MemoryPressure;
    fail.summary = "Import deferred under critical memory pressure";
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Failed;
    cached_import_state_.filename = filename;
    cached_import_state_.message = fail.summary;
    cached_import_state_.errors = {fail.summary};
    set_knowledge_action_message_locked(fail.summary, true);
    return fail;
  }

  orbit::KnowledgeImportFormat fmt = orbit::KnowledgeImportFormat::Auto;
  std::string fmt_label;
  if (!detect_pack_format(filename, fmt, fmt_label)) {
    fail.primary_error = orbit::KnowledgeImportErrorCode::UnsupportedFormat;
    fail.summary = "Unsupported pack format: " + fmt_label;
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Failed;
    cached_import_state_.filename = filename;
    cached_import_state_.message = fail.summary;
    cached_import_state_.errors = {fail.summary};
    set_knowledge_action_message_locked(fail.summary, true);
    return fail;
  }

  const std::string inbox_dir = platform_.paths().knowledge_inbox_dir();
  const std::string full_path = join_path_simple(inbox_dir, filename);

  auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    import_cancel_flag_ = cancel_flag;
    cached_import_state_ = KnowledgeImportUiState{};
    cached_import_state_.phase = KnowledgeImportUiPhase::Importing;
    cached_import_state_.filename = filename;
    cached_import_state_.stage = orbit::KnowledgeImportStage::ValidatingFile;
    cached_import_state_.message = "Importing " + filename + "...";
  }

  orbit::KnowledgeImportRequest req;
  req.platform.clear();
  req.input_path = full_path;
  req.allowed_root_dir = inbox_dir;
  req.format = fmt;
  req.allow_update = allow_update;
  req.validate_only = false;
  req.cancel_flag = cancel_flag;
  if (fmt != orbit::KnowledgeImportFormat::JsonPack) {
    req.game_id = fallback_game_id.empty() ? derive_fallback_game_id(filename) : fallback_game_id;
    req.display_name =
        fallback_display_name.empty() ? derive_fallback_display_name(filename) : fallback_display_name;
    req.content_version = "1.0.0";
  }
  req.on_progress = [this](const orbit::KnowledgeImportProgress& p) {
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.stage = p.stage;
    cached_import_state_.bytes_processed = p.bytes_processed;
    cached_import_state_.total_bytes = p.total_bytes;
    cached_import_state_.entries_processed = p.entries_processed;
  };

  const auto res = knowledge_importer_->import_pack(req);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    import_cancel_flag_.reset();
    cached_import_state_.filename = filename;
    cached_import_state_.game_id = res.game_id;
    cached_import_state_.stage = res.final_stage;
    cached_import_state_.bytes_processed = res.bytes_read;
    cached_import_state_.entries_processed = res.entries_imported;
    cached_import_state_.updated_existing = res.updated_existing;
    cached_import_state_.index_invalidated = res.index_invalidated;
    cached_import_state_.errors.clear();
    for (const auto& e : res.errors) {
      cached_import_state_.errors.push_back(format_import_error(e));
    }
    if (res.cancelled) {
      cached_import_state_.phase = KnowledgeImportUiPhase::Cancelled;
      cached_import_state_.message = "Import cancelled; existing data unchanged";
      set_knowledge_action_message_locked(cached_import_state_.message, false);
    } else if (res.ok) {
      cached_import_state_.phase = KnowledgeImportUiPhase::Completed;
      cached_import_state_.message =
          (res.updated_existing ? "Updated " : "Imported ") + res.game_id + " (" +
          std::to_string(res.entries_imported) + " entries)";
      set_knowledge_action_message_locked(cached_import_state_.message, false);
      cached_inbox_validation_ = InboxValidationView{};
    } else {
      cached_import_state_.phase = KnowledgeImportUiPhase::Failed;
      cached_import_state_.message =
          res.summary.empty() ? "Knowledge pack import failed" : res.summary;
      set_knowledge_action_message_locked(cached_import_state_.message, true);
    }
    refresh_knowledge_status_locked();
    refresh_game_library_locked();
    scan_knowledge_inbox_locked();
    refresh_snapshot_locked();
  }
  if (res.ok) {
    platform_.log("knowledge import ok: game=" + res.game_id +
                  " entries=" + std::to_string(res.entries_imported) +
                  " updated=" + (res.updated_existing ? "yes" : "no"));
  } else if (res.cancelled) {
    platform_.log("knowledge import cancelled: file=" + filename);
  } else {
    platform_.log("knowledge import failed: file=" + filename + " err=" + res.summary);
  }
  return res;
}

bool OrbitApp::start_inbox_pack_import(const std::string& filename,
                                       bool allow_update,
                                       std::string& error_out,
                                       const std::string& fallback_game_id,
                                       const std::string& fallback_display_name) {
  if (!initialized_.load() || shutting_down_.load()) {
    error_out = "ORBIT core is not active";
    return false;
  }
  if (!is_safe_inbox_filename(filename)) {
    error_out = "Unsafe or invalid pack filename";
    return false;
  }
  if (resources_.pressure_level() == orbit::PressureLevel::Critical) {
    error_out = "Import deferred under critical memory pressure";
    return false;
  }
  if (import_worker_active_.load() && !is_knowledge_import_active()) {
    join_import_worker_if_needed();
  }
  if (is_knowledge_import_active()) {
    error_out = "A knowledge import is already in progress";
    return false;
  }
  join_import_worker_if_needed();
  import_worker_ = std::make_unique<WorkerState>();
  import_worker_active_.store(true);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Importing;
    cached_import_state_.filename = filename;
    cached_import_state_.message = "Starting import for " + filename + "...";
    cached_import_state_.errors.clear();
  }
  const bool started = import_worker_->start(
      [this, filename, allow_update, fallback_game_id, fallback_display_name]() {
        (void)import_inbox_pack_sync(filename, allow_update, fallback_game_id, fallback_display_name);
        import_worker_active_.store(false);
      });
  if (!started) {
    import_worker_.reset();
    import_worker_active_.store(false);
    error_out = "Failed to start knowledge import worker thread";
    std::lock_guard<std::mutex> lock(mutex_);
    cached_import_state_.phase = KnowledgeImportUiPhase::Failed;
    cached_import_state_.message = error_out;
    return false;
  }
  return true;
}

void OrbitApp::cancel_knowledge_import() {
  std::shared_ptr<std::atomic<bool>> flag;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    flag = import_cancel_flag_;
    if (cached_import_state_.phase == KnowledgeImportUiPhase::Importing ||
        cached_import_state_.phase == KnowledgeImportUiPhase::Validating) {
      cached_import_state_.phase = KnowledgeImportUiPhase::Cancelling;
      cached_import_state_.message = "Cancelling import...";
    }
  }
  if (flag) flag->store(true);
  if (knowledge_importer_) {
    knowledge_importer_->cancel_active_import();
  }
}

bool OrbitApp::is_knowledge_import_active() const {
  if (knowledge_importer_ && knowledge_importer_->is_import_active()) return true;
  return import_worker_active_.load();
}

GameKnowledgeDetailView OrbitApp::inspect_game_details(const std::string& game_id) const {
  GameKnowledgeDetailView detail;
  if (!initialized_.load() || !knowledge_store_ || !orbit::is_valid_game_id(game_id)) {
    return detail;
  }
  orbit::GameKnowledgeManifest manifest;
  if (!knowledge_store_->get_manifest(game_id, manifest).ok) {
    return detail;
  }
  detail.found = true;
  detail.summary.game_id = manifest.game_id;
  detail.summary.display_name =
      manifest.display_name.empty() ? manifest.game_id : manifest.display_name;
  detail.summary.platform = manifest.platform;
  detail.summary.content_version = manifest.content_version;
  detail.summary.entry_count = manifest.entry_count;
  detail.summary.storage_bytes = manifest.storage_bytes;
  detail.summary.updated_at_ms = manifest.updated_at_ms;
  detail.summary.manifest_status = manifest.status;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    detail.summary.is_active = (!active_game_id_.empty() && active_game_id_ == game_id);
  }
  detail.source = manifest.source;
  detail.license = manifest.license;
  detail.entries_sha256 = manifest.entries_sha256;

  std::set<std::string> cat_set;
  std::set<std::string> tag_set;
  for (auto c : manifest.categories) {
    cat_set.insert(orbit::to_string(c));
  }
  for (const auto& t : manifest.tags) {
    if (!t.empty() && tag_set.size() < 24) tag_set.insert(t);
  }

  // Stream entries in bounded 64-entry batches to compute spoiler/category/tag distribution
  // without loading the entire game knowledge file into RAM.
  if (manifest.entry_count > 0 && manifest.status == orbit::ManifestStatus::Ready) {
    orbit::KnowledgeReadOptions opts;
    opts.max_entries = orbit::kDefaultReadBatchEntries;
    opts.start_offset = 0;
    opts.verify_hashes = false;
    std::size_t batches = 0;
    while (batches < 256) {
      ++batches;
      const auto rr = knowledge_store_->read_entries(game_id, opts);
      if (!rr.result.ok) {
        detail.metadata_healthy = false;
        detail.last_error = rr.result.error;
        break;
      }
      for (const auto& e : rr.entries) {
        cat_set.insert(orbit::to_string(e.category));
        for (const auto& t : e.tags) {
          if (!t.empty() && tag_set.size() < 24) tag_set.insert(t);
        }
        switch (e.spoiler_level) {
          case orbit::SpoilerLevel::None: ++detail.spoilers.none_count; break;
          case orbit::SpoilerLevel::Mid:  ++detail.spoilers.mid_count; break;
          case orbit::SpoilerLevel::Late: ++detail.spoilers.late_count; break;
        }
      }
      if (!rr.has_more || rr.next_offset <= opts.start_offset) break;
      opts.start_offset = rr.next_offset;
    }
  }
  detail.categories.assign(cat_set.begin(), cat_set.end());
  detail.tags.assign(tag_set.begin(), tag_set.end());

  orbit::KnowledgeStorageMetadata meta;
  if (knowledge_store_->get_metadata(game_id, meta).ok) {
    detail.entries_bytes = meta.entries_bytes;
    detail.manifest_bytes = meta.manifest_bytes;
    detail.total_bytes = meta.total_bytes;
    detail.metadata_healthy = detail.metadata_healthy && meta.healthy;
    detail.corrupt_records = meta.corrupt_records_detected;
    detail.last_verified_ms = meta.last_verified_ms;
    if (detail.last_error.empty()) detail.last_error = meta.last_error;
  } else {
    detail.total_bytes = manifest.storage_bytes;
  }

  inspect_disk_index_status(knowledge_store_->knowledge_root(), game_id, manifest.entries_sha256,
                            manifest.entry_count, detail.summary.index_disk_bytes,
                            detail.summary.index_status);
  if (knowledge_retriever_) {
    const auto rst = knowledge_retriever_->status();
    if (rst.initialized && rst.active_game_id == game_id) {
      detail.index_loaded_in_ram = rst.index_loaded;
      if (rst.index_stale) detail.summary.index_status = "stale";
    }
  }
  return detail;
}

bool OrbitApp::rebuild_game_index(const std::string& game_id, std::string& error_out) {
  if (!initialized_.load() || !knowledge_retriever_ || !knowledge_store_) {
    error_out = "Knowledge subsystem is not initialized";
    return false;
  }
  if (!orbit::is_valid_game_id(game_id)) {
    error_out = "Invalid game ID: " + game_id;
    return false;
  }
  if (busy_.load()) {
    error_out = "Cannot rebuild knowledge index while inference is active";
    std::lock_guard<std::mutex> lock(mutex_);
    set_knowledge_action_message_locked(error_out, true);
    return false;
  }
  if (is_knowledge_import_active()) {
    error_out = "Cannot rebuild knowledge index while an import is running";
    std::lock_guard<std::mutex> lock(mutex_);
    set_knowledge_action_message_locked(error_out, true);
    return false;
  }
  const auto pressure = resources_.pressure_level();
  if (pressure == orbit::PressureLevel::Critical) {
    error_out = "Index rebuild deferred under critical memory pressure";
    std::lock_guard<std::mutex> lock(mutex_);
    set_knowledge_action_message_locked(error_out, true);
    return false;
  }

  std::string current_active;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    current_active = active_game_id_;
  }

  const auto res = knowledge_retriever_->build_or_load_index(game_id, /*force_rebuild=*/true);
  if (!res.ok) {
    error_out = res.error.empty() ? "Index rebuild failed" : res.error;
    std::lock_guard<std::mutex> lock(mutex_);
    set_knowledge_action_message_locked(error_out, true);
    refresh_game_library_locked();
    return false;
  }

  // Keep only the active game's index resident in RAM.
  if (game_id != current_active) {
    knowledge_retriever_->clear_active_game();
  }

  std::lock_guard<std::mutex> lock(mutex_);
  set_knowledge_action_message_locked("Index rebuilt for " + game_id, false);
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  refresh_snapshot_locked();
  platform_.log("knowledge index rebuilt: game=" + game_id);
  return true;
}

bool OrbitApp::remove_game_knowledge(const std::string& game_id,
                                     bool confirmed,
                                     std::string& error_out) {
  if (!confirmed) {
    error_out = "Explicit confirmation required before removing a game and its knowledge";
    return false;
  }
  if (!initialized_.load() || !knowledge_store_) {
    error_out = "Knowledge subsystem is not initialized";
    return false;
  }
  if (!orbit::is_valid_game_id(game_id)) {
    error_out = "Invalid game ID: " + game_id;
    return false;
  }
  if (is_knowledge_import_active()) {
    error_out = "Cannot remove a game while an import is running";
    std::lock_guard<std::mutex> lock(mutex_);
    set_knowledge_action_message_locked(error_out, true);
    return false;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (knowledge_retriever_) {
      const auto rst = knowledge_retriever_->status();
      if (rst.initialized && rst.active_game_id == game_id) {
        knowledge_retriever_->clear_active_game();
      }
    }
    if (active_game_id_ == game_id) {
      active_game_id_.clear();
      cached_active_game_title_.clear();
      last_retrieved_refs_ = 0;
      last_retrieval_skipped_ = false;
      last_retrieval_reason_.clear();
      if (game_notes_ && game_notes_->active_game() != nullptr &&
          game_notes_->active_game()->id == game_id) {
        game_notes_->clear_active_game();
      }
    }
  }

  const auto rm = knowledge_store_->remove_game(game_id);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!rm.ok) {
    error_out = rm.error.empty() ? "Failed to remove game knowledge" : rm.error;
    set_knowledge_action_message_locked(error_out, true);
    refresh_knowledge_status_locked();
    refresh_game_library_locked();
    refresh_snapshot_locked();
    return false;
  }
  set_knowledge_action_message_locked("Removed game knowledge: " + game_id, false);
  refresh_knowledge_status_locked();
  refresh_game_library_locked();
  refresh_snapshot_locked();
  platform_.log("knowledge removed: game=" + game_id);
  return true;
}

orbit::SpoilerLevel OrbitApp::spoiler_level() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return knowledge_config_.max_spoiler_level;
}

bool OrbitApp::set_spoiler_level(orbit::SpoilerLevel level, std::string& error_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  knowledge_config_.max_spoiler_level = level;
  config_.knowledge_max_spoiler = orbit::to_string(level);
  const bool ok = save_config_without_secret_locked(error_out);
  set_knowledge_action_message_locked(
      ok ? ("Spoiler filter updated: " + std::string(orbit::to_string(level))) : error_out, !ok);
  if (ok) {
    platform_.log("knowledge spoiler filter updated: " + std::string(orbit::to_string(level)));
  }
  return ok;
}

void OrbitApp::emit_core_state(orbit::CoreState state) {
  platform_.audio_output().emit_state_cue(state);
}

bool OrbitApp::save_config_without_secret_locked(std::string& error_out) const {
  orbit::RuntimeConfig sanitized = config_;
  sanitized.provider.api_key.clear();  // Defensive guarantee: never write secrets to disk.
  return orbit::save_runtime_config(platform_.paths().config_file, sanitized, error_out);
}

std::string OrbitApp::write_status_report_locked() const {
  std::string remote_ep;
  if (!orbit::build_remote_endpoint_label(config_.remote_host, remote_ep)) {
    remote_ep = "(unconfigured)";
  }
  std::ostringstream oss;
  oss << "ORBIT Native Core Status\n"
      << "storage_root: " << platform_.paths().root << "\n"
      << "active_provider: " << orbit::to_string(config_.active_target_mode) << "\n"
      << "backend: " << (conversation_ ? conversation_->memory_backend_name() : "none") << "\n"
      << "memory_v2_authoritative: " << ((conversation_ && conversation_->is_v2_authoritative()) ? "true" : "false") << "\n"
      << "memory_only_mode: " << ((memory_store_v2_ && memory_store_v2_->is_memory_only_mode()) ? "true" : "false") << "\n"
      << "memory_migration_verified: " << (memory_migration_verified_ ? "true" : "false") << "\n"
      << "memory_migrated_from_v1: " << (memory_migrated_from_v1_ ? "true" : "false") << "\n"
      << "legacy_writes_retired: " << (legacy_writes_retired_ ? "true" : "false") << "\n"
      << (memory_migration_error_.empty() ? std::string() : ("memory_migration_error: " + memory_migration_error_ + "\n"))
      << (last_memory_error_.empty() ? std::string() : ("last_memory_error: " + last_memory_error_ + "\n"))
      << "local_endpoint: 127.0.0.1:" << server_port_ << "/v1\n"
      << "server_serving: " << (server_serving_.load() ? "true" : "false") << "\n"
      << "endpoint_state: " << orbit::to_string(last_endpoint_status_.state) << "\n"
      << "endpoint_message: " << last_endpoint_status_.message << "\n"
      << "model_hint: " << (loaded_model_hint_.empty() ? "(none)" : loaded_model_hint_) << "\n"
      << "discovered_model: "
      << (discovered_model_.empty() ? "(none)" : discovered_model_) << "\n"
      << "auth_mode: " << (runtime_api_key_.empty() ? "none" : "bearer-in-memory") << "\n"
      << "remote_enabled: " << (config_.remote_host.enabled ? "true" : "false") << "\n"
      << "remote_host: " << (config_.remote_host.host.empty() ? "(unset)" : config_.remote_host.host) << "\n"
      << "remote_port: " << config_.remote_host.port << "\n"
      << "remote_endpoint: " << remote_ep << "\n"
      << "remote_state: " << orbit::to_string(remote_endpoint_status_.state) << "\n"
      << "remote_status: " << remote_status_message_ << "\n"
      << "remote_model: "
      << (!config_.remote_host.model.empty()
              ? config_.remote_host.model
              : (remote_discovered_model_.empty() ? "(auto)" : remote_discovered_model_)) << "\n"
      << "remote_auth_source: " << remote_api_key_source_ << "\n"
      << "remote_last_test_ok: " << (remote_last_test_ok_ ? "true" : "false") << "\n"
      << "remote_last_error_category: " << remote_last_error_category_ << "\n"
      << "remote_last_latency_ms: " << remote_last_latency_ms_ << "\n"
      << "remote_last_http_status: " << remote_last_http_status_ << "\n"
      << "remote_last_prompt_tokens: " << remote_last_prompt_tokens_ << "\n"
      << "remote_last_completion_tokens: " << remote_last_completion_tokens_ << "\n"
      << "remote_last_total_tokens: " << remote_last_total_tokens_ << "\n"
      << "remote_cancel_verified: false\n"
      << "tone: " << orbit::tone_to_string(config_.personality.tone) << "\n"
      << "memories: " << cached_memories_count_ << "\n"
      << "messages: " << cached_messages_count_ << "\n"
      << "games: " << cached_games_count_ << "\n"
      << "knowledge_status: " << cached_knowledge_status_ << "\n"
      << "knowledge_entries: " << cached_knowledge_entry_count_ << "\n"
      << "knowledge_last_refs: " << last_retrieved_refs_ << "\n"
      << "knowledge_last_skipped: " << (last_retrieval_skipped_ ? "true" : "false") << "\n"
      << "banner: " << status_banner_ << "\n";
  if (!remote_last_error_.empty()) {
    oss << "remote_last_error: "
        << orbit::OpenAiHttpProvider::redact_secret(remote_last_error_, remote_api_key_) << "\n";
  }
  if (!last_error_.empty()) {
    const std::string safe_err = orbit::OpenAiHttpProvider::redact_secret(
        orbit::OpenAiHttpProvider::redact_secret(last_error_, runtime_api_key_), remote_api_key_);
    oss << "last_error: " << safe_err << "\n";
  }
  if (!last_assistant_reply_.empty()) {
    oss << "last_reply:\n" << last_assistant_reply_ << "\n";
  }
  oss << "\n" << resources_.diagnostics_report();
  if (multimodal_) {
    oss << "\n" << multimodal_->diagnostics_report();
  }
  return oss.str();
}

// ---- Stage 4: Remote Android Host runtime integration ----

bool OrbitApp::sync_remote_endpoint_locked(std::string* error_out) {
  orbit::sanitize_remote_host_config(config_.remote_host);
  if (!remote_provider_) {
    if (error_out) *error_out = "Remote provider is not initialized";
    return false;
  }
  if (remote_provider_->is_request_in_flight()) {
    if (error_out) *error_out = "Cannot update remote configuration while a request is active";
    return false;
  }
  const orbit::ProviderConfig pc =
      orbit::build_remote_provider_config(config_.remote_host, remote_api_key_);
  if (!remote_provider_->update_config_if_idle(pc)) {
    if (error_out) *error_out = "Remote provider is currently busy";
    return false;
  }
  return true;
}

orbit::ProviderTargetMode OrbitApp::provider_mode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.active_target_mode;
}

bool OrbitApp::set_provider_mode(orbit::ProviderTargetMode mode, std::string& error_out) {
  error_out.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (busy_.load() || (remote_provider_ && remote_provider_->is_request_in_flight())) {
    error_out = "Cannot switch provider while a request is in progress";
    return false;
  }
  config_.active_target_mode = mode;
  last_error_.clear();
  if (mode == orbit::ProviderTargetMode::RemoteLanHost) {
    set_status_banner_locked(config_.remote_host.enabled
                                 ? (remote_endpoint_status_.state == orbit::EndpointState::Connected
                                        ? "Android remote host ready"
                                        : "Remote host selected (not connected)")
                                 : "Remote host disabled");
  } else {
    set_status_banner_locked(server_serving_.load()
                                 ? "Local inference ready"
                                 : "No local model loaded (offline fallback available)");
  }
  const bool ok = save_config_without_secret_locked(error_out);
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  if (ok) {
    platform_.log("provider mode switched: " + std::string(orbit::to_string(mode)));
  }
  return ok;
}

orbit::RemoteHostConfig OrbitApp::remote_host_config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.remote_host;
}

bool OrbitApp::update_remote_host_config(const orbit::RemoteHostConfig& cfg,
                                         std::string& error_out) {
  error_out.clear();
  orbit::RemoteHostConfig next = cfg;
  orbit::sanitize_remote_host_config(next);
  if (next.enabled || !next.host.empty()) {
    std::string ep_label;
    if (!orbit::build_remote_endpoint_label(next, ep_label, &error_out)) {
      return false;
    }
  } else if (next.port == 0) {
    error_out = "Remote port must be between 1 and 65535";
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (remote_provider_ && remote_provider_->is_request_in_flight()) {
    error_out = "Cannot update remote configuration while a remote request is active";
    return false;
  }
  const bool endpoint_changed = (next.host != config_.remote_host.host) ||
                                (next.port != config_.remote_host.port) ||
                                (next.path_prefix != config_.remote_host.path_prefix);
  const bool model_changed = (next.model != config_.remote_host.model);
  config_.remote_host = next;
  if (!sync_remote_endpoint_locked(&error_out)) {
    return false;
  }
  if (endpoint_changed || model_changed) {
    if (endpoint_changed) {
      remote_discovered_models_.clear();
      remote_discovered_model_.clear();
    }
    remote_endpoint_status_ = orbit::EndpointStatus{};
    remote_endpoint_status_.state = orbit::EndpointState::Disconnected;
    remote_status_message_ = config_.remote_host.enabled ? "Disconnected (re-test required)"
                                                         : "Disconnected (disabled)";
    remote_last_test_ok_ = false;
    remote_last_error_.clear();
    remote_last_error_category_ = "none";
  } else if (!config_.remote_host.enabled) {
    remote_endpoint_status_.state = orbit::EndpointState::Disconnected;
    remote_status_message_ = "Disconnected (disabled)";
  }
  const bool ok = save_config_without_secret_locked(error_out);
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  if (ok) {
    std::string ep_label;
    (void)orbit::build_remote_endpoint_label(config_.remote_host, ep_label);
    platform_.log("remote host config saved: enabled=" +
                  std::string(config_.remote_host.enabled ? "yes" : "no") +
                  " endpoint=" + (ep_label.empty() ? "(unset)" : ep_label) +
                  " model=" + (config_.remote_host.model.empty() ? "(auto)" : config_.remote_host.model));
  }
  return ok;
}

bool OrbitApp::set_remote_api_key(const std::string& api_key,
                                  bool persist_token_file,
                                  std::string& error_out) {
  error_out.clear();
  if (api_key.empty()) {
    error_out = "API key cannot be empty (use clear_remote_api_key to remove)";
    return false;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (remote_provider_ && remote_provider_->is_request_in_flight()) {
    error_out = "Cannot update remote API key while a remote request is active";
    return false;
  }
  if (persist_token_file) {
    if (!orbit::save_secret_token_file(platform_.paths().remote_token_file, api_key, error_out)) {
      return false;
    }
    remote_api_key_source_ = "token-file";
  } else {
    remote_api_key_source_ = "memory";
  }
  remote_api_key_ = api_key;
  if (!sync_remote_endpoint_locked(&error_out)) {
    return false;
  }
  remote_endpoint_status_.state = orbit::EndpointState::Disconnected;
  remote_status_message_ = "API key updated (test connection to verify)";
  remote_last_test_ok_ = false;
  remote_last_error_.clear();
  remote_last_error_category_ = "none";
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  platform_.log("remote API key updated (source=" + remote_api_key_source_ + ")");
  return true;
}

bool OrbitApp::clear_remote_api_key(std::string& error_out) {
  error_out.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (remote_provider_ && remote_provider_->is_request_in_flight()) {
    error_out = "Cannot clear remote API key while a remote request is active";
    return false;
  }
  if (!orbit::clear_secret_token_file(platform_.paths().remote_token_file, error_out)) {
    return false;
  }
  remote_api_key_.clear();
  remote_api_key_source_ = "none";
  (void)sync_remote_endpoint_locked();
  remote_endpoint_status_.state = orbit::EndpointState::Disconnected;
  remote_status_message_ = "API key cleared";
  remote_last_test_ok_ = false;
  std::string status_err;
  atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  platform_.log("remote API key cleared");
  return true;
}

bool OrbitApp::has_remote_api_key() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !remote_api_key_.empty();
}

std::string OrbitApp::remote_api_key_source() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return remote_api_key_source_;
}

bool OrbitApp::set_remote_model(const std::string& model_id, std::string& error_out) {
  error_out.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load()) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (remote_provider_ && remote_provider_->is_request_in_flight()) {
    error_out = "Cannot change remote model while a remote request is active";
    return false;
  }
  config_.remote_host.model = model_id;
  if (!sync_remote_endpoint_locked(&error_out)) {
    return false;
  }
  const bool ok = save_config_without_secret_locked(error_out);
  if (ok) {
    platform_.log("remote model selection updated: " + (model_id.empty() ? "(auto)" : model_id));
  }
  return ok;
}

orbit::ConnectionTestResult OrbitApp::test_remote_connection() {
  orbit::ConnectionTestResult out;
  orbit::OpenAiHttpProvider* rp = nullptr;
  std::string key_copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || !remote_provider_) {
      out.error_category = "invalid_config";
      out.message = "ORBIT core is not initialized";
      out.status.state = orbit::EndpointState::Disconnected;
      out.status.message = out.message;
      return out;
    }
    std::string ep_label, cfg_err;
    if (!orbit::build_remote_endpoint_label(config_.remote_host, ep_label, &cfg_err)) {
      out.error_category = "invalid_config";
      out.message = cfg_err;
      out.status.state = orbit::EndpointState::Disconnected;
      out.status.message = cfg_err;
      remote_endpoint_status_ = out.status;
      remote_status_message_ = cfg_err;
      remote_last_test_ok_ = false;
      remote_last_error_category_ = "invalid_config";
      remote_last_error_ = cfg_err;
      return out;
    }
    if (!remote_provider_->is_request_in_flight()) {
      (void)sync_remote_endpoint_locked();
    }
    remote_endpoint_status_.state = orbit::EndpointState::Connecting;
    remote_status_message_ = "Connecting to " + ep_label;
    rp = remote_provider_.get();
    key_copy = remote_api_key_;
  }

  out = rp->test_connection();
  out.message = orbit::OpenAiHttpProvider::redact_secret(out.message, key_copy);
  out.status.message = orbit::OpenAiHttpProvider::redact_secret(out.status.message, key_copy);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    remote_endpoint_status_ = out.status;
    remote_last_test_ok_ = out.ok;
    remote_last_test_ms_ = out.total_latency_ms;
    remote_last_latency_ms_ = out.total_latency_ms;
    remote_last_http_status_ = out.status.http_status;
    remote_last_error_category_ = out.ok ? "none" : out.error_category;
    remote_last_error_ = out.ok ? std::string() : out.message;
    if (out.discovery.ok || !out.discovery.models.empty()) {
      remote_discovered_models_ = out.discovery.models;
    }
    if (out.ok) {
      remote_discovered_model_ = out.selected_model;
      remote_status_message_ = "Connected";
    } else {
      remote_status_message_ = out.message.empty() ? "Disconnected" : out.message;
    }
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }
  platform_.log("remote connection test: ok=" + std::string(out.ok ? "yes" : "no") +
                " state=" + orbit::to_string(out.status.state) +
                " category=" + out.error_category +
                " latency_ms=" + std::to_string(out.total_latency_ms) +
                " model=" + (out.selected_model.empty() ? "(none)" : out.selected_model));
  return out;
}

orbit::ModelDiscoveryResult OrbitApp::discover_remote_models() {
  orbit::ModelDiscoveryResult out;
  orbit::OpenAiHttpProvider* rp = nullptr;
  std::string key_copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || !remote_provider_) {
      out.error = "ORBIT core is not initialized";
      out.status.state = orbit::EndpointState::Disconnected;
      out.status.message = out.error;
      return out;
    }
    std::string ep_label, cfg_err;
    if (!orbit::build_remote_endpoint_label(config_.remote_host, ep_label, &cfg_err)) {
      out.error = cfg_err;
      out.status.state = orbit::EndpointState::Disconnected;
      out.status.message = cfg_err;
      remote_endpoint_status_ = out.status;
      remote_status_message_ = cfg_err;
      remote_last_error_category_ = "invalid_config";
      remote_last_error_ = cfg_err;
      return out;
    }
    if (!remote_provider_->is_request_in_flight()) {
      (void)sync_remote_endpoint_locked();
    }
    remote_endpoint_status_.state = orbit::EndpointState::Connecting;
    remote_status_message_ = "Discovering models on " + ep_label;
    rp = remote_provider_.get();
    key_copy = remote_api_key_;
  }

  out = rp->discover_models();
  out.error = orbit::OpenAiHttpProvider::redact_secret(out.error, key_copy);
  out.status.message = orbit::OpenAiHttpProvider::redact_secret(out.status.message, key_copy);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto diag = rp->diagnostics();
    remote_endpoint_status_ = out.status;
    remote_last_latency_ms_ = out.status.latency_ms;
    remote_last_http_status_ = out.status.http_status;
    remote_last_error_category_ =
        (out.status.state == orbit::EndpointState::Connected) ? "none" : diag.last_error_category;
    remote_last_error_ =
        (out.status.state == orbit::EndpointState::Connected)
            ? std::string()
            : (!out.error.empty() ? out.error : out.status.message);
    remote_discovered_models_ = out.models;
    if (out.status.state == orbit::EndpointState::Connected) {
      remote_discovered_model_ = out.selected_model;
      remote_status_message_ = "Connected (" + std::to_string(out.models.size()) + " model" +
                               (out.models.size() == 1 ? "" : "s") + ")";
    } else {
      remote_discovered_model_.clear();
      remote_status_message_ = !out.error.empty() ? out.error : out.status.message;
    }
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }
  platform_.log("remote model discovery: ok=" + std::string(out.ok ? "yes" : "no") +
                " state=" + orbit::to_string(out.status.state) +
                " count=" + std::to_string(out.models.size()) +
                " selected=" + (out.selected_model.empty() ? "(none)" : out.selected_model));
  return out;
}

bool OrbitApp::start_remote_connection_test_async(std::string* rejected_reason) {
  if (!initialized_.load() || shutting_down_.load()) {
    if (rejected_reason) *rejected_reason = "ORBIT core is not active";
    return false;
  }
  bool expected = false;
  if (!remote_op_active_.compare_exchange_strong(expected, true)) {
    if (rejected_reason) *rejected_reason = "Remote operation already in progress";
    return false;
  }
  join_remote_op_worker_if_needed();
  remote_op_active_.store(true);
  remote_op_worker_ = std::make_unique<WorkerState>();
  const bool started = remote_op_worker_->start([this]() {
    const auto res = test_remote_connection();
    remote_op_active_.store(false);
    platform_.notify(res.ok ? ("ORBIT: Android host connected (" + res.selected_model + ")")
                            : ("ORBIT: Remote host test failed — " + res.message));
  });
  if (!started) {
    remote_op_active_.store(false);
    remote_op_worker_.reset();
    if (rejected_reason) *rejected_reason = "Failed to spawn remote connection test worker";
    return false;
  }
  return true;
}

bool OrbitApp::start_remote_model_discovery_async(std::string* rejected_reason) {
  if (!initialized_.load() || shutting_down_.load()) {
    if (rejected_reason) *rejected_reason = "ORBIT core is not active";
    return false;
  }
  bool expected = false;
  if (!remote_op_active_.compare_exchange_strong(expected, true)) {
    if (rejected_reason) *rejected_reason = "Remote operation already in progress";
    return false;
  }
  join_remote_op_worker_if_needed();
  remote_op_active_.store(true);
  remote_op_worker_ = std::make_unique<WorkerState>();
  const bool started = remote_op_worker_->start([this]() {
    const auto res = discover_remote_models();
    remote_op_active_.store(false);
    if (res.status.state == orbit::EndpointState::Connected) {
      platform_.notify("ORBIT: Discovered " + std::to_string(res.models.size()) +
                       " remote model(s)");
    } else {
      platform_.notify("ORBIT: Model discovery failed — " +
                       (!res.error.empty() ? res.error : res.status.message));
    }
  });
  if (!started) {
    remote_op_active_.store(false);
    remote_op_worker_.reset();
    if (rejected_reason) *rejected_reason = "Failed to spawn model discovery worker";
    return false;
  }
  return true;
}

// ---- Phase 2.6D.4: Native Memory UI queries & mutations ----

std::string OrbitApp::active_conversation_id() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_.conversation_id;
}

std::string OrbitApp::active_game_id() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return active_game_id_;
}

void OrbitApp::set_memory_action_message_locked(const std::string& msg, MemoryUiStatus status) {
  memory_last_action_message_ = msg;
  memory_last_action_status_ = status;
}

MemoryOverviewView OrbitApp::build_memory_overview_locked() const {
  MemoryOverviewView v;
  v.active_game_id = active_game_id_;
  v.active_game_title = cached_active_game_title_;
  v.conversation_id = config_.conversation_id;
  v.last_consolidation_ms = last_consolidation_ms_;
  v.pressure_level = resources_.pressure_level();

  if (!memory_store_v2_) {
    v.status = MemoryUiStatus::StorageUnavailable;
    v.retrieval_available = false;
    v.retrieval_note = "Persistent memory store is not initialized.";
    return v;
  }

  const auto health = memory_store_v2_->health_report();
  const auto usage = memory_store_v2_->storage_usage();
  v.memory_only_mode = memory_store_v2_->is_memory_only_mode();
  v.storage_writable = health.writable;
  v.corrupt_files_detected = health.corrupt_files_detected;
  v.quarantined_files = health.quarantined_files;

  const std::string root = memory_store_v2_->memory_root();
  v.storage_bytes_measured = (!v.memory_only_mode && !root.empty() &&
                              (usage.total_bytes > 0 || health.writable));
  v.storage_bytes = v.storage_bytes_measured ? usage.total_bytes : 0;

  std::vector<orbit::MemoryRecord> gen_recs;
  if (memory_store_v2_->list_records(orbit::MemoryScope::General, {}, gen_recs).ok) {
    v.general_count = gen_recs.size();
    for (const auto& r : gen_recs) {
      if (r.pinned) ++v.pinned_general_count;
    }
  } else {
    v.general_count = usage.general_records;
  }

  v.game_count_total = usage.game_records;
  v.game_files_count = usage.game_files;
  if (!active_game_id_.empty() && orbit::is_valid_game_id(active_game_id_)) {
    std::vector<orbit::MemoryRecord> game_recs;
    if (memory_store_v2_->list_records(orbit::MemoryScope::Game, active_game_id_, game_recs).ok) {
      v.game_count_active = game_recs.size();
      for (const auto& r : game_recs) {
        if (r.pinned) ++v.pinned_game_count_active;
      }
    }
  }

  // Scope episodic overview counts to the active conversation so UI matches list panes.
  if (!config_.conversation_id.empty()) {
    std::vector<orbit::EpisodicMessageRecord> dummy;
    std::size_t active_total = 0;
    if (memory_store_v2_->list_episodic_messages_range(
            config_.conversation_id, 0, 0, false, dummy, &active_total).ok) {
      v.active_episodic_count = active_total;
    }
    std::vector<orbit::EpisodicArchiveSegmentInfo> segs;
    if (memory_store_v2_->list_episodic_archive_segments(config_.conversation_id, segs).ok) {
      v.archive_segment_count = segs.size();
      std::uint64_t archived = 0;
      for (const auto& seg : segs) archived += seg.message_count;
      v.archived_episodic_count = archived;
    }
    std::vector<orbit::EpisodicSummary> sums;
    if (memory_store_v2_->list_episodic_summaries(sums).ok) {
      std::uint64_t scoped_sums = 0;
      for (const auto& s : sums) {
        if (s.conversation_id == config_.conversation_id &&
            (s.game_id.empty() || s.game_id == active_game_id_)) {
          ++scoped_sums;
        }
      }
      v.episodic_summary_count = scoped_sums;
    }
  }

  if (v.pressure_level == orbit::PressureLevel::Critical) {
    v.retrieval_available = false;
    v.retrieval_pressure_limited = true;
    v.effective_retrieval_limit = 0;
    v.retrieval_note = "Critical memory pressure: retrieval suspended until memory clears.";
  } else if (v.pressure_level == orbit::PressureLevel::Elevated) {
    v.retrieval_available = true;
    v.retrieval_pressure_limited = true;
    v.effective_retrieval_limit = orbit::kMemoryMaxResultsElevated;
    v.retrieval_note = "Elevated pressure: retrieval capped to " +
                       std::to_string(orbit::kMemoryMaxResultsElevated) + " results.";
  } else {
    v.retrieval_available = true;
    v.retrieval_pressure_limited = false;
    v.effective_retrieval_limit = orbit::kMemoryMaxResultsNormal;
    v.retrieval_note = active_game_id_.empty()
                           ? "General and current conversation scoped (no active game)."
                           : "General, active game, and current conversation scoped.";
  }

  if (v.memory_only_mode || (!health.writable && health.status == orbit::MemoryStoreStatus::IoError)) {
    v.status = MemoryUiStatus::StorageUnavailable;
  } else if (v.pressure_level == orbit::PressureLevel::Critical) {
    v.status = MemoryUiStatus::PressureLimited;
  } else if (v.corrupt_files_detected > 0) {
    v.status = MemoryUiStatus::CorruptRecord;
  } else if (v.general_count == 0 && v.game_count_active == 0 &&
             v.active_episodic_count == 0 && v.archived_episodic_count == 0 &&
             v.episodic_summary_count == 0) {
    v.status = MemoryUiStatus::Empty;
  } else {
    v.status = MemoryUiStatus::Loaded;
  }
  return v;
}

MemoryDiagnosticsView OrbitApp::build_memory_diagnostics_locked() const {
  MemoryDiagnosticsView d;
  d.last_consolidation_ms = last_consolidation_ms_;
  d.pressure_level = resources_.pressure_level();
  d.conversation_deletion_status = "Unavailable";

  if (!memory_store_v2_) {
    d.status = MemoryUiStatus::StorageUnavailable;
    d.storage_root = "Unavailable";
    d.issues.push_back("Persistent memory store is not initialized.");
    return d;
  }

  const auto health = memory_store_v2_->health_report();
  const auto usage = memory_store_v2_->storage_usage();
  const auto schema = memory_store_v2_->schema_metadata();

  d.storage_root = memory_store_v2_->memory_root().empty()
                       ? std::string("Unavailable")
                       : memory_store_v2_->memory_root();
  d.schema_version = schema.schema_version;
  d.general_records = usage.general_records;
  d.game_records_total = usage.game_records;
  d.game_files = usage.game_files;
  d.active_episodic_messages = usage.episodic_messages;
  d.archived_episodic_messages = usage.episodic_archived_messages;
  d.archive_segments = usage.episodic_archive_files;
  d.episodic_summaries = usage.episodic_summaries;
  d.healthy = health.healthy;
  d.writable = health.writable;
  d.memory_only_mode = memory_store_v2_->is_memory_only_mode();
  d.recovered_from_backup = health.recovered_from_backup;
  d.migration_verified = schema.migration_verified;
  d.migrated_from_v1 = schema.migrated_from_v1;
  d.legacy_writes_retired = legacy_writes_retired_;
  d.quarantined_files = health.quarantined_files;
  d.corrupt_files_detected = health.corrupt_files_detected;
  d.orphaned_temp_files = health.orphaned_temp_files;
  d.last_compaction_ms = schema.last_compaction_ms;
  d.cache_budget_bytes = usage.cache_budget_bytes;
  d.search_buffer_budget_bytes = usage.search_buffer_budget_bytes;
  d.issues = health.issues;

  d.storage_bytes_measured = (!d.memory_only_mode && !memory_store_v2_->memory_root().empty() &&
                              (usage.total_bytes > 0 || health.writable));
  d.storage_bytes = d.storage_bytes_measured ? usage.total_bytes : 0;

  if (memory_retriever_) {
    d.retriever_cache_bytes = memory_retriever_->estimated_cache_bytes();
    d.retriever_cache_suspended = memory_retriever_->is_cache_suspended();
  }

  if (d.memory_only_mode || !d.writable) {
    d.status = MemoryUiStatus::StorageUnavailable;
  } else if (d.corrupt_files_detected > 0) {
    d.status = MemoryUiStatus::CorruptRecord;
  } else if (d.pressure_level == orbit::PressureLevel::Critical) {
    d.status = MemoryUiStatus::PressureLimited;
  } else {
    d.status = MemoryUiStatus::Loaded;
  }
  return d;
}

void OrbitApp::refresh_memory_views_locked() {
  cached_memory_overview_ = build_memory_overview_locked();
  cached_memory_diagnostics_ = build_memory_diagnostics_locked();
}

MemoryOverviewView OrbitApp::memory_overview() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return build_memory_overview_locked();
}

MemoryDiagnosticsView OrbitApp::memory_diagnostics() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return build_memory_diagnostics_locked();
}

MemoryPageResult<MemoryRecordView> OrbitApp::list_personal_memories_page(
    orbit::MemoryScope scope,
    std::size_t offset,
    std::size_t limit) const {
  MemoryPageResult<MemoryRecordView> page;
  page.offset = offset;
  page.limit = std::clamp<std::size_t>(limit == 0 ? 7 : limit, 1, 64);

  if (scope != orbit::MemoryScope::General && scope != orbit::MemoryScope::Game) {
    page.status = MemoryUiStatus::OperationFailed;
    page.is_error = true;
    page.message = "Invalid personal memory scope.";
    return page;
  }

  std::string game_id;
  orbit::IPersistentMemoryStore* store = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    game_id = active_game_id_;
    store = memory_store_v2_.get();
  }

  if (!store) {
    page.status = MemoryUiStatus::StorageUnavailable;
    page.is_error = true;
    page.message = "Memory storage is unavailable.";
    return page;
  }

  if (scope == orbit::MemoryScope::Game) {
    if (game_id.empty() || !orbit::is_valid_game_id(game_id)) {
      page.status = MemoryUiStatus::Empty;
      page.message = "No active game selected. Select a game in Library to view game memories.";
      return page;
    }
  }

  std::vector<orbit::MemoryRecord> records;
  const auto res = store->list_records(
      scope, scope == orbit::MemoryScope::Game ? game_id : std::string(), records);
  if (!res.ok) {
    page.status = (res.status == orbit::MemoryStoreStatus::IoError ||
                   res.status == orbit::MemoryStoreStatus::NotInitialized)
                      ? MemoryUiStatus::StorageUnavailable
                      : MemoryUiStatus::OperationFailed;
    page.is_error = true;
    page.message = res.error;
    return page;
  }

  // Defensive scope/game filter.
  std::vector<orbit::MemoryRecord> filtered;
  filtered.reserve(records.size());
  for (auto& r : records) {
    if (r.scope != scope) continue;
    if (scope == orbit::MemoryScope::General && !r.game_id.empty()) continue;
    if (scope == orbit::MemoryScope::Game && r.game_id != game_id) continue;
    filtered.push_back(std::move(r));
  }

  std::sort(filtered.begin(), filtered.end(),
            [](const orbit::MemoryRecord& a, const orbit::MemoryRecord& b) {
              if (a.pinned != b.pinned) return a.pinned > b.pinned;
              const std::int64_t ta = a.updated_at_ms > 0 ? a.updated_at_ms : a.created_at_ms;
              const std::int64_t tb = b.updated_at_ms > 0 ? b.updated_at_ms : b.created_at_ms;
              if (ta != tb) return ta > tb;
              return a.id < b.id;
            });

  page.total_count = filtered.size();
  if (filtered.empty()) {
    page.status = store->is_memory_only_mode() ? MemoryUiStatus::StorageUnavailable
                                               : MemoryUiStatus::Empty;
    page.message = scope == orbit::MemoryScope::Game
                       ? ("No saved memories for " + game_id + ".")
                       : "No general personal memories saved yet.";
    return page;
  }

  const std::size_t start = std::min(offset, filtered.size());
  const std::size_t end = std::min(start + page.limit, filtered.size());
  page.items.reserve(end - start);
  for (std::size_t i = start; i < end; ++i) {
    const auto& r = filtered[i];
    MemoryRecordView v;
    v.id = r.id;
    v.scope = r.scope;
    v.game_id = r.game_id;
    v.conversation_id = r.conversation_id;
    v.category = r.category;
    v.text = r.text;
    v.importance = r.importance;
    v.pinned = r.pinned;
    v.created_at_ms = r.created_at_ms;
    v.updated_at_ms = r.updated_at_ms;
    v.last_accessed_ms = r.last_accessed_ms;
    v.access_count = r.access_count;
    v.source = r.source;
    v.provenance = r.provenance;
    v.content_hash = r.content_hash;
    page.items.push_back(std::move(v));
  }

  const auto health = store->health_report();
  if (store->is_memory_only_mode()) {
    page.status = MemoryUiStatus::StorageUnavailable;
    page.message = "Memory-only fallback mode active (changes are not persisted).";
  } else if (health.corrupt_files_detected > 0) {
    page.status = MemoryUiStatus::CorruptRecord;
    page.message = "Corrupt record file detected; see Diagnostics.";
  } else {
    page.status = MemoryUiStatus::Loaded;
  }
  return page;
}

MemoryPageResult<EpisodicMessageView> OrbitApp::list_episodic_messages_page(
    bool archived_only,
    std::size_t offset,
    std::size_t limit) const {
  MemoryPageResult<EpisodicMessageView> page;
  page.offset = offset;
  page.limit = std::clamp<std::size_t>(limit == 0 ? 7 : limit, 1, 64);

  std::string conv_id;
  orbit::IPersistentMemoryStore* store = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    conv_id = config_.conversation_id;
    store = memory_store_v2_.get();
  }

  if (!store) {
    page.status = MemoryUiStatus::StorageUnavailable;
    page.is_error = true;
    page.message = "Memory storage is unavailable.";
    return page;
  }
  if (conv_id.empty()) {
    page.status = MemoryUiStatus::Empty;
    page.message = "No active conversation.";
    return page;
  }

  if (!archived_only) {
    std::vector<orbit::EpisodicMessageRecord> msgs;
    std::size_t total = 0;
    const auto res = store->list_episodic_messages_range(
        conv_id, offset, page.limit, /*include_archived=*/false, msgs, &total);
    if (!res.ok) {
      page.status = MemoryUiStatus::OperationFailed;
      page.is_error = true;
      page.message = res.error;
      return page;
    }
    page.total_count = total;
    page.items.reserve(msgs.size());
    for (const auto& m : msgs) {
      if (m.conversation_id != conv_id) continue;
      EpisodicMessageView v;
      v.conversation_id = m.conversation_id;
      v.game_id = m.game_id;
      v.message_id = m.message.id;
      v.role = m.message.role;
      v.content = m.message.content;
      v.timestamp_ms = m.message.timestamp_ms;
      v.is_archived = false;
      v.is_fallback = m.message.is_fallback;
      page.items.push_back(std::move(v));
    }
    page.status = total == 0 ? MemoryUiStatus::Empty : MemoryUiStatus::Loaded;
    if (total == 0) page.message = "No active episodic messages for this conversation.";
    return page;
  }

  // Archived-only bounded slice: never load the entire archive into UI memory.
  std::vector<orbit::EpisodicArchiveSegmentInfo> segs;
  const auto seg_res = store->list_episodic_archive_segments(conv_id, segs);
  if (!seg_res.ok) {
    page.status = MemoryUiStatus::OperationFailed;
    page.is_error = true;
    page.message = seg_res.error;
    return page;
  }
  std::size_t archived_total = 0;
  for (const auto& s : segs) archived_total += s.message_count;
  page.total_count = archived_total;
  if (archived_total == 0) {
    page.status = MemoryUiStatus::Empty;
    page.message = "No archived episodic segments for this conversation.";
    return page;
  }

  // Store range ordering is archive segments oldest-first, then active messages.
  // Verify exact range ordering by querying archived_total vs combined_total.
  std::vector<orbit::EpisodicMessageRecord> slice;
  std::size_t combined_total = 0;
  const std::size_t safe_offset = std::min(offset, archived_total);
  const std::size_t bounded_limit =
      std::min(page.limit, archived_total - safe_offset);
  const auto rr = store->list_episodic_messages_range(
      conv_id, safe_offset, bounded_limit, /*include_archived=*/true, slice, &combined_total);
  if (!rr.ok) {
    page.status = MemoryUiStatus::OperationFailed;
    page.is_error = true;
    page.message = rr.error;
    return page;
  }

  auto segment_for_index = [&segs](std::size_t idx) -> std::string {
    std::size_t cursor = 0;
    for (const auto& s : segs) {
      if (idx < cursor + s.message_count) return s.segment_file;
      cursor += s.message_count;
    }
    return {};
  };

  page.items.reserve(slice.size());
  for (std::size_t i = 0; i < slice.size(); ++i) {
    const auto& m = slice[i];
    if (m.conversation_id != conv_id) continue;
    EpisodicMessageView v;
    v.conversation_id = m.conversation_id;
    v.game_id = m.game_id;
    v.message_id = m.message.id;
    v.role = m.message.role;
    v.content = m.message.content;
    v.timestamp_ms = m.message.timestamp_ms;
    v.is_archived = true;
    v.segment_file = segment_for_index(safe_offset + i);
    v.is_fallback = m.message.is_fallback;
    page.items.push_back(std::move(v));
  }
  page.status = page.items.empty() ? MemoryUiStatus::Empty : MemoryUiStatus::Loaded;
  return page;
}

std::vector<EpisodicArchiveSegmentView> OrbitApp::list_episodic_archive_segments() const {
  std::vector<EpisodicArchiveSegmentView> out;
  std::string conv_id;
  orbit::IPersistentMemoryStore* store = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    conv_id = config_.conversation_id;
    store = memory_store_v2_.get();
  }
  if (!store || conv_id.empty()) return out;
  std::vector<orbit::EpisodicArchiveSegmentInfo> segs;
  if (!store->list_episodic_archive_segments(conv_id, segs).ok) return out;
  out.reserve(segs.size());
  for (const auto& s : segs) {
    EpisodicArchiveSegmentView v;
    v.conversation_id = s.conversation_id;
    v.segment_index = s.segment_index;
    v.segment_file = s.segment_file;
    v.message_count = s.message_count;
    v.first_timestamp_ms = s.first_timestamp_ms;
    v.last_timestamp_ms = s.last_timestamp_ms;
    out.push_back(std::move(v));
  }
  return out;
}

MemoryPageResult<EpisodicSummaryView> OrbitApp::list_episodic_summaries_page(
    const std::string& category_filter,
    std::size_t offset,
    std::size_t limit,
    bool include_supporting_previews) const {
  MemoryPageResult<EpisodicSummaryView> page;
  page.offset = offset;
  page.limit = std::clamp<std::size_t>(limit == 0 ? 7 : limit, 1, 64);

  std::string conv_id;
  std::string game_id;
  orbit::IPersistentMemoryStore* store = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    conv_id = config_.conversation_id;
    game_id = active_game_id_;
    store = memory_store_v2_.get();
  }
  if (!store) {
    page.status = MemoryUiStatus::StorageUnavailable;
    page.is_error = true;
    page.message = "Memory storage is unavailable.";
    return page;
  }

  std::vector<orbit::EpisodicSummary> all;
  const auto res = store->list_episodic_summaries(all);
  if (!res.ok) {
    page.status = MemoryUiStatus::OperationFailed;
    page.is_error = true;
    page.message = res.error;
    return page;
  }

  // Strictly isolate to active conversation and compatible game scope.
  std::vector<orbit::EpisodicSummary> scoped;
  std::unordered_map<std::string, std::string> superseded_by;
  for (const auto& s : all) {
    if (s.conversation_id != conv_id) continue;
    if (!s.game_id.empty() && s.game_id != game_id) continue;
    if (!s.supersedes_id.empty()) {
      superseded_by[s.supersedes_id] = s.id;
    }
    scoped.push_back(s);
  }

  std::string norm_filter = lower_copy(trim_copy_ascii(category_filter));
  if (norm_filter == "all") norm_filter.clear();

  std::vector<orbit::EpisodicSummary> filtered;
  filtered.reserve(scoped.size());
  for (const auto& s : scoped) {
    if (!norm_filter.empty() && lower_copy(orbit::to_string(s.category)) != norm_filter) {
      continue;
    }
    filtered.push_back(s);
  }

  std::sort(filtered.begin(), filtered.end(),
            [&superseded_by](const orbit::EpisodicSummary& a, const orbit::EpisodicSummary& b) {
              const bool sa = (superseded_by.find(a.id) != superseded_by.end());
              const bool sb = (superseded_by.find(b.id) != superseded_by.end());
              if (sa != sb) return !sa;  // Current summaries before superseded ones.
              const std::int64_t ta = a.updated_at_ms > 0 ? a.updated_at_ms : a.created_at_ms;
              const std::int64_t tb = b.updated_at_ms > 0 ? b.updated_at_ms : b.created_at_ms;
              if (ta != tb) return ta > tb;
              return a.id < b.id;
            });

  page.total_count = filtered.size();
  if (filtered.empty()) {
    page.status = MemoryUiStatus::Empty;
    page.message = norm_filter.empty()
                       ? "No consolidated summaries yet for this conversation."
                       : ("No summaries in category '" + norm_filter + "'.");
    return page;
  }

  const std::size_t start = std::min(offset, filtered.size());
  const std::size_t end = std::min(start + page.limit, filtered.size());

  // Collect source IDs needed strictly for the visible page (bounded).
  std::set<std::string> wanted_ids;
  if (include_supporting_previews) {
    for (std::size_t i = start; i < end; ++i) {
      for (const auto& sid : filtered[i].source_message_ids) {
        if (!sid.empty()) wanted_ids.insert(sid);
      }
    }
  }

  std::unordered_map<std::string, EpisodicSourceMessagePreview> msg_lookup;
  if (!wanted_ids.empty() && !conv_id.empty()) {
    std::vector<orbit::EpisodicArchiveSegmentInfo> segs;
    std::size_t archived_total = 0;
    if (store->list_episodic_archive_segments(conv_id, segs).ok) {
      for (const auto& seg : segs) archived_total += seg.message_count;
    }
    // Scan in bounded 32-message batches until all wanted IDs are resolved or exhausted.
    std::size_t scan_off = 0;
    std::size_t batches = 0;
    while (batches < 64 && msg_lookup.size() < wanted_ids.size()) {
      ++batches;
      std::vector<orbit::EpisodicMessageRecord> batch;
      std::size_t total_msgs = 0;
      if (!store->list_episodic_messages_range(
              conv_id, scan_off, 32, /*include_archived=*/true, batch, &total_msgs).ok ||
          batch.empty()) {
        break;
      }
      for (std::size_t j = 0; j < batch.size(); ++j) {
        const auto& m = batch[j];
        if (m.conversation_id != conv_id) continue;
        if (wanted_ids.count(m.message.id) != 0) {
          EpisodicSourceMessagePreview p;
          p.message_id = m.message.id;
          p.timestamp_ms = m.message.timestamp_ms;
          p.role = m.message.role;
          p.preview = snippet_preview(m.message.content, 110);
          p.is_archived = (scan_off + j) < archived_total;
          p.found = true;
          msg_lookup[m.message.id] = std::move(p);
        }
      }
      scan_off += batch.size();
      if (scan_off >= total_msgs) break;
    }
  }

  page.items.reserve(end - start);
  for (std::size_t i = start; i < end; ++i) {
    const auto& s = filtered[i];
    EpisodicSummaryView v;
    v.id = s.id;
    v.conversation_id = s.conversation_id;
    v.game_id = s.game_id;
    v.category = s.category;
    v.text = s.text;
    v.turn_range_start = s.turn_range_start;
    v.turn_range_end = s.turn_range_end;
    v.message_count = s.message_count;
    v.created_at_ms = s.created_at_ms;
    v.updated_at_ms = s.updated_at_ms;
    v.importance = s.importance;
    v.pinned = s.pinned;
    v.consolidation_version = s.consolidation_version;
    v.supersedes_id = s.supersedes_id;
    auto sit = superseded_by.find(s.id);
    if (sit != superseded_by.end()) {
      v.is_superseded = true;
      v.superseded_by_id = sit->second;
    }
    v.source_message_ids = s.source_message_ids;
    v.source_timestamps_ms = s.source_timestamps_ms;
    if (include_supporting_previews) {
      for (std::size_t k = 0; k < s.source_message_ids.size(); ++k) {
        const auto& sid = s.source_message_ids[k];
        auto lit = msg_lookup.find(sid);
        if (lit != msg_lookup.end()) {
          v.supporting_messages.push_back(lit->second);
        } else {
          EpisodicSourceMessagePreview missing;
          missing.message_id = sid;
          missing.timestamp_ms =
              k < s.source_timestamps_ms.size() ? s.source_timestamps_ms[k] : 0;
          missing.preview = "(Source message unavailable)";
          missing.found = false;
          v.supporting_messages.push_back(std::move(missing));
        }
      }
    }
    page.items.push_back(std::move(v));
  }
  page.status = MemoryUiStatus::Loaded;
  return page;
}

MemorySearchResultView OrbitApp::search_memories(
    const std::string& query,
    MemorySearchScopeFilter scope_filter,
    const std::string& summary_category_filter,
    bool include_messages,
    std::size_t limit) const {
  MemorySearchResultView out;
  out.query = trim_copy_ascii(query);

  std::string conv_id;
  std::string game_id;
  orbit::IMemoryRetriever* retriever = nullptr;
  orbit::PressureLevel pressure = orbit::PressureLevel::Normal;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    conv_id = config_.conversation_id;
    game_id = active_game_id_;
    retriever = memory_retriever_.get();
    pressure = resources_.pressure_level();
  }

  if (!retriever) {
    out.status = MemoryUiStatus::StorageUnavailable;
    out.message = "Memory retriever is unavailable.";
    return out;
  }

  if (pressure == orbit::PressureLevel::Critical) {
    out.status = MemoryUiStatus::PressureLimited;
    out.pressure_limited = true;
    out.message = "Critical memory pressure: search paused to protect system memory.";
    return out;
  }

  if (scope_filter == MemorySearchScopeFilter::Game &&
      (game_id.empty() || !orbit::is_valid_game_id(game_id))) {
    out.status = MemoryUiStatus::Empty;
    out.message = "No active game selected for game-scoped search.";
    return out;
  }

  const std::size_t cap = pressure == orbit::PressureLevel::Elevated
                              ? std::min<std::size_t>(limit == 0 ? 3 : limit,
                                                      orbit::kMemoryMaxResultsElevated)
                              : std::clamp<std::size_t>(limit == 0 ? 12 : limit, 1, 32);
  if (pressure == orbit::PressureLevel::Elevated) {
    out.pressure_limited = true;
  }

  orbit::MemoryQuery mq;
  mq.text = out.query;
  mq.active_game_id = game_id;
  mq.conversation_id = conv_id;
  mq.category = lower_copy(trim_copy_ascii(summary_category_filter));
  if (mq.category == "all") mq.category.clear();
  mq.max_results = cap;
  mq.max_context_bytes = pressure == orbit::PressureLevel::Elevated ? 1024 : 4096;
  mq.include_archived_episodic = true;

  switch (scope_filter) {
    case MemorySearchScopeFilter::General:
      mq.scopes = {orbit::MemoryScope::General};
      mq.include_episodic_messages = false;
      break;
    case MemorySearchScopeFilter::Game:
      mq.scopes = {orbit::MemoryScope::Game};
      mq.include_episodic_messages = false;
      break;
    case MemorySearchScopeFilter::EpisodicSummaries:
      mq.scopes = {orbit::MemoryScope::Episodic};
      mq.include_episodic_messages = false;
      break;
    case MemorySearchScopeFilter::EpisodicMessages:
      mq.scopes = {orbit::MemoryScope::Episodic};
      mq.include_episodic_messages = true;
      break;
    case MemorySearchScopeFilter::AllInContext:
    default:
      mq.scopes = {orbit::MemoryScope::General, orbit::MemoryScope::Episodic};
      if (!game_id.empty() && orbit::is_valid_game_id(game_id)) {
        mq.scopes.push_back(orbit::MemoryScope::Game);
      }
      mq.include_episodic_messages = include_messages;
      break;
  }

  const auto res = retriever->search(mq, wall_now_ms());
  out.candidates_scanned = res.candidates_scanned;
  out.excluded_by_scope = res.excluded_by_scope;
  if (!res.result.ok) {
    out.status = MemoryUiStatus::OperationFailed;
    out.message = res.result.error;
    return out;
  }

  // Build lowercase query tokens for strict UI search matching so recency/importance
  // fallback candidates from MemoryRetriever do not masquerade as matches in Search UI.
  std::vector<std::string> query_tokens;
  if (!out.query.empty()) {
    const std::string q_lower = lower_copy(out.query);
    std::string cur;
    for (unsigned char ch : q_lower) {
      if (std::isalnum(ch) || ch >= 0x80) {
        cur.push_back(static_cast<char>(ch));
      } else if (!cur.empty()) {
        query_tokens.push_back(std::move(cur));
        cur.clear();
      }
    }
    if (!cur.empty()) query_tokens.push_back(std::move(cur));
  }
  const auto matches_ui_query = [&](const std::string& text, const std::string& category) {
    if (query_tokens.empty()) return true;
    const std::string hay = lower_copy(text + " " + category);
    for (const auto& tok : query_tokens) {
      if (hay.find(tok) == std::string::npos) return false;
    }
    return true;
  };

  for (const auto& h : res.hits) {
    if (scope_filter == MemorySearchScopeFilter::EpisodicMessages && !h.is_message) continue;
    if (scope_filter == MemorySearchScopeFilter::EpisodicSummaries && !h.is_summary) continue;

    MemorySearchHitView v;
    v.scope = h.scope;
    v.score = h.score;
    v.is_summary = h.is_summary;
    v.is_message = h.is_message;
    v.is_archived = h.is_archived;

    if (h.is_summary) {
      if (h.summary.conversation_id != conv_id) continue;
      if (!h.summary.game_id.empty() && h.summary.game_id != game_id) continue;
      v.id = h.summary.id;
      v.game_id = h.summary.game_id;
      v.conversation_id = h.summary.conversation_id;
      v.category = orbit::to_string(h.summary.category);
      v.text = h.summary.text;
      v.pinned = h.summary.pinned;
      v.timestamp_ms = h.summary.updated_at_ms > 0 ? h.summary.updated_at_ms
                                                   : h.summary.created_at_ms;
    } else if (h.is_message) {
      if (h.episodic_message.conversation_id != conv_id) continue;
      v.id = h.episodic_message.message.id;
      v.game_id = h.episodic_message.game_id;
      v.conversation_id = h.episodic_message.conversation_id;
      v.category = h.is_archived ? "archived" : "active";
      v.text = h.episodic_message.message.content;
      v.timestamp_ms = h.episodic_message.message.timestamp_ms;
    } else {
      if (h.scope == orbit::MemoryScope::Game && h.record.game_id != game_id) continue;
      if (h.scope == orbit::MemoryScope::General && !h.record.game_id.empty()) continue;
      v.id = h.record.id;
      v.game_id = h.record.game_id;
      v.conversation_id = h.record.conversation_id;
      v.category = h.record.category;
      v.text = h.record.text;
      v.pinned = h.record.pinned;
      v.timestamp_ms = h.record.updated_at_ms > 0 ? h.record.updated_at_ms
                                                  : h.record.created_at_ms;
    }
    if (!matches_ui_query(v.text, v.category)) continue;
    out.hits.push_back(std::move(v));
  }

  if (out.hits.empty()) {
    out.status = out.query.empty() ? MemoryUiStatus::Empty : MemoryUiStatus::SearchNoResults;
    out.message = out.query.empty() ? "No matching memories available."
                                    : ("No matches for \"" + out.query + "\".");
  } else {
    out.status = out.pressure_limited ? MemoryUiStatus::PressureLimited : MemoryUiStatus::Loaded;
    if (out.pressure_limited) {
      out.message = "Results limited due to elevated memory pressure.";
    }
  }
  return out;
}

MemoryOpResult OrbitApp::edit_personal_memory(
    orbit::MemoryScope scope,
    const std::string& expected_game_id,
    const std::string& id,
    const std::string& new_text) {
  MemoryOpResult op;
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }

  if (scope != orbit::MemoryScope::General && scope != orbit::MemoryScope::Game) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Only General and Game personal memories can be edited.";
    op.message = op.error;
    return op;
  }

  const std::string trimmed = trim_copy_ascii(new_text);
  if (trimmed.empty()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Memory text cannot be empty.";
    op.message = op.error;
    return op;
  }
  if (!orbit::is_valid_utf8(trimmed)) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Memory text contains invalid UTF-8.";
    op.message = op.error;
    return op;
  }
  if (trimmed.size() > orbit::kMaxMemoryTextBytes) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Memory text exceeds " + std::to_string(orbit::kMaxMemoryTextBytes) + " bytes.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  std::string target_game;
  if (scope == orbit::MemoryScope::Game) {
    if (active_game_id_.empty() || !orbit::is_valid_game_id(active_game_id_) ||
        expected_game_id != active_game_id_) {
      op.status = MemoryUiStatus::OperationFailed;
      op.error = "Game memory edit rejected: active game scope mismatch.";
      op.message = op.error;
      set_memory_action_message_locked(op.error, op.status);
      return op;
    }
    target_game = active_game_id_;
  } else if (!expected_game_id.empty()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "General memory edit rejected: unexpected game ID.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  orbit::MemoryRecord rec;
  const auto gr = memory_store_v2_->get_record(scope, target_game, id, rec);
  if (!gr.ok) {
    op.status = gr.status == orbit::MemoryStoreStatus::NotFound
                    ? MemoryUiStatus::OperationFailed
                    : MemoryUiStatus::StorageUnavailable;
    op.error = gr.error.empty() ? "Memory record not found." : gr.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  // Preserve id, scope, game_id, conversation_id, category, created_at_ms, pin, provenance, importance.
  rec.text = trimmed;
  rec.content_hash.clear();  // Store recalculates SHA-256 deterministically.
  const std::int64_t now = wall_now_ms();
  rec.updated_at_ms = now > rec.created_at_ms ? now : (rec.created_at_ms + 1);

  const auto ur = memory_store_v2_->update_record(rec);
  if (!ur.ok) {
    op.status = ur.status == orbit::MemoryStoreStatus::IoError
                    ? MemoryUiStatus::StorageUnavailable
                    : MemoryUiStatus::OperationFailed;
    op.error = ur.error;
    op.message = op.error;
    last_memory_error_ = ur.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  if (memory_retriever_) {
    memory_retriever_->release_cache(orbit::PressureLevel::Normal, "memory_edited");
  }
  if (conversation_) {
    std::string reload_err;
    conversation_->load(reload_err);
  }
  last_memory_error_.clear();
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.affected_id = id;
  op.message = "Memory updated.";
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

MemoryOpResult OrbitApp::set_personal_memory_pinned(
    orbit::MemoryScope scope,
    const std::string& expected_game_id,
    const std::string& id,
    bool pinned) {
  MemoryOpResult op;
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }
  if (scope != orbit::MemoryScope::General && scope != orbit::MemoryScope::Game) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Only General and Game personal memories can be pinned.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  std::string target_game;
  if (scope == orbit::MemoryScope::Game) {
    if (active_game_id_.empty() || expected_game_id != active_game_id_) {
      op.status = MemoryUiStatus::OperationFailed;
      op.error = "Pin rejected: active game scope mismatch.";
      op.message = op.error;
      set_memory_action_message_locked(op.error, op.status);
      return op;
    }
    target_game = active_game_id_;
  } else if (!expected_game_id.empty()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Pin rejected: unexpected game ID for General scope.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  orbit::MemoryRecord rec;
  const auto gr = memory_store_v2_->get_record(scope, target_game, id, rec);
  if (!gr.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = gr.error.empty() ? "Memory record not found." : gr.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  rec.pinned = pinned;
  const std::int64_t now = wall_now_ms();
  rec.updated_at_ms = now > rec.created_at_ms ? now : (rec.created_at_ms + 1);
  const auto ur = memory_store_v2_->update_record(rec);
  if (!ur.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = ur.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  if (memory_retriever_) {
    memory_retriever_->release_cache(orbit::PressureLevel::Normal, "memory_pin_updated");
  }
  if (conversation_) {
    std::string reload_err;
    conversation_->load(reload_err);
  }
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.affected_id = id;
  op.message = pinned ? "Memory pinned." : "Memory unpinned.";
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

MemoryOpResult OrbitApp::delete_personal_memory(
    orbit::MemoryScope scope,
    const std::string& expected_game_id,
    const std::string& id,
    bool confirmed) {
  MemoryOpResult op;
  if (!confirmed) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Explicit confirmation required before deleting a memory.";
    op.message = op.error;
    return op;
  }
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }
  if (scope != orbit::MemoryScope::General && scope != orbit::MemoryScope::Game) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Invalid personal memory scope for deletion.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  std::string target_game;
  if (scope == orbit::MemoryScope::Game) {
    if (active_game_id_.empty() || !orbit::is_valid_game_id(active_game_id_) ||
        expected_game_id != active_game_id_) {
      op.status = MemoryUiStatus::OperationFailed;
      op.error = "Delete rejected: active game scope mismatch.";
      op.message = op.error;
      set_memory_action_message_locked(op.error, op.status);
      return op;
    }
    target_game = active_game_id_;
  } else if (!expected_game_id.empty()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Delete rejected: unexpected game ID for General scope.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  // Confirm record exists in the exact requested scope before removing.
  orbit::MemoryRecord existing;
  const auto gr = memory_store_v2_->get_record(scope, target_game, id, existing);
  if (!gr.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Selected memory no longer exists in this scope.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  const auto rm = memory_store_v2_->remove_record(scope, target_game, id);
  if (!rm.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = rm.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  if (memory_retriever_) {
    memory_retriever_->release_cache(orbit::PressureLevel::Normal, "memory_deleted");
  }
  if (conversation_) {
    std::string reload_err;
    conversation_->load(reload_err);
  }
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.affected_id = id;
  op.message = scope == orbit::MemoryScope::Game ? "Game memory deleted."
                                                  : "General memory deleted.";
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

MemoryOpResult OrbitApp::delete_episodic_summary(const std::string& id, bool confirmed) {
  MemoryOpResult op;
  if (!confirmed) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Explicit confirmation required before deleting a summary.";
    op.message = op.error;
    return op;
  }
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  std::vector<orbit::EpisodicSummary> all;
  if (!memory_store_v2_->list_episodic_summaries(all).ok) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Unable to read episodic summaries.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  bool found_in_scope = false;
  for (const auto& s : all) {
    if (s.id == id) {
      if (s.conversation_id != config_.conversation_id ||
          (!s.game_id.empty() && s.game_id != active_game_id_)) {
        op.status = MemoryUiStatus::OperationFailed;
        op.error = "Summary belongs to a different conversation or game scope.";
        op.message = op.error;
        set_memory_action_message_locked(op.error, op.status);
        return op;
      }
      found_in_scope = true;
      break;
    }
  }
  if (!found_in_scope) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Summary not found.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  // Strictly deletes the summary ONLY; source messages remain intact.
  const auto rm = memory_store_v2_->remove_episodic_summary(id);
  if (!rm.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = rm.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  if (memory_retriever_) {
    memory_retriever_->release_cache(orbit::PressureLevel::Normal, "summary_deleted");
  }
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.affected_id = id;
  op.message = "Summary deleted. Source messages were preserved.";
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

MemoryOpResult OrbitApp::delete_episodic_message_and_invalidate(
    const std::string& conversation_id,
    const std::string& message_id,
    bool confirmed) {
  MemoryOpResult op;
  if (!confirmed) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Explicit confirmation required before deleting an episodic message.";
    op.message = op.error;
    return op;
  }
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }
  if (conversation_id != config_.conversation_id) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Cannot delete message from a different conversation.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  orbit::EpisodicConsolidator consolidator(*memory_store_v2_, &resources_);
  orbit::EpisodicConsolidationConfig cfg;
  cfg.now_ms = wall_now_ms();
  const auto cres = consolidator.invalidate_for_deleted_message(
      conversation_id, message_id, cfg, memory_retriever_.get());
  if (!cres.result.ok) {
    op.status = cres.aborted_memory_pressure ? MemoryUiStatus::PressureLimited
                                             : MemoryUiStatus::OperationFailed;
    op.error = cres.result.error.empty() ? cres.reason : cres.result.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    refresh_snapshot_locked();
    return op;
  }

  last_consolidation_ms_ = cfg.now_ms;
  if (conversation_) {
    std::string reload_err;
    conversation_->load(reload_err);
  }
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.affected_id = message_id;
  op.message = "Message deleted; " + std::to_string(cres.summaries_invalidated) +
               " dependent " + (cres.summaries_invalidated == 1 ? "summary" : "summaries") +
               " invalidated.";
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

MemoryOpResult OrbitApp::delete_conversation_unsupported() const {
  MemoryOpResult op;
  op.ok = false;
  op.status = MemoryUiStatus::OperationFailed;
  op.error = "Full conversation deletion is unavailable in the current storage interface.";
  op.message = op.error;
  return op;
}

MemoryOpResult OrbitApp::consolidate_active_conversation() {
  MemoryOpResult op;
  AtomicBoolGuard guard(memory_op_in_progress_);
  if (!guard.acquired()) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = "Another memory operation is already in progress.";
    op.message = op.error;
    return op;
  }

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !memory_store_v2_) {
    op.status = MemoryUiStatus::StorageUnavailable;
    op.error = "Memory store is not initialized.";
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    return op;
  }

  orbit::EpisodicConsolidator consolidator(*memory_store_v2_, &resources_);
  orbit::EpisodicConsolidationConfig cfg;
  cfg.now_ms = wall_now_ms();
  const auto cres = consolidator.consolidate_conversation(config_.conversation_id, cfg);
  if (cres.aborted_memory_pressure) {
    op.status = MemoryUiStatus::PressureLimited;
    op.error = cres.reason.empty() ? "Consolidation deferred due to memory pressure."
                                   : cres.reason;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    refresh_snapshot_locked();
    return op;
  }
  if (!cres.result.ok) {
    op.status = MemoryUiStatus::OperationFailed;
    op.error = cres.result.error.empty() ? "Consolidation failed." : cres.result.error;
    op.message = op.error;
    set_memory_action_message_locked(op.error, op.status);
    refresh_snapshot_locked();
    return op;
  }

  last_consolidation_ms_ = cfg.now_ms;
  if (memory_retriever_) {
    memory_retriever_->release_cache(orbit::PressureLevel::Normal, "episodic_consolidated");
  }
  op.ok = true;
  op.status = MemoryUiStatus::OperationSuccess;
  op.message = cres.idempotent_noop
                   ? "Summaries already up to date."
                   : ("Consolidated " + std::to_string(cres.summaries_after) + " summaries.");
  set_memory_action_message_locked(op.message, op.status);
  refresh_snapshot_locked();
  return op;
}

// ---- Phase 2.7F: Voice UI & Push-to-Talk façade methods ----

bool OrbitApp::start_voice_ptt(std::string* error_out) {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || shutting_down_.load() || !voice_ui_) {
      if (error_out) *error_out = "ORBIT voice is not initialized";
      return false;
    }
    vui = voice_ui_.get();
  }
  const bool ok = vui->start_ptt(/*use_input_adapter=*/true, error_out);
  if (!ok && error_out && !error_out->empty()) {
    platform_.log("voice ptt start rejected: " + *error_out);
  }
  return ok;
}

bool OrbitApp::release_voice_ptt(bool async, std::string* error_out) {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || shutting_down_.load() || !voice_ui_) {
      if (error_out) *error_out = "ORBIT voice is not initialized";
      return false;
    }
    vui = voice_ui_.get();
  }
  return vui->release_ptt(async, error_out);
}

void OrbitApp::cancel_voice() {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vui = voice_ui_.get();
  }
  if (vui != nullptr) {
    vui->cancel("cancelled");
  }
}

void OrbitApp::reset_voice_state() {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vui = voice_ui_.get();
  }
  if (vui != nullptr) {
    vui->reset_to_idle();
  }
}

bool OrbitApp::edit_voice_transcription(const std::string& text, std::string* error_out) {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || shutting_down_.load() || !voice_ui_) {
      if (error_out) *error_out = "ORBIT voice is not initialized";
      return false;
    }
    vui = voice_ui_.get();
  }
  return vui->update_pending_transcription(text, error_out);
}

bool OrbitApp::submit_voice_transcription(std::string* error_out) {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!initialized_.load() || shutting_down_.load() || !voice_ui_) {
      if (error_out) *error_out = "ORBIT voice is not initialized";
      return false;
    }
    vui = voice_ui_.get();
  }
  std::string text;
  if (!vui->take_transcription_for_submit(text, error_out)) {
    return false;
  }
  std::string reject;
  if (!submit_ask_async(text, &reject)) {
    if (error_out) *error_out = reject;
    platform_.log("voice transcript submit rejected: " + reject);
    return false;
  }
  return true;
}

void OrbitApp::discard_voice_transcription() {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vui = voice_ui_.get();
  }
  if (vui != nullptr) {
    vui->discard_transcription();
  }
}

void OrbitApp::set_voice_output_enabled(bool enabled) {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vui = voice_ui_.get();
  }
  if (vui != nullptr) {
    vui->set_voice_output_enabled(enabled);
  }
}

bool OrbitApp::is_voice_output_enabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return voice_ui_ ? voice_ui_->is_voice_output_enabled() : false;
}

void OrbitApp::stop_voice_output() {
  orbit::voice::VoiceUiController* vui = nullptr;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    vui = voice_ui_.get();
  }
  if (vui != nullptr) {
    vui->stop_speaking();
  }
}

orbit::voice::VoiceUiSnapshot OrbitApp::voice_snapshot() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return voice_ui_ ? voice_ui_->snapshot() : orbit::voice::VoiceUiSnapshot{};
}

}  // namespace orbit::ps5
