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
#include "core/episodic_consolidator.hpp"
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
#include "core/tts_engine.hpp"
#include "core/visual_input.hpp"
#include "core/voice_core.hpp"
#include "core/voice_ui_controller.hpp"
#include "core/whisper_transcriber.hpp"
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

// Phase 2.6D.4 copyable Native Memory UI view models (zero EGL/UI dependencies).
enum class MemoryUiStatus : std::uint8_t {
  Loading = 0,
  Loaded,
  Empty,
  SearchNoResults,
  StorageUnavailable,
  CorruptRecord,
  OperationFailed,
  OperationSuccess,
  PressureLimited,
};

enum class MemorySearchScopeFilter : std::uint8_t {
  AllInContext = 0,
  General,
  Game,
  EpisodicSummaries,
  EpisodicMessages,
};

struct MemoryOverviewView {
  MemoryUiStatus status = MemoryUiStatus::Loading;
  std::uint64_t general_count = 0;
  std::uint64_t game_count_active = 0;
  std::uint64_t game_count_total = 0;
  std::uint64_t game_files_count = 0;
  std::uint64_t pinned_general_count = 0;
  std::uint64_t pinned_game_count_active = 0;
  std::uint64_t active_episodic_count = 0;
  std::uint64_t archived_episodic_count = 0;
  std::uint64_t archive_segment_count = 0;
  std::uint64_t episodic_summary_count = 0;
  std::uint64_t storage_bytes = 0;
  bool storage_bytes_measured = false;
  std::string active_game_id;
  std::string active_game_title;
  std::string conversation_id;
  orbit::PressureLevel pressure_level = orbit::PressureLevel::Normal;
  bool memory_only_mode = false;
  bool storage_writable = false;
  bool retrieval_available = true;
  bool retrieval_pressure_limited = false;
  std::size_t effective_retrieval_limit = orbit::kMemoryMaxResultsNormal;
  std::string retrieval_note;
  std::int64_t last_consolidation_ms = 0;
  std::uint32_t corrupt_files_detected = 0;
  std::uint32_t quarantined_files = 0;
};

struct MemoryRecordView {
  std::string id;
  orbit::MemoryScope scope = orbit::MemoryScope::General;
  std::string game_id;
  std::string conversation_id;
  std::string category = "general";
  std::string text;
  float importance = 0.0f;
  bool pinned = false;
  std::int64_t created_at_ms = 0;
  std::int64_t updated_at_ms = 0;
  std::int64_t last_accessed_ms = 0;
  std::uint32_t access_count = 0;
  orbit::MemorySource source = orbit::MemorySource::UserExplicit;
  std::string provenance;
  std::string content_hash;
};

struct EpisodicMessageView {
  std::string conversation_id;
  std::string game_id;
  std::string message_id;
  orbit::MessageRole role = orbit::MessageRole::User;
  std::string content;
  std::int64_t timestamp_ms = 0;
  bool is_archived = false;
  std::string segment_file;
  bool is_fallback = false;
};

struct EpisodicArchiveSegmentView {
  std::string conversation_id;
  std::uint32_t segment_index = 0;
  std::string segment_file;
  std::uint32_t message_count = 0;
  std::int64_t first_timestamp_ms = 0;
  std::int64_t last_timestamp_ms = 0;
};

struct EpisodicSourceMessagePreview {
  std::string message_id;
  std::int64_t timestamp_ms = 0;
  orbit::MessageRole role = orbit::MessageRole::User;
  std::string preview;
  bool is_archived = false;
  bool found = false;
};

struct EpisodicSummaryView {
  std::string id;
  std::string conversation_id;
  std::string game_id;
  orbit::EpisodicSummaryCategory category = orbit::EpisodicSummaryCategory::General;
  std::string text;
  std::uint64_t turn_range_start = 0;
  std::uint64_t turn_range_end = 0;
  std::uint32_t message_count = 0;
  std::int64_t created_at_ms = 0;
  std::int64_t updated_at_ms = 0;
  float importance = 0.0f;
  bool pinned = false;
  std::uint32_t consolidation_version = 0;
  std::string supersedes_id;
  bool is_superseded = false;
  std::string superseded_by_id;
  std::vector<std::string> source_message_ids;
  std::vector<std::int64_t> source_timestamps_ms;
  std::vector<EpisodicSourceMessagePreview> supporting_messages;
};

