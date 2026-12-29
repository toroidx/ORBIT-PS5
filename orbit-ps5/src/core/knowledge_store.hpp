// Abstract offline game knowledge storage interface and PS5-safe filesystem
// implementation (portable C++17).
//
// Storage layout under <knowledge_root> (typically /data/ORBIT/knowledge):
//   registry.json
//   games/<canonical_game_id>/
//     manifest.json
//     entries.jsonl
//     metadata.json
//
// Security & PS5 notes:
// - Strict canonical game_id validation runs before any filesystem access.
// - Uses O_NOFOLLOW | O_NONBLOCK + fstat() instead of lstat() because real PS5
//   titles can receive EPERM from lstat().
// - Writes use exclusive temp files + fsync() + atomic rename(); existing valid
//   data is never truncated or deleted before its replacement is ready.
// - Cache eviction integrates cleanly with ResourceManager without holding
//   ResourceManager::mutex_ during callbacks.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/knowledge_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

class IKnowledgeStore {
 public:
  virtual ~IKnowledgeStore() = default;

  // Initializes directory layout and loads/validates registry.json.
  virtual KnowledgeResult init(const std::string& knowledge_root) = 0;

  // Registers a new game manifest (rejects duplicate game_ids).
  virtual KnowledgeResult register_game(const GameKnowledgeManifest& manifest) = 0;

  // Retrieves a registered game manifest by canonical game_id.
  virtual KnowledgeResult get_manifest(const std::string& game_id,
                                       GameKnowledgeManifest& out) const = 0;

  // Lists all registered game profiles from registry.json.
  virtual KnowledgeResult list_games(std::vector<KnowledgeRegistryEntry>& out) const = 0;

  // Atomically replaces the stored knowledge entries for a registered game,
  // recomputing byte offsets, SHA-256 content hashes, manifest stats, metadata,
  // and registry.json.
  virtual KnowledgeResult store_entries(const std::string& game_id,
                                        const std::vector<KnowledgeEntry>& entries) = 0;

  // Bounded streaming read from entries.jsonl starting at opts.start_offset.
  // Rejects corrupt or truncated lines without silently skipping them.
  virtual KnowledgeReadResult read_entries(const std::string& game_id,
                                           const KnowledgeReadOptions& opts = {}) const = 0;

  // Reads a single entry directly from its recorded byte offset without loading
  // the full entries.jsonl file into memory.
  virtual KnowledgeResult read_entry_at_offset(const std::string& game_id,
                                               std::uint64_t byte_offset,
                                               std::uint32_t byte_length,
                                               KnowledgeEntry& out,
                                               bool verify_hash = true) const = 0;

  // Reads per-game storage metadata (including tracked byte offsets when healthy).
  virtual KnowledgeResult get_metadata(const std::string& game_id,
                                       KnowledgeStorageMetadata& out) const = 0;

  // Removes a game's knowledge directory and unregisters it from registry.json.
  // Does not touch orbit_game_notes.json or orbit_memory.json.
  virtual KnowledgeResult remove_game(const std::string& game_id) = 0;

  // Checks registry, per-game manifests, metadata, entries integrity, and
  // orphaned temp files.
  virtual KnowledgeHealthReport health_check(bool verify_entry_hashes = false) const = 0;

  // Reports aggregate storage usage and estimated cache residency.
  virtual KnowledgeStorageUsage storage_usage() const = 0;

  // Evicts cached manifests/offset tables in response to memory pressure.
  // Returns estimated bytes released. Never acquires ResourceManager mutexes.
  virtual std::uint64_t evict_cache(PressureLevel level, const std::string& reason) = 0;

  // Returns the backing knowledge root path if filesystem-backed (empty otherwise).
  virtual std::string knowledge_root() const { return {}; }

  // Atomically updates profile metadata on an existing registered game without
  // overwriting entries.jsonl, entry_count, entries_sha256, or storage_bytes.
  virtual KnowledgeResult update_manifest(const GameKnowledgeManifest& manifest) {
    (void)manifest;
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                    "update_manifest not supported by store");
  }

  // Atomically commits a pre-validated staged entries.jsonl file and manifest
  // using bounded streaming I/O and .bak rollback. If allow_update is false and
  // the game already exists, returns AlreadyExists without modifying disk state.
  virtual KnowledgeResult commit_staged_pack(const GameKnowledgeManifest& manifest,
                                             const std::string& staged_entries_path,
                                             const std::string& expected_entries_sha256,
                                             std::uint64_t expected_entry_count,
                                             const std::vector<KnowledgeEntryOffset>& offsets,
                                             bool allow_update,
                                             bool* replaced_existing_out = nullptr) {
    (void)manifest;
    (void)staged_entries_path;
    (void)expected_entries_sha256;
    (void)expected_entry_count;
    (void)offsets;
    (void)allow_update;
    (void)replaced_existing_out;
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                    "commit_staged_pack not supported by store");
  }
};

