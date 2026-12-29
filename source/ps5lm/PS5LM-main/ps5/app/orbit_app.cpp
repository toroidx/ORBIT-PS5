// SPDX-License-Identifier: GPL-3.0-or-later
#include "orbit_app.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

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

  if (file_exists(paths.config_file)) {
    std::string cfg_err;
    if (!orbit::load_runtime_config(paths.config_file, config_, cfg_err)) {
      platform_.log("config load warning (" + paths.config_file + "): " + cfg_err + "; using defaults");
    }
  }

  // Enforce integrated runtime ownership: loopback llama-server-impl and title-scoped storage.
  config_.memory_path = paths.memory_file;
  config_.games_path = paths.game_notes_file;
  config_.conversation_id = "ps5-main";
  config_.provider.host = "127.0.0.1";
  config_.provider.port = server_port_;
  config_.provider.path_prefix = "/v1";
  config_.provider.model.clear();
  config_.provider.api_key.clear();  // Never loaded from or persisted to orbit_config.json.

  // Persist initial defaults if config file does not yet exist.
  if (!file_exists(paths.config_file)) {
    std::string save_err;
    if (!save_config_without_secret_locked(save_err)) {
      platform_.log("config save warning: " + save_err);
    }
  }

  // Open JSON-only memory store (SQLite3 is not linked on PS5).
  memory_store_ = std::make_unique<orbit::FileMemoryStore>(paths.memory_file);
  if (!memory_store_->open(error_out)) {
    last_error_ = error_out;
    platform_.log("memory store init failed: " + error_out);
    return false;
  }

  // Open atomic JSON game notes store.
  game_notes_ = std::make_unique<orbit::GameNotesManager>();
  if (!game_notes_->open(paths.game_notes_file, error_out)) {
    last_error_ = error_out;
    platform_.log("game notes init failed: " + error_out);
    return false;
  }

  // Initialize conversation manager with ORBIT personality.
  conversation_ = std::make_unique<orbit::ConversationManager>(*memory_store_, *game_notes_, config_.conversation_id);
  conversation_->set_personality(config_.personality);
  if (!conversation_->load(error_out)) {
    last_error_ = error_out;
    platform_.log("conversation load failed: " + error_out);
    return false;
  }

  // Create HTTP transport + OpenAI-compatible provider targeting loopback llama-server-impl.
  transport_ = std::make_unique<orbit::PosixHttpTransport>();
  llm_provider_ = std::make_unique<orbit::OpenAiHttpProvider>(*transport_, config_.provider);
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
  last_retrieved_refs_ = 0;
  last_retrieval_skipped_ = false;
  last_retrieval_reason_.clear();
  refresh_knowledge_status_locked();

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
          sys_prompt = orbit::build_system_prompt(
              conversation_->personality(), conversation_->memories(),
              game_notes_->active_game(), true, true);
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

  last_endpoint_status_ = orbit::EndpointStatus{};
  last_endpoint_status_.state = orbit::EndpointState::Disconnected;
  last_endpoint_status_.message = "Waiting for local llama-server runtime";
  set_status_banner_locked("ORBIT core ready (waiting for local model)");

  refresh_snapshot_locked();
  initialized_.store(true);
  platform_.log("core initialized: backend=" + std::string(memory_store_->backend_name()) +
                " endpoint=127.0.0.1:" + std::to_string(server_port_) +
                "/v1 memories=" + std::to_string(cached_memories_count_) +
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
    set_status_banner_locked("Local inference ready");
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
    set_status_banner_locked(last_endpoint_status_.message);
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
  std::string active_game_id;
  bool auto_fallback = true;
  bool need_probe = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (shutting_down_.load() || !conversation_ || !llm_provider_ || !offline_provider_) {
      result.ok = false;
      result.error = "ORBIT core shutting down";
      return result;
    }
    orbit::ProviderConfig live_cfg = config_.provider;
    live_cfg.api_key = runtime_api_key_;
    llm_provider_->update_config(live_cfg);

    conversation_->set_core_state(orbit::CoreState::Thinking);
    cached_core_state_ = orbit::CoreState::Thinking;
    active_prompt_ = user_text;
    streaming_text_.clear();
    last_error_.clear();
    set_status_banner_locked("Thinking...");
    conv = conversation_.get();
    primary = server_serving_.load() ? static_cast<orbit::IInferenceProvider*>(llm_provider_.get())
                                     : static_cast<orbit::IInferenceProvider*>(offline_provider_.get());
    fallback = offline_provider_.get();
    kb_builder = knowledge_ctx_builder_.get();
    kb_cfg = knowledge_config_;
    if (game_notes_ && game_notes_->active_game() != nullptr) {
      active_game_id = game_notes_->active_game()->id;
    }
    auto_fallback = config_.provider.auto_fallback_offline;
    need_probe = server_serving_.load() && discovered_model_.empty();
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
    needs_gpu = (primary != offline_provider_.get());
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
                                   kb_builder != nullptr ? &kb_ctx : nullptr);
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
    if (llm_provider_) {
      discovered_model_ = llm_provider_->discovered_model();
    }
    last_retrieved_refs_ = kb_ctx.has_context() ? kb_ctx.entries_included : 0;
    last_retrieval_skipped_ = kb_ctx.skipped;
    last_retrieval_reason_ = kb_ctx.reason;
    refresh_knowledge_status_locked();
    if (result.ok) {
      last_error_.clear();
      last_assistant_reply_ = result.assistant_message.content;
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
    } else {
      last_error_ = result.error;
      last_endpoint_status_ = result.provider_status;
      set_status_banner_locked("Inference error: " + truncate_for_log(result.error, 64));
    }
    refresh_snapshot_locked();
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }

  emit_core_state(orbit::CoreState::Idle);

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
    if (res.ok) {
      platform_.notify(res.assistant_message.is_fallback
                           ? "ORBIT (offline): reply ready"
                           : "ORBIT: reply ready");
    } else {
      platform_.notify("ORBIT: request failed, see app.log");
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
  if (!initialized_.load() || !conversation_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  const bool ok = conversation_->add_memory(text, category, pinned, error_out);
  if (ok) {
    refresh_snapshot_locked();
    platform_.log("memory saved (" + category + "): \"" + truncate_for_log(text, 96) + "\"");
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }
  return ok;
}

bool OrbitApp::forget_memory(const std::string& id, std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !conversation_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  const bool ok = conversation_->delete_memory(id, error_out);
  if (ok) {
    refresh_snapshot_locked();
    platform_.log("memory deleted: id=" + id);
    std::string status_err;
    atomic_write_text(platform_.paths().status_file, write_status_report_locked(), status_err);
  }
  return ok;
}

bool OrbitApp::set_active_game(const std::string& id_or_title, std::string& error_out) {
  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_.load() || !game_notes_) {
    error_out = "ORBIT core is not initialized";
    return false;
  }
  if (game_notes_->set_active_game(id_or_title)) {
    last_retrieved_refs_ = 0;
    last_retrieval_skipped_ = false;
    last_retrieval_reason_.clear();
    refresh_knowledge_status_locked();
    refresh_snapshot_locked();
    return true;
  }
  for (const auto& g : game_notes_->games()) {
    if (g.title == id_or_title && game_notes_->set_active_game(g.id)) {
      last_retrieved_refs_ = 0;
      last_retrieval_skipped_ = false;
      last_retrieval_reason_.clear();
      refresh_knowledge_status_locked();
      refresh_snapshot_locked();
      return true;
    }
  }
  error_out = "Game profile not found: " + id_or_title;
  return false;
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
  snap.backend_name = memory_store_ ? memory_store_->backend_name() : "none";
  snap.status_banner = status_banner_;
  snap.last_error = last_error_;
  snap.active_prompt = active_prompt_;
  snap.streaming_text = streaming_text_;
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
  return snap;
}