struct MemoryDiagnosticsView {
  MemoryUiStatus status = MemoryUiStatus::Loading;
  std::string storage_root;
  std::uint32_t schema_version = 0;
  std::uint64_t general_records = 0;
  std::uint64_t game_records_total = 0;
  std::uint64_t game_files = 0;
  std::uint64_t active_episodic_messages = 0;
  std::uint64_t archived_episodic_messages = 0;
  std::uint64_t archive_segments = 0;
  std::uint64_t episodic_summaries = 0;
  std::uint64_t storage_bytes = 0;
  bool storage_bytes_measured = false;
  std::int64_t last_consolidation_ms = 0;
  std::int64_t last_compaction_ms = 0;
  bool healthy = false;
  bool writable = false;
  bool memory_only_mode = false;
  bool recovered_from_backup = false;
  bool migration_verified = false;
  bool migrated_from_v1 = false;
  bool legacy_writes_retired = false;
  std::uint32_t quarantined_files = 0;
  std::uint32_t corrupt_files_detected = 0;
  std::uint32_t orphaned_temp_files = 0;
  orbit::PressureLevel pressure_level = orbit::PressureLevel::Normal;
  std::uint64_t cache_budget_bytes = orbit::kDefaultMemoryCacheBudgetBytes;
  std::uint64_t search_buffer_budget_bytes = orbit::kDefaultMemorySearchBufferBudgetBytes;
  std::uint64_t retriever_cache_bytes = 0;
  bool retriever_cache_suspended = false;
  std::string conversation_deletion_status = "Unavailable";
  std::vector<std::string> issues;
};

struct MemorySearchHitView {
  std::string id;
  orbit::MemoryScope scope = orbit::MemoryScope::General;
  std::string game_id;
  std::string conversation_id;
  std::string category;
  std::string text;
  double score = 0.0;
  bool pinned = false;
  bool is_summary = false;
  bool is_message = false;
  bool is_archived = false;
  std::int64_t timestamp_ms = 0;
};

struct MemorySearchResultView {
  MemoryUiStatus status = MemoryUiStatus::Empty;
  std::string query;
  std::vector<MemorySearchHitView> hits;
  std::size_t candidates_scanned = 0;
  std::size_t excluded_by_scope = 0;
  bool pressure_limited = false;
  std::string message;
};

template <typename T>
struct MemoryPageResult {
  std::vector<T> items;
  std::size_t total_count = 0;
  std::size_t offset = 0;
  std::size_t limit = 0;
  MemoryUiStatus status = MemoryUiStatus::Empty;
  std::string message;
  bool is_error = false;
};

struct MemoryOpResult {
  bool ok = false;
  MemoryUiStatus status = MemoryUiStatus::OperationFailed;
  std::string message;
  std::string error;
  std::string affected_id;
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
  // Phase 2.6D.4 native Memory UI summary & status (updated off the 60 Hz draw path).
  MemoryOverviewView memory_overview;
  MemoryDiagnosticsView memory_diagnostics;
  std::string memory_last_action_message;
  MemoryUiStatus memory_last_action_status = MemoryUiStatus::Loaded;
  bool memory_op_in_progress = false;
  // Phase 2.7F Push-to-Talk, STT review, and opt-in TTS status (zero raw PCM).
  orbit::voice::VoiceUiSnapshot voice;
  // Stage 4 Android remote inference host state & safe diagnostics (NEVER includes raw API key).
  orbit::ProviderTargetMode active_provider_mode = orbit::ProviderTargetMode::LocalPs5;
  bool remote_enabled = false;
  std::string remote_host;
  std::uint16_t remote_port = 8080;
  std::string remote_path_prefix = "/v1";
  std::string remote_endpoint_label;
  std::string remote_model;
  std::string remote_discovered_model;
  std::vector<std::string> remote_discovered_models;
  bool remote_api_key_configured = false;
  std::string remote_api_key_source = "none";  // none | token-file | env | memory
  orbit::EndpointState remote_endpoint_state = orbit::EndpointState::Disconnected;
  std::string remote_status_message = "Disconnected";
  bool remote_op_in_flight = false;
  bool remote_request_in_flight = false;
  bool remote_last_test_ok = false;
  std::int64_t remote_last_test_ms = -1;
  std::string remote_last_error_category = "none";
  std::string remote_last_error;
  std::int64_t remote_last_latency_ms = -1;
  int remote_last_http_status = 0;
  std::uint64_t remote_last_prompt_tokens = 0;
  std::uint64_t remote_last_completion_tokens = 0;
  std::uint64_t remote_last_total_tokens = 0;
  bool remote_last_usage_reported = false;
  std::string remote_last_finish_reason;
  bool remote_cancel_verified = false;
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

