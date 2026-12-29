// Abstract persistent-memory storage interface and PS5-safe filesystem
// implementation (portable C++17).
//
// Layout under <memory_root> (typically <data_root>/memory, never hardcoded):
//   schema.json
//   general.jsonl
//   games/<canonical_game_id>.jsonl
//   episodic/active_<conversation_id>.jsonl
//   episodic/archive_<conversation_id>_<NNNNNN>.jsonl
//   episodic/summaries.jsonl
//   quarantine/<file>.corrupt.<timestamp>.<seq>
//
// Security & PS5 notes:
// - Reuses canonical game_id, entry_id, UTF-8, and SHA-256 primitives from
//   core/knowledge_types.hpp.
// - Uses O_NOFOLLOW | O_NONBLOCK + fstat() instead of lstat() (PS5 lstat EPERM).
// - Writes use exclusive temp files (0600) + full write loops + fsync() +
//   rolling .bak copy + atomic rename() + best-effort directory fsync().
// - Corrupt files trigger .bak recovery first and quarantine fallback second;
//   a corrupt memory file or unavailable storage path NEVER blocks startup.
// - Legacy orbit_memory.json migration is non-destructive, idempotent, and
//   verified before committing schema.json.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/memory_types.hpp"

namespace orbit {

class IPersistentMemoryStore {
 public:
  virtual ~IPersistentMemoryStore() = default;

  // Initializes directories, probes writability, loads/recovers existing files,
  // and optionally records memory-only fallback if storage is unavailable.
  virtual MemoryResult init(const std::string& memory_root,
                            const MemoryPolicy& policy = {}) = 0;

  // Non-destructive, idempotent migration from legacy monolithic orbit_memory.json.
  // Only migrates when schema.json does not yet exist. Never modifies or deletes
  // the legacy file and never invents game IDs.
  virtual MemoryResult migrate_from_legacy_json(const std::string& legacy_json_path) = 0;

  // General & Per-Game CRUD (scope invariant enforced: General has empty game_id;
  // Game requires valid canonical game_id).
  virtual MemoryResult upsert_record(const MemoryRecord& record) = 0;
  virtual MemoryResult update_record(const MemoryRecord& record) = 0;
  virtual MemoryResult get_record(MemoryScope scope,
                                  const std::string& game_id,
                                  const std::string& id,
                                  MemoryRecord& out) const = 0;
  virtual MemoryResult remove_record(MemoryScope scope,
                                     const std::string& game_id,
                                     const std::string& id) = 0;
  virtual MemoryResult list_records(MemoryScope scope,
                                    const std::string& game_id,
                                    std::vector<MemoryRecord>& out) const = 0;
  virtual MemoryResult list_game_ids(std::vector<std::string>& out) const = 0;

  // Episodic raw transcript & summary storage (conversation provenance preserved).
  virtual MemoryResult append_episodic_message(const EpisodicMessageRecord& record) = 0;
  virtual MemoryResult list_episodic_messages(const std::string& conversation_id,
                                              std::vector<EpisodicMessageRecord>& out) const = 0;
  virtual MemoryResult list_archived_episodic_messages(
      const std::string& conversation_id,
      std::vector<EpisodicMessageRecord>& out) const = 0;
  virtual MemoryResult list_episodic_archive_segments(
      const std::string& conversation_id,
      std::vector<EpisodicArchiveSegmentInfo>& out) const = 0;
  virtual EpisodicRolloverResult compact_episodic_messages(
      const std::string& conversation_id) = 0;
  virtual MemoryResult list_conversation_ids(std::vector<std::string>& out) const = 0;

  virtual MemoryResult upsert_episodic_summary(const EpisodicSummary& summary) = 0;
  virtual MemoryResult remove_episodic_summary(const std::string& id) = 0;
  virtual MemoryResult list_episodic_summaries(std::vector<EpisodicSummary>& out) const = 0;

  // Phase 2.6D.3: bounded batch read, source-message deletion, and atomic
  // per-conversation summary replacement. Defaulted so pre-existing test
  // doubles stay source-compatible.
  virtual MemoryResult list_episodic_messages_range(
      const std::string& /*conversation_id*/,
      std::size_t /*offset*/,
      std::size_t /*limit*/,
      bool /*include_archived*/,
      std::vector<EpisodicMessageRecord>& out,
      std::size_t* total_count_out = nullptr) const {
    out.clear();
    if (total_count_out) *total_count_out = 0;
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized,
                                 "list_episodic_messages_range not implemented");
  }
  virtual MemoryResult remove_episodic_message(const std::string& /*conversation_id*/,
                                               const std::string& /*message_id*/) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized,
                                 "remove_episodic_message not implemented");
  }
  virtual MemoryResult replace_conversation_summaries(
      const std::string& /*conversation_id*/,
      const std::vector<EpisodicSummary>& /*summaries*/) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized,
                                 "replace_conversation_summaries not implemented");
  }

  // Diagnostics & metadata.
  virtual MemoryHealthReport health_report() const = 0;
  virtual MemoryStorageUsage storage_usage() const = 0;
  virtual MemorySchemaMetadata schema_metadata() const = 0;
  virtual std::string memory_root() const = 0;
  virtual bool is_memory_only_mode() const = 0;
};

class FilesystemPersistentMemoryStore : public IPersistentMemoryStore {
 public:
  FilesystemPersistentMemoryStore() = default;
  ~FilesystemPersistentMemoryStore() override = default;

