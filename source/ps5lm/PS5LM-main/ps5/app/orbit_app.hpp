// ORBIT application-level owner for the unified PS5 native homebrew binary.
//
// Integrates ORBIT's portable C++17 core (RuntimeConfig, PersistentMemoryV2,
// GameNotesManager, ConversationManager, PosixHttpTransport, OpenAiHttpProvider,
// OfflineFallbackProvider) with the forked PS5LM llama-server-impl runtime over
// internal loopback HTTP (127.0.0.1:<port>/v1) without duplicating the inference
// engine or persisting runtime API keys to disk.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/config_store.hpp"
#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/inference_scheduler.hpp"
#include "core/knowledge_context.hpp"
#include "core/knowledge_importer.hpp"
#include "core/knowledge_retriever.hpp"
#include "core/knowledge_store.hpp"
#include "core/lan_frame_ingest.hpp"
#include "core/memory_context.hpp"
#include "core/memory_retriever.hpp"
#include "core/memory_store_v2.hpp"
#include "core/observation_controller.hpp"
#include "core/resource_manager.hpp"
#include "core/visual_input.hpp"
#include "orbit_ps5_adapter.hpp"
#include "platform/platform_interfaces.hpp"
#include "providers/multimodal_adapter.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace orbit::ps5 {

// Phase 2.5F copyable Game Library & Knowledge Management view models.
// Intentionally free of EGL/ps5-homebrew-ui types so UI logic stays host-testable.
struct GameLibraryEntryView {
  std::string game_id;
  std::string display_name;
  std::string platform;         // Only shown when supplied by manifest; never fabricated.
  std::string content_version;
  std::uint64_t entry_count = 0;
  std::uint64_t storage_bytes = 0;
  std::uint64_t index_disk_bytes = 0;
  orbit::ManifestStatus manifest_status = orbit::ManifestStatus::Empty;
  std::string index_status = "none";  // none | ready | stale | unavailable
  std::int64_t updated_at_ms = 0;
  bool is_active = false;
};

struct SpoilerDistributionView {
  std::uint64_t none_count = 0;
  std::uint64_t mid_count = 0;
  std::uint64_t late_count = 0;
};

struct GameKnowledgeDetailView {
  bool found = false;
  GameLibraryEntryView summary;
  std::string source;
  std::string license;
  std::string entries_sha256;
  std::vector<std::string> categories;
  std::vector<std::string> tags;
  SpoilerDistributionView spoilers;
  std::uint64_t entries_bytes = 0;
  std::uint64_t manifest_bytes = 0;
  std::uint64_t total_bytes = 0;
  bool index_loaded_in_ram = false;
  bool metadata_healthy = true;
  std::uint32_t corrupt_records = 0;
  std::int64_t last_verified_ms = 0;
  std::string last_error;
};

enum class InboxPackStatus : std::uint8_t {
  Available = 0,
  UnsupportedFormat,
  Valid,
  Invalid,
  DuplicatePack,
  UpdateAvailable,
};

struct InboxPackItem {
  std::string filename;  // Safe basename only (no traversal / slashes).
  std::string full_path;
  std::uint64_t size_bytes = 0;
  orbit::KnowledgeImportFormat format = orbit::KnowledgeImportFormat::Auto;
  bool supported_format = false;
  std::string format_label;
};

struct InboxValidationView {
  bool has_result = false;
  std::string filename;
  InboxPackStatus status = InboxPackStatus::Available;
  std::string game_id;
  std::string display_name;
  std::string content_version;
  std::string description;
  std::uint64_t entry_count = 0;
  std::uint64_t chunks_created = 0;
  std::uint64_t staged_bytes = 0;
  std::uint64_t duplicate_count = 0;
  bool existing_game = false;
  std::string existing_version;
  std::string input_sha256;
  std::string summary;
  std::vector<std::string> errors;
};

enum class KnowledgeImportUiPhase : std::uint8_t {
  Idle = 0,
  Validating,
  Importing,
  Cancelling,
  Completed,
  Cancelled,
  Failed,
};

