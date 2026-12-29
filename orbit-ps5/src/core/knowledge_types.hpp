// Foundational offline game knowledge data types and validation contracts (C++17).
//
// Phase 2.5B establishes lightweight, bounded data structures, canonical game ID
// validation, storage metadata, and status codes. Retrieval/BM25 ranking, document
// importing, inference integration, and UI belong to later subphases (2.5C-2.5F).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace orbit {

// Current on-disk schema version for registry.json, manifest.json, entries.jsonl,
// and metadata.json.
inline constexpr std::uint32_t kKnowledgeSchemaVersion = 1;

// Conservative bounds sized for PS5 flexible memory headroom.
inline constexpr std::size_t kMaxGameIdLength = 64;
inline constexpr std::size_t kMaxEntryIdLength = 64;
inline constexpr std::size_t kMaxTitleLength = 160;
inline constexpr std::size_t kMaxDisplayNameLength = 160;
inline constexpr std::size_t kMaxPlatformLength = 64;
inline constexpr std::size_t kMaxVersionLength = 64;
inline constexpr std::size_t kMaxLicenseLength = 128;
inline constexpr std::size_t kMaxSourceLength = 256;
inline constexpr std::size_t kMaxTagCount = 12;
inline constexpr std::size_t kMaxTagLength = 32;
inline constexpr std::size_t kMaxCategoriesPerGame = 16;
inline constexpr std::size_t kMaxEntryContentBytes = 4096;      // 4 KiB UTF-8 content per entry
inline constexpr std::size_t kMaxJsonlLineBytes = 8192;         // 8 KiB raw JSONL line cap
inline constexpr std::size_t kMaxEntriesPerGame = 10000;        // Hard entry cap per game pack
inline constexpr std::size_t kMaxManifestFileBytes = 65536;     // 64 KiB
inline constexpr std::size_t kMaxRegistryFileBytes = 262144;    // 256 KiB
inline constexpr std::size_t kMaxMetadataFileBytes = 2097152;   // 2 MiB (incl. compact offset table)
inline constexpr std::size_t kMaxEntriesFileBytes = 33554432;   // 32 MiB hard cap per game
inline constexpr std::size_t kDefaultReadBatchEntries = 64;
inline constexpr std::size_t kMaxReadBatchEntries = 512;
inline constexpr std::uint64_t kDefaultKnowledgeCacheBudgetBytes = 8ull * 1024ull * 1024ull;  // 8 MiB (budgeted)
inline constexpr std::uint64_t kDefaultKnowledgeSearchBufferBudgetBytes = 1ull * 1024ull * 1024ull;  // 1 MiB (budgeted)

enum class KnowledgeCategory : std::uint8_t {
  General = 0,
  Lore,
  Quest,
  Boss,
  Item,
  Mechanic,
  Build,
  Collectible,
  Troubleshooting,
};

const char* to_string(KnowledgeCategory category);
bool parse_knowledge_category(const std::string& text, KnowledgeCategory& out);

enum class SpoilerLevel : std::uint8_t {
  None = 0,  // Early game / spoiler-free mechanics
  Mid = 1,   // Mid-game progression / zones / bosses
  Late = 2,  // Late-game / ending / post-game reveals
};

const char* to_string(SpoilerLevel level);
bool parse_spoiler_level(const std::string& text, SpoilerLevel& out);
bool parse_spoiler_level(int value, SpoilerLevel& out);

enum class KnowledgeStoreStatus : std::uint8_t {
  Ok = 0,
  NotInitialized,
  NotFound,
  AlreadyExists,
  InvalidArgument,
  InvalidGameId,
  InvalidUtf8,
  SizeLimitExceeded,
  CorruptData,
  PathUnsafe,
  IoError,
  CacheSuspended,
};

const char* to_string(KnowledgeStoreStatus status);

enum class ManifestStatus : std::uint8_t {
  Ready = 0,
  Empty,
  Corrupt,
  Missing,
};

const char* to_string(ManifestStatus status);
bool parse_manifest_status(const std::string& text, ManifestStatus& out);

struct KnowledgeResult {
  bool ok = false;
  KnowledgeStoreStatus status = KnowledgeStoreStatus::NotInitialized;
  std::string error;

  static KnowledgeResult success() {
    return KnowledgeResult{true, KnowledgeStoreStatus::Ok, {}};
  }

  static KnowledgeResult failure(KnowledgeStoreStatus s, std::string msg) {
    return KnowledgeResult{false, s, std::move(msg)};
  }
};

// Lightweight byte-offset pointer into a game's entries.jsonl file.
// Enables bounded random-access reads without loading entire files into RAM.
struct KnowledgeEntryOffset {
  std::string id;
  std::uint64_t byte_offset = 0;
  std::uint32_t byte_length = 0;  // Includes trailing '\n'
  std::string content_hash;       // SHA-256 hex digest of entry content
};

