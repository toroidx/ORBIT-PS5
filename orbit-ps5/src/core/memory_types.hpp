// Foundational persistent-memory data types and validation contracts (C++17).
//
// Phase 2.6B establishes strictly isolated, bounded data structures for
// General, Per-Game, and Episodic persistent memory plus health, policy, and
// storage-usage reporting. Reuses canonical game_id, entry_id, UTF-8, and
// SHA-256 primitives from core/knowledge_types.hpp.
//
// Retrieval/BM25 scoring, decay ranking, prompt-injection fencing, episodic
// consolidation, ConversationManager replacement, and UI updates belong to
// later Phase 2.6 subphases (2.6C-2.6E).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/knowledge_types.hpp"
#include "core/types.hpp"

namespace orbit {

// On-disk schema version for <memory_root>/schema.json and JSONL records.
// Distinct from legacy monolithic orbit_memory.json (version 1).
inline constexpr std::uint32_t kPersistentMemorySchemaVersion = 2;

// Conservative bounds sized for PS5 flexible memory headroom.
inline constexpr std::size_t kMaxMemoryIdLength = 64;
inline constexpr std::size_t kMaxConversationIdLength = 64;
inline constexpr std::size_t kMaxMemoryCategoryLength = 32;
inline constexpr std::size_t kMaxMemoryProvenanceLength = 160;
inline constexpr std::size_t kMaxMemoryTextBytes = 512;
inline constexpr std::size_t kMaxEpisodicSummaryBytes = 1024;
inline constexpr std::size_t kMaxEpisodicMessageBytes = 8192;
inline constexpr std::size_t kMaxMemoryJsonlLineBytes = 16384;
inline constexpr std::size_t kMaxMemorySchemaFileBytes = 65536;        // 64 KiB
inline constexpr std::size_t kMaxMemoryStoreFileBytes = 2097152;       // 2 MiB per JSONL file
inline constexpr std::size_t kMaxLegacyMemoryFileBytes = 16777216;     // 16 MiB legacy migration cap
inline constexpr std::uint32_t kDefaultMaxGeneralRecords = 250;
inline constexpr std::uint32_t kDefaultMaxPerGameRecords = 250;
inline constexpr std::uint32_t kDefaultMaxEpisodicSummaries = 100;
inline constexpr std::uint32_t kDefaultMaxActiveEpisodicMessages = 100;
inline constexpr std::uint32_t kDefaultArchiveRolloverBatchSize = 50;
inline constexpr std::uint32_t kDefaultMaxArchiveSegmentMessages = 100;
inline constexpr std::uint32_t kEpisodicConsolidationVersion = 1;
inline constexpr std::size_t kMaxSummarySourceMessageIds = 16;
inline constexpr std::uint64_t kDefaultMemoryCacheBudgetBytes = 2ull * 1024ull * 1024ull;      // 2 MiB (budgeted)
inline constexpr std::uint64_t kDefaultMemorySearchBufferBudgetBytes = 512ull * 1024ull;       // 512 KiB (budgeted)

enum class MemoryScope : std::uint8_t {
  General = 0,
  Game,
  Episodic,
};

const char* to_string(MemoryScope scope);
bool parse_memory_scope(const std::string& text, MemoryScope& out);

enum class MemorySource : std::uint8_t {
  UserExplicit = 0,
  SlashRemember,
  MigratedLegacy,
  EpisodicConsolidation,
};

const char* to_string(MemorySource source);
bool parse_memory_source(const std::string& text, MemorySource& out);

enum class EpisodicSummaryCategory : std::uint8_t {
  General = 0,
  Event,
  Decision,
  Preference,
  Progress,
  Entity,
  PendingAction,
  PlanChange,
  Outcome,
};

const char* to_string(EpisodicSummaryCategory category);
bool parse_episodic_summary_category(const std::string& text, EpisodicSummaryCategory& out);

enum class MemoryStoreStatus : std::uint8_t {
  Ok = 0,
  NotInitialized,
  MemoryOnlyFallback,
  NotFound,
  AlreadyExists,
  DuplicateContent,
  InvalidArgument,
  InvalidGameId,
  InvalidUtf8,
  SizeLimitExceeded,
  CorruptData,
  PathUnsafe,
  IoError,
  MigrationFailed,
};

const char* to_string(MemoryStoreStatus status);

struct MemoryResult {
  bool ok = false;
  MemoryStoreStatus status = MemoryStoreStatus::NotInitialized;
  std::string error;

  static MemoryResult success() {
    return MemoryResult{true, MemoryStoreStatus::Ok, {}};
  }