struct KnowledgeImportUiState {
  KnowledgeImportUiPhase phase = KnowledgeImportUiPhase::Idle;
  std::string filename;
  std::string game_id;
  orbit::KnowledgeImportStage stage = orbit::KnowledgeImportStage::Idle;
  std::uint64_t bytes_processed = 0;
  std::uint64_t total_bytes = 0;
  std::uint64_t entries_processed = 0;
  bool updated_existing = false;
  bool index_invalidated = false;
  std::string message;
  std::vector<std::string> errors;
};

// Lightweight copyable snapshot consumed by the 60 Hz native ORBIT Dashboard.
// Intentionally free of ps5-homebrew-ui types so it can be host-tested directly.
struct OrbitUiSnapshot {
  bool initialized = false;
  bool busy = false;
  bool server_serving = false;
  orbit::CoreState core_state = orbit::CoreState::Idle;
  orbit::EndpointState endpoint_state = orbit::EndpointState::Disconnected;
  std::string endpoint_label = "127.0.0.1:8081/v1";
  std::string active_model;
  std::string tone = "quiet_jarvis";
  std::string backend_name = "json-file";
  std::string status_banner = "Initializing ORBIT core";
  std::string last_error;
  std::string active_prompt;
  std::string streaming_text;
  std::string active_game_id;
  std::string active_game_title;
  std::size_t games_count = 0;
  std::size_t messages_count = 0;
  std::vector<orbit::ChatMessage> visible_messages;
  std::vector<orbit::MemoryEntry> memories;
  // Phase 2.4B visual-input status (honest live state for Dashboard/settings).
  orbit::VisualBufferMode visual_mode = orbit::VisualBufferMode::Disabled;
  bool visual_pressure_suspended = false;
  bool vision_model_ready = false;
  bool lan_ingest_running = false;
  bool photo_probe_opt_in = false;
  std::size_t visual_frame_count = 0;
  std::size_t visual_total_bytes = 0;
  std::string visual_source_name = "none";
  // Phase 2.4C observation controller state (received vs processed separated).
  orbit::ObservationState observation_state = orbit::ObservationState::Disabled;
  bool observation_memory_limited = false;
  bool observation_elevated_pressure = false;
  std::uint32_t observation_configured_interval_ms = 1000;
  std::uint32_t observation_effective_interval_ms = 1000;
  std::uint64_t observation_frames_received = 0;
  std::uint64_t observation_frames_processed = 0;
  std::uint64_t observation_frames_deduplicated = 0;
  std::uint64_t observation_scene_changes = 0;
  std::uint64_t observation_event_candidates = 0;
  std::int64_t observation_last_received_ms = 0;
  std::int64_t observation_last_processed_ms = 0;
  std::string observation_reason = "Observation disabled";
  // Phase 2.4D multimodal capability & aggregate counters (no image bytes).
  bool projector_loaded = false;
  std::string projector_id;
  std::string vision_status_reason = "No compatible vision model/projector (mmproj) loaded";
  std::uint64_t multimodal_requests = 0;
  std::uint64_t multimodal_fallbacks = 0;
  std::uint64_t multimodal_cancelled = 0;
  // Phase 2.5E offline game knowledge retrieval status (no retrieved passages stored).
  std::string active_game_knowledge_status = "none";
  std::uint64_t knowledge_entry_count = 0;
  std::size_t last_retrieved_refs = 0;
  bool last_retrieval_skipped = false;
  std::string last_retrieval_reason;
  // Phase 2.5F Game Library & Knowledge Management state (lightweight metadata only).
  std::vector<GameLibraryEntryView> library_games;
  std::vector<InboxPackItem> inbox_packs;
  InboxValidationView inbox_validation;
  KnowledgeImportUiState knowledge_import;
  orbit::SpoilerLevel knowledge_spoiler_level = orbit::SpoilerLevel::None;
  std::string knowledge_inbox_dir;
  std::string knowledge_last_action_message;
  bool knowledge_last_action_error = false;
  // Phase 2.6D.1 authoritative V2 persistent-memory status & migration state.
  bool memory_v2_authoritative = false;
  bool memory_only_mode = false;
  bool memory_migration_verified = false;
  bool memory_migrated_from_v1 = false;
  bool legacy_writes_retired = false;
  std::string memory_migration_error;
  std::string last_memory_error;
};