class FilesystemKnowledgeStore : public IKnowledgeStore {
 public:
  explicit FilesystemKnowledgeStore(
      std::uint64_t cache_budget_bytes = kDefaultKnowledgeCacheBudgetBytes);
  ~FilesystemKnowledgeStore() override = default;

  FilesystemKnowledgeStore(const FilesystemKnowledgeStore&) = delete;
  FilesystemKnowledgeStore& operator=(const FilesystemKnowledgeStore&) = delete;

  KnowledgeResult init(const std::string& knowledge_root) override;
  KnowledgeResult register_game(const GameKnowledgeManifest& manifest) override;
  KnowledgeResult get_manifest(const std::string& game_id,
                               GameKnowledgeManifest& out) const override;
  KnowledgeResult list_games(std::vector<KnowledgeRegistryEntry>& out) const override;
  KnowledgeResult store_entries(const std::string& game_id,
                                const std::vector<KnowledgeEntry>& entries) override;
  KnowledgeReadResult read_entries(const std::string& game_id,
                                   const KnowledgeReadOptions& opts = {}) const override;
  KnowledgeResult read_entry_at_offset(const std::string& game_id,
                                       std::uint64_t byte_offset,
                                       std::uint32_t byte_length,
                                       KnowledgeEntry& out,
                                       bool verify_hash = true) const override;
  KnowledgeResult get_metadata(const std::string& game_id,
                               KnowledgeStorageMetadata& out) const override;
  KnowledgeResult remove_game(const std::string& game_id) override;
  KnowledgeHealthReport health_check(bool verify_entry_hashes = false) const override;
  KnowledgeStorageUsage storage_usage() const override;
  std::uint64_t evict_cache(PressureLevel level, const std::string& reason) override;

  // Removes abandoned *.tmp files under knowledge_root and games/* without
  // touching live data or unverified .bak rollback files.
  std::uint32_t cleanup_orphaned_temp_files() const;

  std::string knowledge_root() const override;
  KnowledgeResult update_manifest(const GameKnowledgeManifest& manifest) override;
  KnowledgeResult commit_staged_pack(const GameKnowledgeManifest& manifest,
                                     const std::string& staged_entries_path,
                                     const std::string& expected_entries_sha256,
                                     std::uint64_t expected_entry_count,
                                     const std::vector<KnowledgeEntryOffset>& offsets,
                                     bool allow_update,
                                     bool* replaced_existing_out = nullptr) override;
  bool is_initialized() const;

 private:
  struct CachedGameData {
    GameKnowledgeManifest manifest;
    std::vector<KnowledgeEntryOffset> offsets;
    bool has_offsets = false;
    std::uint64_t estimated_bytes = 0;
  };

  std::string games_root_locked() const;
  std::string registry_path_locked() const;
  std::string game_dir_locked(const std::string& game_id) const;

  KnowledgeResult ensure_safe_dirs_locked(const std::string& game_id,
                                          std::string& game_dir_out) const;
  KnowledgeResult load_registry_locked(KnowledgeRegistry& out) const;
  KnowledgeResult save_registry_locked(const KnowledgeRegistry& reg) const;
  KnowledgeResult load_manifest_from_disk_locked(const std::string& game_id,
                                                 GameKnowledgeManifest& out,
                                                 std::uint64_t* file_bytes_out = nullptr) const;
  KnowledgeResult load_metadata_from_disk_locked(const std::string& game_id,
                                                 KnowledgeStorageMetadata& out) const;

  void update_cache_locked(const std::string& game_id,
                           const GameKnowledgeManifest& manifest,
                           const std::vector<KnowledgeEntryOffset>* offsets);
  void erase_cache_locked(const std::string& game_id);
  std::uint64_t compute_cache_bytes_locked() const;
  void trim_cache_to_budget_locked();
  static std::uint64_t estimate_manifest_bytes(const GameKnowledgeManifest& m);
  static std::uint64_t estimate_offsets_bytes(const std::vector<KnowledgeEntryOffset>& offsets);

  mutable std::mutex mutex_;
  bool initialized_ = false;
  std::string root_;
  std::uint64_t cache_budget_bytes_ = kDefaultKnowledgeCacheBudgetBytes;
  bool cache_suspended_ = false;
  mutable std::unordered_map<std::string, CachedGameData> cache_;
};

// Registers a named "knowledge_cache" cleanup hook with ResourceManager.
// Elevated pressure trims offset caches / reduces residency; Critical pressure
// releases all cached knowledge allocations. Callbacks run unlocked.
void register_knowledge_cache_cleanup(ResourceManager& rm, IKnowledgeStore& store);

}  // namespace orbit