  // Phase 2.6D.4 Native Memory UI queries & mutations (strictly via existing stores).
  std::string active_conversation_id() const;
  std::string active_game_id() const;
  MemoryOverviewView memory_overview() const;
  MemoryDiagnosticsView memory_diagnostics() const;
  MemoryPageResult<MemoryRecordView> list_personal_memories_page(
      orbit::MemoryScope scope,
      std::size_t offset,
      std::size_t limit) const;
  MemoryPageResult<EpisodicMessageView> list_episodic_messages_page(
      bool archived_only,
      std::size_t offset,
      std::size_t limit) const;
  std::vector<EpisodicArchiveSegmentView> list_episodic_archive_segments() const;
  MemoryPageResult<EpisodicSummaryView> list_episodic_summaries_page(
      const std::string& category_filter,
      std::size_t offset,
      std::size_t limit,
      bool include_supporting_previews = true) const;
  MemorySearchResultView search_memories(
      const std::string& query,
      MemorySearchScopeFilter scope_filter = MemorySearchScopeFilter::AllInContext,
      const std::string& summary_category_filter = {},
      bool include_messages = true,
      std::size_t limit = 16) const;
  MemoryOpResult edit_personal_memory(
      orbit::MemoryScope scope,
      const std::string& expected_game_id,
      const std::string& id,
      const std::string& new_text);
  MemoryOpResult set_personal_memory_pinned(
      orbit::MemoryScope scope,
      const std::string& expected_game_id,
      const std::string& id,
      bool pinned);
  MemoryOpResult delete_personal_memory(
      orbit::MemoryScope scope,
      const std::string& expected_game_id,
      const std::string& id,
      bool confirmed);
  MemoryOpResult delete_episodic_summary(const std::string& id, bool confirmed);
  MemoryOpResult delete_episodic_message_and_invalidate(
      const std::string& conversation_id,
      const std::string& message_id,
      bool confirmed);
  MemoryOpResult delete_conversation_unsupported() const;
  MemoryOpResult consolidate_active_conversation();

  // Phase 2.7F Voice UI & Push-to-Talk integration (reuses 2.7C-2.7E directly).
  bool start_voice_ptt(std::string* error_out = nullptr);
  bool release_voice_ptt(bool async = true, std::string* error_out = nullptr);
  void cancel_voice();
  void reset_voice_state();
  bool edit_voice_transcription(const std::string& text, std::string* error_out = nullptr);
  bool submit_voice_transcription(std::string* error_out = nullptr);
  void discard_voice_transcription();
  void set_voice_output_enabled(bool enabled);
  bool is_voice_output_enabled() const;
  void stop_voice_output();
  orbit::voice::VoiceUiSnapshot voice_snapshot() const;

  // Stage 4 Remote Android Host runtime integration (reuses Stage 3 OpenAiHttpProvider).
  orbit::ProviderTargetMode provider_mode() const;
  bool set_provider_mode(orbit::ProviderTargetMode mode, std::string& error_out);
  orbit::RemoteHostConfig remote_host_config() const;
  bool update_remote_host_config(const orbit::RemoteHostConfig& cfg, std::string& error_out);
  bool set_remote_api_key(const std::string& api_key,
                          bool persist_token_file,
                          std::string& error_out);
  bool clear_remote_api_key(std::string& error_out);
  bool has_remote_api_key() const;
  std::string remote_api_key_source() const;
  bool set_remote_model(const std::string& model_id, std::string& error_out);
  orbit::ConnectionTestResult test_remote_connection();
  orbit::ModelDiscoveryResult discover_remote_models();
  bool start_remote_connection_test_async(std::string* rejected_reason = nullptr);
  bool start_remote_model_discovery_async(std::string* rejected_reason = nullptr);