// Single application shell owning ORBIT state, config, memory, game notes,
// conversation lifecycle, input dispatch, and clean shutdown.
class OrbitApp {
 public:
  OrbitApp();
  ~OrbitApp();

  OrbitApp(const OrbitApp&) = delete;
  OrbitApp& operator=(const OrbitApp&) = delete;

  // Initializes storage paths, config, JSON memory store, game notes, conversation
  // history, loopback inference provider, and PS5 platform adapters.
  bool init(const std::string& data_root,
            std::uint16_t server_port,
            Ps5HostCallbacks callbacks,
            std::string& error_out);

  // Updates the active loopback llama-server endpoint and in-memory API key.
  // The API key is never written to orbit_config.json.
  void sync_runtime_endpoint(std::uint16_t port,
                             const std::string& loaded_model_hint,
                             const std::string& runtime_api_key,
                             bool server_serving);

  // Drains one queued controller/USB action from the PS5 input adapter.
  orbit::platform::InputAction process_input();

  // Sends a turn synchronously (useful for unit tests and CLI/diagnostic callers).
  orbit::SendTurnResult ask_sync(const std::string& user_text,
                                 std::function<void(const std::string&)> on_delta = nullptr);

  // Dispatches a turn on a dedicated worker thread so the 60 Hz UI loop never blocks.
  // Returns false (with optional reason) if uninitialized, shutting down, or busy.
  bool submit_ask_async(const std::string& user_text, std::string* rejected_reason = nullptr);

  // Persists a local memory entry authoritatively via ConversationManager + MemoryStoreV2.
  // Never falls back silently to legacy orbit_memory.json.
  bool remember(const std::string& text,
                const std::string& category,
                bool pinned,
                std::string& error_out);

  // Deletes a persisted memory entry by ID authoritatively via ConversationManager + MemoryStoreV2.
  bool forget_memory(const std::string& id, std::string& error_out);

  // Switches active game profile by ID or exact title/display_name.
  // Matches either GameNotesManager profiles or registered KnowledgeStore packs.
  // Clears the prior game's retrieval cache without modifying conversation history.
  bool set_active_game(const std::string& id_or_title, std::string& error_out);

  // Clears the active game selection and unloads its resident retrieval index
  // without modifying persistent conversation history or deleting saved data.
  bool clear_active_game(std::string& error_out);

  // Updates ORBIT personality tone preset and persists orbit_config.json.
  bool set_tone(const std::string& tone_name, std::string& error_out);

  // Returns the active personality tone preset string.
  std::string tone() const;

  // Builds a UI snapshot describing current ORBIT state and recent messages.
  orbit::platform::UiFrameModel build_frame_model() const;

  // Builds a richer read-only snapshot for the native PS5 Dashboard without blocking on I/O.
  OrbitUiSnapshot ui_snapshot() const;

  // Plain-text single-line status summary for app.log and diagnostics.
  std::string status_summary() const;

  // Writes a human-readable snapshot to <data_root>/orbit_runtime_status.txt.
  bool write_status_file(std::string& error_out) const;

  // Joins any in-flight worker thread and persists config/game notes safely before LoadExec.
  void shutdown();

  bool is_initialized() const { return initialized_.load(); }
  bool is_busy() const { return busy_.load(); }
  bool is_server_serving() const { return server_serving_.load(); }

  // Records a real measured memory snapshot into the central ResourceManager.
  // Unmeasured fields must remain marked measured=false (no fake telemetry).
  orbit::PressureLevel update_memory_snapshot(const orbit::MemorySnapshot& snapshot);

  // Records planned/budgeted model memory separately from measured telemetry.
  void set_model_budget(const orbit::ModelBudget& budget);
  void clear_model_budget();