std::string OrbitApp::status_summary() const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::ostringstream oss;
  oss << "init=" << (initialized_.load() ? "yes" : "no")
      << " serving=" << (server_serving_.load() ? "yes" : "no")
      << " busy=" << (busy_.load() ? "yes" : "no")
      << " endpoint=127.0.0.1:" << server_port_ << "/v1"
      << " state=" << orbit::to_string(last_endpoint_status_.state)
      << " model=" << (loaded_model_hint_.empty() ? "(none)" : loaded_model_hint_)
      << " tone=" << orbit::tone_to_string(config_.personality.tone)
      << " memories=" << cached_memories_count_
      << " messages=" << cached_messages_count_
      << " games=" << cached_games_count_
      << " backend=" << (memory_store_ ? memory_store_->backend_name() : "none")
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
  std::string active_game_id;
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
    if (game_notes_->active_game() != nullptr) {
      active_game_id = game_notes_->active_game()->id;
    }
    // Static text-only system prompt + text-only history preserves patch 0104 prefix KV cache.
    sys_prompt = orbit::build_system_prompt(
        conversation_->personality(), conversation_->memories(),
        game_notes_->active_game(), true, true);
    history = conversation_->build_context_window();
  }

  // Retrieve bounded offline game knowledge for the active game so visual + knowledge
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
                               kb_ctx.has_context() ? kb_ctx.formatted_block : std::string());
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
    sys_prompt = orbit::build_system_prompt(
        conversation_->personality(), conversation_->memories(),
        game_notes_->active_game(), true, true);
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
  resources_.set_model_budget(budget);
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
  if (!initialized_.load() && !worker_active_.load() && !lan_ingest_.is_running()) {
    return;
  }
  shutting_down_.store(true);
  observation_.stop();
  scheduler_.cancel_active_background("shutdown");
  lan_ingest_.stop();
  visual_buffer_.disable();
  join_worker_if_needed();

  std::lock_guard<std::mutex> turn_lock(turn_mutex_);
  std::lock_guard<std::mutex> lock(mutex_);
  if (initialized_.load()) {
    std::string err;
    save_config_without_secret_locked(err);
    if (game_notes_) {
      game_notes_->save(err);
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
  initialized_.store(false);
}

void OrbitApp::join_worker_if_needed() {
  if (worker_) {
    worker_->join();
    worker_.reset();
  }
  worker_active_.store(false);
}

void OrbitApp::set_status_banner_locked(const std::string& banner) {
  status_banner_ = banner;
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
    cached_games_count_ = game_notes_->games().size();
    cached_active_game_title_ =
        game_notes_->active_game() != nullptr ? game_notes_->active_game()->title : std::string();
  } else {
    cached_games_count_ = 0;
    cached_active_game_title_.clear();
  }
}