  Ps5PlatformBridge& platform() { return platform_; }
  const Ps5PlatformBridge& platform() const { return platform_; }

 private:
  void join_worker_if_needed();
  void join_import_worker_if_needed();
  void join_remote_op_worker_if_needed();
  bool sync_remote_endpoint_locked(std::string* error_out = nullptr);
  void set_status_banner_locked(const std::string& banner);
  void refresh_snapshot_locked();
  void refresh_knowledge_status_locked();
  void refresh_game_library_locked();
  void scan_knowledge_inbox_locked();
  void set_knowledge_action_message_locked(const std::string& msg, bool is_error);
  void refresh_memory_views_locked();
  MemoryOverviewView build_memory_overview_locked() const;
  MemoryDiagnosticsView build_memory_diagnostics_locked() const;
  void set_memory_action_message_locked(const std::string& msg, MemoryUiStatus status);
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
  std::atomic<bool> remote_op_active_{false};

  // Opaque worker handles so we can request a larger stack on __PROSPERO__.
  struct WorkerState;
  std::unique_ptr<WorkerState> worker_;
  std::unique_ptr<WorkerState> import_worker_;
  std::unique_ptr<WorkerState> remote_op_worker_;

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
  MemoryOverviewView cached_memory_overview_;
  MemoryDiagnosticsView cached_memory_diagnostics_;
  std::int64_t last_consolidation_ms_ = 0;
  std::string memory_last_action_message_;
  MemoryUiStatus memory_last_action_status_ = MemoryUiStatus::Loaded;
  std::atomic<bool> memory_op_in_progress_{false};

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
  std::unique_ptr<orbit::OpenAiHttpProvider> remote_provider_;
  std::unique_ptr<orbit::OfflineFallbackProvider> offline_provider_;
  // Stage 4 remote runtime state (remote_api_key_ is strictly in memory / 0600 token file).
  std::string remote_api_key_;
  std::string remote_api_key_source_ = "none";
  std::string remote_discovered_model_;
  std::vector<std::string> remote_discovered_models_;
  orbit::EndpointStatus remote_endpoint_status_;
  std::string remote_status_message_ = "Disconnected";
  bool remote_last_test_ok_ = false;
  std::int64_t remote_last_test_ms_ = -1;
  std::string remote_last_error_category_ = "none";
  std::string remote_last_error_;
  std::int64_t remote_last_latency_ms_ = -1;
  int remote_last_http_status_ = 0;
  std::uint64_t remote_last_prompt_tokens_ = 0;
  std::uint64_t remote_last_completion_tokens_ = 0;
  std::uint64_t remote_last_total_tokens_ = 0;
  bool remote_last_usage_reported_ = false;
  std::string remote_last_finish_reason_;
  orbit::ResourceManager resources_{orbit::UnloadStrategy::RestartProcessLoadExec};
  orbit::InferenceScheduler scheduler_{resources_};
  orbit::VisualContextBuffer visual_buffer_{&resources_};
  std::unique_ptr<orbit::MultimodalInferenceAdapter> multimodal_;
  orbit::ObservationController observation_{resources_, scheduler_, visual_buffer_};
  std::shared_ptr<orbit::IVisualInputAdapter> visual_adapter_;
  orbit::PhotoLibraryProbe photo_probe_{"/user/av_contents/photo"};
  orbit::LanFrameIngestServer lan_ingest_;
  std::atomic<bool> vision_model_capable_{false};
  std::unique_ptr<orbit::voice::VoiceCore> voice_core_;
  std::unique_ptr<orbit::voice::WhisperTranscriber> voice_stt_;
  std::unique_ptr<orbit::voice::FliteTtsEngine> voice_tts_;
  std::unique_ptr<orbit::voice::VoiceUiController> voice_ui_;
};

}  // namespace orbit::ps5