  // Returns a human-readable diagnostics report from the ResourceManager.
  std::string resource_diagnostics() const;

  // Returns a copyable ResourceManager snapshot for UI/logging.
  orbit::ResourceSnapshot resource_snapshot() const;

  orbit::ResourceManager& resource_manager() { return resources_; }
  const orbit::ResourceManager& resource_manager() const { return resources_; }

  // Phase 2.4B controlled visual input (PS5 remains sole AI inference host).
  void set_model_vision_capable(bool capable);
  bool is_model_vision_capable() const { return vision_model_capable_.load(); }

  void set_visual_adapter(std::unique_ptr<orbit::IVisualInputAdapter> adapter);
  void enable_visual_input();
  void pause_visual_input();
  void resume_visual_input();
  void clear_visual_input();
  void disable_visual_input();
  bool poll_visual_input(std::string* status_out = nullptr);

  // Authenticated LAN raw-frame upload server (fails closed if token < 16 chars or non-private bind).
  // Defaults bind_host to 127.0.0.1 so the endpoint is never exposed unintentionally.
  bool start_lan_frame_ingest(std::uint16_t port,
                              const std::string& auth_token,
                              std::string& error_out,
                              const std::string& bind_host = "127.0.0.1",
                              std::uint16_t* bound_port_out = nullptr);
  bool rotate_lan_ingest_token(std::string& error_out);
  void invalidate_lan_ingest_token();
  void stop_lan_frame_ingest();

  // Explicit opt-in read-only probe for /user/av_contents/photo/ (off by default).
  void set_photo_probe_opt_in(bool enabled);
  orbit::PhotoProbeResult probe_photo_library_read_only() const;

  // Sends an interactive multimodal question using latest buffered frames (if any).
  // Returns explicit unavailable status when no compatible vision model is loaded.
  orbit::InferenceResponse ask_with_visual_context_sync(
      const std::string& user_text,
      std::size_t max_frames = 1,
      std::function<void(const std::string&)> on_delta = nullptr);

  // Runs a cancellable background visual observation check on the single -np 1 slot.
  // Immediately deferred if interactive work is waiting or memory pressure is Critical.
  orbit::InferenceResponse run_background_visual_check_sync(
      const std::string& prompt,
      std::size_t max_frames = 1);

  // Phase 2.4D multimodal inference capability & diagnostics.
  void set_multimodal_capability(const orbit::MultimodalCapability& cap);
  orbit::MultimodalCapability multimodal_capability() const;
  orbit::MultimodalInferenceResult ask_with_visual_context_full(
      const std::string& user_text,
      const orbit::MultimodalPromptConfig& cfg,
      std::int64_t now_ms = 0,
      std::function<void(const std::string&)> on_delta = nullptr,
      const std::vector<orbit::VisualFrame>* explicit_frames = nullptr,
      const std::shared_ptr<std::atomic<bool>>& external_cancel = nullptr);
  std::string multimodal_diagnostics() const;
  orbit::MultimodalAggregateDiagnostics multimodal_aggregate_diagnostics() const;
  orbit::MultimodalInferenceAdapter& multimodal_adapter();
  const orbit::MultimodalInferenceAdapter& multimodal_adapter() const;

  // Phase 2.4C central observation controller (background sampling + preemption).
  bool start_observation(std::string* reason_out = nullptr);
  void pause_observation();
  bool resume_observation(std::string* reason_out = nullptr);
  void stop_observation();
  void set_observation_interval_ms(std::uint32_t interval_ms);

  orbit::ObservationController& observation() { return observation_; }
  const orbit::ObservationController& observation() const { return observation_; }
  orbit::VisualContextBuffer& visual_buffer() { return visual_buffer_; }
  const orbit::VisualContextBuffer& visual_buffer() const { return visual_buffer_; }
  orbit::InferenceScheduler& scheduler() { return scheduler_; }
  const orbit::InferenceScheduler& scheduler() const { return scheduler_; }
  orbit::LanFrameIngestServer& lan_ingest() { return lan_ingest_; }
  const orbit::LanFrameIngestServer& lan_ingest() const { return lan_ingest_; }