void OrbitApp::set_knowledge_context_config(const orbit::KnowledgeContextConfig& cfg) {
  std::lock_guard<std::mutex> lock(mutex_);
  knowledge_config_ = cfg;
}

orbit::KnowledgeContextConfig OrbitApp::knowledge_context_config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return knowledge_config_;
}

void OrbitApp::refresh_active_game_knowledge_status() {
  std::lock_guard<std::mutex> lock(mutex_);
  refresh_knowledge_status_locked();
}

void OrbitApp::refresh_knowledge_status_locked() {
  cached_knowledge_status_ = "none";
  cached_knowledge_entry_count_ = 0;
  if (!knowledge_store_ || !game_notes_ || game_notes_->active_game() == nullptr) {
    return;
  }
  const std::string& gid = game_notes_->active_game()->id;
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

void OrbitApp::emit_core_state(orbit::CoreState state) {
  platform_.audio_output().emit_state_cue(state);
}

bool OrbitApp::save_config_without_secret_locked(std::string& error_out) const {
  orbit::RuntimeConfig sanitized = config_;
  sanitized.provider.api_key.clear();  // Defensive guarantee: never write secrets to disk.
  return orbit::save_runtime_config(platform_.paths().config_file, sanitized, error_out);
}

std::string OrbitApp::write_status_report_locked() const {
  std::ostringstream oss;
  oss << "ORBIT Native Core Status\n"
      << "storage_root: " << platform_.paths().root << "\n"
      << "backend: " << (memory_store_ ? memory_store_->backend_name() : "none") << "\n"
      << "endpoint: 127.0.0.1:" << server_port_ << "/v1\n"
      << "server_serving: " << (server_serving_.load() ? "true" : "false") << "\n"
      << "endpoint_state: " << orbit::to_string(last_endpoint_status_.state) << "\n"
      << "endpoint_message: " << last_endpoint_status_.message << "\n"
      << "model_hint: " << (loaded_model_hint_.empty() ? "(none)" : loaded_model_hint_) << "\n"
      << "discovered_model: "
      << (discovered_model_.empty() ? "(none)" : discovered_model_) << "\n"
      << "auth_mode: " << (runtime_api_key_.empty() ? "none" : "bearer-in-memory") << "\n"
      << "tone: " << orbit::tone_to_string(config_.personality.tone) << "\n"
      << "memories: " << cached_memories_count_ << "\n"
      << "messages: " << cached_messages_count_ << "\n"
      << "games: " << cached_games_count_ << "\n"
      << "knowledge_status: " << cached_knowledge_status_ << "\n"
      << "knowledge_entries: " << cached_knowledge_entry_count_ << "\n"
      << "knowledge_last_refs: " << last_retrieved_refs_ << "\n"
      << "knowledge_last_skipped: " << (last_retrieval_skipped_ ? "true" : "false") << "\n"
      << "banner: " << status_banner_ << "\n";
  if (!last_error_.empty()) {
    oss << "last_error: " << last_error_ << "\n";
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

}  // namespace orbit::ps5