  static MemoryResult failure(MemoryStoreStatus s, std::string msg) {
    return MemoryResult{false, s, std::move(msg)};
  }
};

// Persistent personal memory record stored in:
//   - general.jsonl (scope == General, game_id MUST be empty)
//   - games/<game_id>.jsonl (scope == Game, game_id MUST be canonical)
struct MemoryRecord {
  std::string id;
  MemoryScope scope = MemoryScope::General;
  std::string game_id;
  std::string conversation_id;
  std::string category = "general";
  std::string text;
  std::int64_t created_at_ms = 0;
  std::int64_t updated_at_ms = 0;
  std::int64_t last_accessed_ms = 0;
  float importance = 0.85f;
  std::uint32_t access_count = 0;
  bool pinned = false;
  std::string content_hash;  // SHA-256 hex digest of exact UTF-8 `text`.
  MemorySource source = MemorySource::UserExplicit;
  std::string provenance;
};

// Consolidated episodic session summary stored in episodic/summaries.jsonl.
struct EpisodicSummary {
  std::string id;
  std::string conversation_id;
  std::string game_id;  // Optional; if non-empty must pass is_valid_game_id().
  std::string text;
  std::uint64_t turn_range_start = 0;
  std::uint64_t turn_range_end = 0;
  std::uint32_t message_count = 0;
  std::int64_t created_at_ms = 0;
  std::int64_t updated_at_ms = 0;
  std::int64_t last_accessed_ms = 0;
  float importance = 0.45f;
  std::uint32_t access_count = 0;
  bool pinned = false;
  std::string content_hash;  // SHA-256 hex digest of exact UTF-8 `text`.
  MemorySource source = MemorySource::EpisodicConsolidation;
  std::string provenance;
  // Phase 2.6D.3 backwards-compatible deterministic consolidation metadata.
  // Legacy pre-2.6D.3 rows default to General / empty vectors / version 0.
  EpisodicSummaryCategory category = EpisodicSummaryCategory::General;
  std::vector<std::string> source_message_ids;
  std::vector<std::int64_t> source_timestamps_ms;
  std::uint32_t consolidation_version = 0;
  std::string supersedes_id;  // Optional prior summary ID for chronological PlanChange links.
};

// Raw bounded episodic transcript record stored in episodic/active_<conv_id>.jsonl.
struct EpisodicMessageRecord {
  std::string conversation_id;
  std::string game_id;  // Optional; if non-empty must pass is_valid_game_id().
  ChatMessage message;
  std::string content_hash;  // SHA-256 hex digest of exact UTF-8 `message.content`.
  MemorySource source = MemorySource::UserExplicit;
  std::string provenance;
};

// Metadata describing an immutable archived episodic JSONL segment
// (episodic/archive_<conversation_id>_<NNNNNN>.jsonl).
struct EpisodicArchiveSegmentInfo {
  std::string conversation_id;
  std::uint32_t segment_index = 0;
  std::string segment_file;
  std::uint32_t message_count = 0;
  std::int64_t first_timestamp_ms = 0;
  std::int64_t last_timestamp_ms = 0;
};

// Structured result returned by crash-safe episodic rollover/compaction.
struct EpisodicRolloverResult {
  MemoryResult result = MemoryResult::success();
  std::string conversation_id;
  std::uint32_t archived_count = 0;
  std::uint32_t deduplicated_count = 0;
  std::uint32_t active_remaining = 0;
  std::uint32_t segments_written = 0;
  bool performed = false;
};

// Query contract for Phase 2.6C/2.6D.2 retrieval.
struct MemoryQuery {
  std::string text;
  std::vector<MemoryScope> scopes;  // Empty = caller-selected default scopes.
  std::string active_game_id;       // Empty = no Game-scoped records eligible.
  std::string conversation_id;
  std::string category;
  std::string exclude_message_id;   // Excludes just-appended turn from self-echo.
  bool pinned_only = false;
  bool include_episodic_messages = true;
  bool include_archived_episodic = true;
  std::size_t max_results = 6;
  std::size_t max_context_bytes = 1024;
};

// Search hit contract for Phase 2.6C/2.6D.2 retrieval.
struct MemorySearchHit {
  MemoryScope scope = MemoryScope::General;
  double score = 0.0;
  MemoryRecord record;
  EpisodicSummary summary;
  EpisodicMessageRecord episodic_message;
  bool is_summary = false;
  bool is_message = false;
  bool is_archived = false;
};

// Configurable retention, safety, and storage bounds.
struct MemoryPolicy {
  std::size_t max_text_bytes = kMaxMemoryTextBytes;
  std::size_t max_summary_bytes = kMaxEpisodicSummaryBytes;
  std::size_t max_message_bytes = kMaxEpisodicMessageBytes;
  std::size_t max_jsonl_line_bytes = kMaxMemoryJsonlLineBytes;
  std::size_t max_file_bytes = kMaxMemoryStoreFileBytes;
  std::size_t max_legacy_file_bytes = kMaxLegacyMemoryFileBytes;
  std::uint32_t max_general_records = kDefaultMaxGeneralRecords;
  std::uint32_t max_per_game_records = kDefaultMaxPerGameRecords;
  std::uint32_t max_episodic_summaries = kDefaultMaxEpisodicSummaries;
  std::uint32_t max_active_episodic_messages = kDefaultMaxActiveEpisodicMessages;
  std::uint32_t archive_rollover_batch_size = kDefaultArchiveRolloverBatchSize;
  std::uint32_t max_archive_segment_messages = kDefaultMaxArchiveSegmentMessages;
  // Reserved for Phase 2.6C controlled decay ranking (unused in 2.6B).
  bool decay_enabled = true;
  double general_half_life_days = 90.0;
  double game_half_life_days = 45.0;
  double episodic_half_life_days = 45.0;
  bool reject_duplicate_content = false;
};

struct MemoryHealthReport {
  bool healthy = false;
  bool writable = false;
  bool memory_only_mode = false;
  bool migration_completed = false;
  bool recovered_from_backup = false;
  MemoryStoreStatus status = MemoryStoreStatus::NotInitialized;
  std::uint32_t general_records = 0;
  std::uint32_t game_files = 0;
  std::uint32_t game_records = 0;
  std::uint32_t episodic_files = 0;
  std::uint32_t episodic_messages = 0;
  std::uint32_t episodic_archive_files = 0;
  std::uint32_t episodic_archived_messages = 0;
  std::uint32_t episodic_summaries = 0;
  std::uint32_t quarantined_files = 0;
  std::uint32_t orphaned_temp_files = 0;
  std::uint32_t corrupt_files_detected = 0;
  std::vector<std::string> issues;
};

struct MemoryStorageUsage {
  std::uint64_t schema_bytes = 0;
  std::uint64_t general_bytes = 0;
  std::uint64_t games_bytes = 0;
  std::uint64_t episodic_bytes = 0;
  std::uint64_t quarantine_bytes = 0;
  std::uint64_t total_bytes = 0;
  std::uint64_t general_records = 0;
  std::uint64_t game_files = 0;
  std::uint64_t game_records = 0;
  std::uint64_t episodic_messages = 0;
  std::uint64_t episodic_archive_files = 0;
  std::uint64_t episodic_archived_messages = 0;
  std::uint64_t episodic_summaries = 0;
  // Explicitly budgeted caps (NOT measured OS RSS).
  std::uint64_t cache_budget_bytes = kDefaultMemoryCacheBudgetBytes;
  std::uint64_t search_buffer_budget_bytes = kDefaultMemorySearchBufferBudgetBytes;
};

// Metadata persisted in <memory_root>/schema.json.
struct MemorySchemaMetadata {
  std::uint32_t schema_version = kPersistentMemorySchemaVersion;
  std::int64_t created_at_ms = 0;
  std::int64_t updated_at_ms = 0;
  bool migrated_from_v1 = false;
  bool migration_verified = false;
  std::string legacy_file_sha256;
  std::uint64_t migrated_memories_count = 0;
  std::uint64_t migrated_messages_count = 0;
  std::int64_t last_compaction_ms = 0;
};

// Strict validation helpers (no filesystem operations performed).
bool is_valid_conversation_id(const std::string& conv_id, std::string* reason_out = nullptr);
bool is_valid_memory_category(const std::string& category, std::string* reason_out = nullptr);
bool is_valid_sha256_hex(const std::string& hex);
float default_importance_for_source(MemorySource source);

MemoryResult validate_memory_record(const MemoryRecord& rec,
                                    const MemoryPolicy& policy = {},
                                    bool require_content_hash = false);
MemoryResult validate_episodic_summary(const EpisodicSummary& summary,
                                       const MemoryPolicy& policy = {},
                                       bool require_content_hash = false);
MemoryResult validate_episodic_message_record(const EpisodicMessageRecord& rec,
                                              const MemoryPolicy& policy = {},
                                              bool require_content_hash = false);

}  // namespace orbit