  // Phase 2.5E offline game knowledge retrieval configuration & subsystem access.
  void set_knowledge_context_config(const orbit::KnowledgeContextConfig& cfg);
  orbit::KnowledgeContextConfig knowledge_context_config() const;
  void refresh_active_game_knowledge_status();

  // Phase 2.5F Game Library & Knowledge Management (strictly reuses 2.5B-2.5E).
  void refresh_game_library();
  std::vector<InboxPackItem> scan_knowledge_inbox();
  InboxValidationView validate_inbox_pack(const std::string& filename,
                                          const std::string& fallback_game_id = {},
                                          const std::string& fallback_display_name = {});
  orbit::KnowledgeImportResult import_inbox_pack_sync(
      const std::string& filename,
      bool allow_update,
      const std::string& fallback_game_id = {},
      const std::string& fallback_display_name = {});
  bool start_inbox_pack_import(const std::string& filename,
                               bool allow_update,
                               std::string& error_out,
                               const std::string& fallback_game_id = {},
                               const std::string& fallback_display_name = {});
  void cancel_knowledge_import();
  bool is_knowledge_import_active() const;
  GameKnowledgeDetailView inspect_game_details(const std::string& game_id) const;
  bool rebuild_game_index(const std::string& game_id, std::string& error_out);
  bool remove_game_knowledge(const std::string& game_id, bool confirmed, std::string& error_out);
  orbit::SpoilerLevel spoiler_level() const;
  bool set_spoiler_level(orbit::SpoilerLevel level, std::string& error_out);

  orbit::IKnowledgeStore* knowledge_store() { return knowledge_store_.get(); }
  const orbit::IKnowledgeStore* knowledge_store() const { return knowledge_store_.get(); }
  orbit::IKnowledgeRetriever* knowledge_retriever() { return knowledge_retriever_.get(); }
  const orbit::IKnowledgeRetriever* knowledge_retriever() const {
    return knowledge_retriever_.get();
  }
  orbit::KnowledgeImporter* knowledge_importer() { return knowledge_importer_.get(); }
  const orbit::KnowledgeImporter* knowledge_importer() const { return knowledge_importer_.get(); }

  // Phase 2.6C persistent memory retrieval configuration & subsystem access.
  void set_memory_context_config(const orbit::MemoryContextConfig& cfg);
  orbit::MemoryContextConfig memory_context_config() const;
  orbit::IPersistentMemoryStore* memory_store_v2() { return memory_store_v2_.get(); }
  const orbit::IPersistentMemoryStore* memory_store_v2() const { return memory_store_v2_.get(); }
  orbit::IMemoryRetriever* memory_retriever() { return memory_retriever_.get(); }
  const orbit::IMemoryRetriever* memory_retriever() const { return memory_retriever_.get(); }

  Ps5PlatformBridge& platform() { return platform_; }
  const Ps5PlatformBridge& platform() const { return platform_; }

 private:
  void join_worker_if_needed();
  void join_import_worker_if_needed();
  void set_status_banner_locked(const std::string& banner);
  void refresh_snapshot_locked();
  void refresh_knowledge_status_locked();
  void refresh_game_library_locked();
  void scan_knowledge_inbox_locked();
  void set_knowledge_action_message_locked(const std::string& msg, bool is_error);
  void emit_core_state(orbit::CoreState state);
  bool save_config_without_secret_locked(std::string& error_out) const;
  std::string write_status_report_locked() const;

  mutable std::mutex mutex_;   // Protects snapshot/status/config fields; never held during HTTP I/O.
  std::mutex turn_mutex_;      // Serializes access to conversation_ and game_notes_ across turns and mutations.
  std::atomic<bool> initialized_{false};
  std::atomic<bool> busy_{false};
  std::atomic<bool> shutting_down_{false};
  std::atomic<bool> server_serving_{false};
  std::atomic<bool> worker_active_{false};
  std::atomic<bool> import_worker_active_{false};