// Single stored offline knowledge record (one line in entries.jsonl).
struct KnowledgeEntry {
  std::string id;
  std::string game_id;
  std::string title;
  std::string content;
  KnowledgeCategory category = KnowledgeCategory::General;
  std::vector<std::string> tags;
  SpoilerLevel spoiler_level = SpoilerLevel::None;
  std::string source;
  std::string content_hash;        // SHA-256 hex digest of content (auto-computed on write)
  std::uint32_t chunk_index = 0;
  std::int64_t updated_at_ms = 0;
  // Populated by storage on write/read; not duplicated inside the JSONL body itself.
  std::uint64_t byte_offset = 0;
  std::uint32_t byte_length = 0;
};

// Per-game profile manifest stored at knowledge/games/<game_id>/manifest.json.
struct GameKnowledgeManifest {
  std::uint32_t schema_version = kKnowledgeSchemaVersion;
  std::string game_id;
  std::string display_name;
  std::string platform;
  std::string content_version = "0.1.0";
  std::vector<KnowledgeCategory> categories;
  std::vector<std::string> tags;
  std::string source;
  std::string license;
  std::int64_t updated_at_ms = 0;
  std::uint64_t entry_count = 0;
  std::uint64_t storage_bytes = 0;
  std::string entries_sha256;
  std::string input_sha256;  // Optional SHA-256 of the source pack file (for duplicate vs update checks).
  ManifestStatus status = ManifestStatus::Empty;
};

// Per-game storage metadata and entry offset index at knowledge/games/<game_id>/metadata.json.
struct KnowledgeStorageMetadata {
  std::uint32_t schema_version = kKnowledgeSchemaVersion;
  std::string game_id;
  std::uint64_t entry_count = 0;
  std::uint64_t entries_bytes = 0;
  std::uint64_t manifest_bytes = 0;
  std::uint64_t total_bytes = 0;
  std::string entries_sha256;
  std::int64_t last_updated_ms = 0;
  std::int64_t last_verified_ms = 0;
  std::uint32_t corrupt_records_detected = 0;
  bool healthy = true;
  std::string last_error;
  std::vector<KnowledgeEntryOffset> offsets;
};

// Lightweight entry inside knowledge/registry.json.
struct KnowledgeRegistryEntry {
  std::string game_id;
  std::string display_name;
  std::string content_version;
  std::uint64_t entry_count = 0;
  std::uint64_t storage_bytes = 0;
  std::int64_t updated_at_ms = 0;
  ManifestStatus status = ManifestStatus::Empty;
};

struct KnowledgeRegistry {
  std::uint32_t schema_version = kKnowledgeSchemaVersion;
  std::int64_t updated_at_ms = 0;
  std::vector<KnowledgeRegistryEntry> games;
};

struct KnowledgeReadOptions {
  std::size_t max_entries = kDefaultReadBatchEntries;
  std::uint64_t start_offset = 0;
  bool verify_hashes = true;
};

struct KnowledgeReadResult {
  KnowledgeResult result;
  std::vector<KnowledgeEntry> entries;
  std::uint64_t next_offset = 0;
  bool has_more = false;
  std::uint32_t corrupt_count = 0;
};

struct KnowledgeStorageUsage {
  std::uint32_t game_count = 0;
  std::uint64_t total_entries = 0;
  std::uint64_t total_bytes = 0;
  std::uint64_t registry_bytes = 0;
  // Active cache bytes tracked internally by the store (estimated heap footprint).
  std::uint64_t cached_bytes = 0;
  std::size_t cached_manifests = 0;
  std::size_t cached_offset_tables = 0;
  // Configured cap (explicitly budgeted, NOT measured OS RSS).
  std::uint64_t cache_budget_bytes = kDefaultKnowledgeCacheBudgetBytes;
};

struct KnowledgeHealthReport {
  bool healthy = false;
  KnowledgeStoreStatus status = KnowledgeStoreStatus::NotInitialized;
  std::uint32_t registered_games = 0;
  std::uint32_t healthy_games = 0;
  std::uint32_t corrupt_games = 0;
  std::uint32_t orphaned_temp_files = 0;
  std::vector<std::string> issues;
};

// Strict validation helpers (no filesystem operations performed).
bool is_valid_game_id(const std::string& game_id, std::string* reason_out = nullptr);
bool is_valid_entry_id(const std::string& entry_id, std::string* reason_out = nullptr);
bool is_valid_utf8(const std::string& text,
                   bool allow_control_ws = true,
                   std::string* reason_out = nullptr);
std::string compute_sha256_hex(const std::string& data);

}  // namespace orbit