  FilesystemPersistentMemoryStore(const FilesystemPersistentMemoryStore&) = delete;
  FilesystemPersistentMemoryStore& operator=(const FilesystemPersistentMemoryStore&) = delete;

  MemoryResult init(const std::string& memory_root,
                    const MemoryPolicy& policy = {}) override;
  MemoryResult migrate_from_legacy_json(const std::string& legacy_json_path) override;

  MemoryResult upsert_record(const MemoryRecord& record) override;
  MemoryResult update_record(const MemoryRecord& record) override;
  MemoryResult get_record(MemoryScope scope,
                          const std::string& game_id,
                          const std::string& id,
                          MemoryRecord& out) const override;
  MemoryResult remove_record(MemoryScope scope,
                             const std::string& game_id,
                             const std::string& id) override;
  MemoryResult list_records(MemoryScope scope,
                            const std::string& game_id,
                            std::vector<MemoryRecord>& out) const override;
  MemoryResult list_game_ids(std::vector<std::string>& out) const override;

  MemoryResult append_episodic_message(const EpisodicMessageRecord& record) override;
  MemoryResult list_episodic_messages(const std::string& conversation_id,
                                      std::vector<EpisodicMessageRecord>& out) const override;
  MemoryResult list_archived_episodic_messages(
      const std::string& conversation_id,
      std::vector<EpisodicMessageRecord>& out) const override;
  MemoryResult list_episodic_archive_segments(
      const std::string& conversation_id,
      std::vector<EpisodicArchiveSegmentInfo>& out) const override;
  EpisodicRolloverResult compact_episodic_messages(
      const std::string& conversation_id) override;
  MemoryResult list_conversation_ids(std::vector<std::string>& out) const override;

  MemoryResult upsert_episodic_summary(const EpisodicSummary& summary) override;
  MemoryResult remove_episodic_summary(const std::string& id) override;
  MemoryResult list_episodic_summaries(std::vector<EpisodicSummary>& out) const override;
  MemoryResult list_episodic_messages_range(
      const std::string& conversation_id,
      std::size_t offset,
      std::size_t limit,
      bool include_archived,
      std::vector<EpisodicMessageRecord>& out,
      std::size_t* total_count_out = nullptr) const override;
  MemoryResult remove_episodic_message(const std::string& conversation_id,
                                       const std::string& message_id) override;
  MemoryResult replace_conversation_summaries(
      const std::string& conversation_id,
      const std::vector<EpisodicSummary>& summaries) override;

  MemoryHealthReport health_report() const override;
  MemoryStorageUsage storage_usage() const override;
  MemorySchemaMetadata schema_metadata() const override;
  std::string memory_root() const override;
  bool is_memory_only_mode() const override;

 private:
  std::string schema_path_locked() const;
  std::string general_path_locked() const;
  std::string games_dir_locked() const;
  std::string game_path_locked(const std::string& game_id) const;
  std::string episodic_dir_locked() const;
  std::string episodic_active_path_locked(const std::string& conv_id) const;
  std::string episodic_archive_path_locked(const std::string& conv_id,
                                           std::uint32_t segment_index) const;
  std::string episodic_summaries_path_locked() const;
  std::string quarantine_dir_locked() const;

  void add_issue_locked(const std::string& msg);
  MemoryResult quarantine_file_locked(const std::string& path, const std::string& reason);

  MemoryResult load_schema_locked(bool& exists_out);
  MemoryResult save_schema_locked();

  MemoryResult load_records_file_locked(const std::string& path,
                                        MemoryScope expected_scope,
                                        const std::string& expected_game_id,
                                        std::vector<MemoryRecord>& out);
  MemoryResult save_records_file_locked(const std::string& path,
                                        const std::vector<MemoryRecord>& records);

  MemoryResult load_summaries_file_locked(const std::string& path,
                                          std::vector<EpisodicSummary>& out);
  MemoryResult save_summaries_file_locked(const std::string& path,
                                          const std::vector<EpisodicSummary>& summaries);

  MemoryResult load_messages_file_locked(const std::string& path,
                                         const std::string& expected_conv_id,
                                         std::vector<EpisodicMessageRecord>& out);
  MemoryResult save_messages_file_locked(const std::string& path,
                                         const std::vector<EpisodicMessageRecord>& messages);

  EpisodicRolloverResult compact_episodic_locked(const std::string& conv_id,
                                                 bool make_room_for_one);
  MemoryResult put_record_locked(const MemoryRecord& record, bool require_existing);
  void refresh_counts_locked(MemoryHealthReport& report) const;

  struct ArchiveSegment {
    std::uint32_t segment_index = 0;
    std::string segment_file;
    std::vector<EpisodicMessageRecord> messages;
  };

  mutable std::mutex mutex_;
  bool initialized_ = false;
  bool writable_ = false;
  bool memory_only_mode_ = false;
  std::string root_;
  MemoryPolicy policy_;
  MemorySchemaMetadata schema_;
  bool schema_present_on_disk_ = false;
  MemoryHealthReport health_;

  std::vector<MemoryRecord> general_records_;
  std::unordered_map<std::string, std::vector<MemoryRecord>> game_records_;
  std::unordered_map<std::string, std::vector<EpisodicMessageRecord>> episodic_messages_;
  std::unordered_map<std::string, std::vector<ArchiveSegment>> episodic_archives_;
  std::vector<EpisodicSummary> episodic_summaries_;
};

}  // namespace orbit