  // Opaque worker handles so we can request a larger stack on __PROSPERO__.
  struct WorkerState;
  std::unique_ptr<WorkerState> worker_;
  std::unique_ptr<WorkerState> import_worker_;

  Ps5PlatformBridge platform_;
  orbit::RuntimeConfig config_;
  std::uint16_t server_port_ = 8081;
  std::string runtime_api_key_;      // Strictly in memory; never persisted to JSON.
  std::string loaded_model_hint_;
  std::string discovered_model_;
  std::string status_banner_ = "Initializing ORBIT core";
  orbit::EndpointStatus last_endpoint_status_;
  std::string last_assistant_reply_;
  std::string last_error_;
  std::string active_prompt_;
  std::string streaming_text_;

  // Cached snapshot fields updated after mutations so build_frame_model()/ui_snapshot()/status_summary()
  // never read conversation_ or game_notes_ while an HTTP turn is executing.
  orbit::CoreState cached_core_state_ = orbit::CoreState::Idle;
  std::string active_game_id_;
  std::string cached_active_game_title_;
  std::size_t cached_memories_count_ = 0;
  std::size_t cached_messages_count_ = 0;
  std::size_t cached_games_count_ = 0;
  std::vector<orbit::ChatMessage> cached_visible_messages_;
  std::vector<orbit::MemoryEntry> cached_memories_;
  std::string cached_knowledge_status_ = "none";
  std::uint64_t cached_knowledge_entry_count_ = 0;
  std::size_t last_retrieved_refs_ = 0;
  bool last_retrieval_skipped_ = false;
  std::string last_retrieval_reason_;
  orbit::KnowledgeContextConfig knowledge_config_;
  orbit::MemoryContextConfig memory_config_;
  std::vector<GameLibraryEntryView> cached_library_games_;
  std::vector<InboxPackItem> cached_inbox_packs_;
  InboxValidationView cached_inbox_validation_;
  KnowledgeImportUiState cached_import_state_;
  std::shared_ptr<std::atomic<bool>> import_cancel_flag_;
  std::string knowledge_last_action_message_;
  bool knowledge_last_action_error_ = false;
  bool legacy_writes_retired_ = false;
  bool memory_migration_verified_ = false;
  bool memory_migrated_from_v1_ = false;
  std::string memory_migration_error_;
  std::string last_memory_error_;

  std::unique_ptr<orbit::FilesystemPersistentMemoryStore> memory_store_v2_;
  std::unique_ptr<orbit::MemoryRetriever> memory_retriever_;
  std::unique_ptr<orbit::MemoryContextBuilder> memory_ctx_builder_;
  std::unique_ptr<orbit::GameNotesManager> game_notes_;
  std::unique_ptr<orbit::ConversationManager> conversation_;
  std::unique_ptr<orbit::FilesystemKnowledgeStore> knowledge_store_;
  std::unique_ptr<orbit::Bm25KnowledgeRetriever> knowledge_retriever_;
  std::unique_ptr<orbit::KnowledgeImporter> knowledge_importer_;
  std::unique_ptr<orbit::KnowledgeContextBuilder> knowledge_ctx_builder_;
  std::unique_ptr<orbit::PosixHttpTransport> transport_;
  std::unique_ptr<orbit::OpenAiHttpProvider> llm_provider_;
  std::unique_ptr<orbit::OfflineFallbackProvider> offline_provider_;
  orbit::ResourceManager resources_{orbit::UnloadStrategy::RestartProcessLoadExec};
  orbit::InferenceScheduler scheduler_{resources_};
  orbit::VisualContextBuffer visual_buffer_{&resources_};
  std::unique_ptr<orbit::MultimodalInferenceAdapter> multimodal_;
  orbit::ObservationController observation_{resources_, scheduler_, visual_buffer_};
  std::shared_ptr<orbit::IVisualInputAdapter> visual_adapter_;
  orbit::PhotoLibraryProbe photo_probe_{"/user/av_contents/photo"};
  orbit::LanFrameIngestServer lan_ingest_;
  std::atomic<bool> vision_model_capable_{false};
};

}  // namespace orbit::ps5
