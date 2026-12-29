// Secure offline game knowledge pack importer & validator (portable C++17).
//
// Phase 2.5D imports user-supplied game knowledge packs from local storage
// (e.g., /data/ORBIT/knowledge/inbox/) into Phase 2.5B's IKnowledgeStore and
// marks Phase 2.5C's IKnowledgeRetriever index stale on successful commit.
//
// Supported formats:
//   - Structured JSON knowledge pack (.json)
//   - Streaming JSONL (.jsonl) — one KnowledgeEntry JSON object per line
//   - Markdown (.md / .markdown) — heading- and paragraph-aware chunking
//   - Plain text (.txt) — paragraph-aware chunking
//
// Security & PS5 invariants:
// - Strictly rejects path traversal (".."), symlinks (O_NOFOLLOW + fstat; no lstat),
//   non-regular files, invalid UTF-8, disallowed control chars, duplicate IDs,
//   invalid categories/spoiler levels, malformed JSON, and oversized inputs.
// - Never silently modifies malformed data; imported text is untrusted data.
// - Stages validated entries in a temporary directory cleaned via RAII on every
//   exit path (success, validation-only, failure, cancellation, memory pressure).
// - Commits atomically via IKnowledgeStore::commit_staged_pack() so failed updates
//   leave existing knowledge AND existing retrieval indexes completely intact.
// - Never alters system prompts, ConversationManager history, inference, or UI.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/knowledge_retriever.hpp"
#include "core/knowledge_store.hpp"
#include "core/knowledge_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

enum class KnowledgeImportFormat : std::uint8_t {
  Auto = 0,
  JsonPack,
  Jsonl,
  Markdown,
  PlainText,
};

const char* to_string(KnowledgeImportFormat format);

enum class KnowledgeImportStage : std::uint8_t {
  Idle = 0,
  ValidatingFile,
  ValidatingManifest,
  ParsingEntries,
  Staging,
  CheckingDuplicatesAndHashes,
  Committing,
  InvalidatingIndex,
  Completed,
  Cancelled,
  Failed,
};

const char* to_string(KnowledgeImportStage stage);

enum class KnowledgeImportErrorCode : std::uint8_t {
  None = 0,
  InvalidRequest,
  PathUnsafe,
  FileNotFound,
  UnsupportedFormat,
  FileTooLarge,
  LineTooLong,
  InvalidUtf8,
  MalformedJson,
  MissingField,
  InvalidGameId,
  InvalidEntryId,
  InvalidCategory,
  InvalidSpoilerLevel,
  DuplicateGame,
  DuplicateEntryId,
  EntryTooLarge,
  TooManyEntries,
  HashMismatch,
  ManifestIncompatible,
  ChunkSizeInvalid,
  MemoryPressure,
  Cancelled,
  StorageError,
  IoError,
};

const char* to_string(KnowledgeImportErrorCode code);

struct KnowledgeImportError {
  KnowledgeImportErrorCode code = KnowledgeImportErrorCode::None;
  std::size_t line_or_chunk = 0;  // 1-based line or chunk index; 0 if file-level
  std::string field;
  std::string message;
};

struct KnowledgeImportProgress {
  KnowledgeImportStage stage = KnowledgeImportStage::Idle;
  std::uint64_t bytes_processed = 0;
  std::uint64_t total_bytes = 0;
  std::uint64_t entries_processed = 0;
  std::uint64_t total_entries_estimate = 0;
  bool finished = false;
};

struct KnowledgeImportLimits {
  std::size_t max_pack_file_bytes = 16ull * 1024ull * 1024ull;  // 16 MiB (streaming JSONL/MD/TXT)
  std::size_t max_json_pack_bytes = 4ull * 1024ull * 1024ull;   // 4 MiB (monolithic JSON AST cap)
  std::size_t max_entry_content_bytes = kMaxEntryContentBytes;  // 4 KiB
  std::size_t max_jsonl_line_bytes = kMaxJsonlLineBytes;        // 8 KiB
  std::size_t max_entries = kMaxEntriesPerGame;                 // 10,000 entries
  std::size_t max_entries_output_bytes = kMaxEntriesFileBytes;  // 32 MiB staged JSONL cap
  std::size_t min_chunk_bytes = 64;
  std::size_t default_chunk_bytes = 1024;                       // Target MD/TXT chunk size
  std::size_t max_parse_buffer_bytes = 65536;                   // 64 KiB streaming read buffer
  std::size_t max_description_bytes = 512;
  std::size_t max_errors_recorded = 32;
};

struct KnowledgeImportRequest {
  // Source file path. If allowed_root_dir is set, input_path must resolve strictly
  // beneath allowed_root_dir without traversal segments or symlinks.
  std::string input_path;
  std::string allowed_root_dir;

  KnowledgeImportFormat format = KnowledgeImportFormat::Auto;

  // Game metadata (required for JSONL/Markdown/PlainText; optional override for
  // JSON packs only when matching the embedded game_id).
  std::string game_id;
  std::string display_name;
  std::string platform = "PS5";
  std::string content_version;
  std::string description;
  std::string source;
  std::string license;

  KnowledgeCategory default_category = KnowledgeCategory::General;
  SpoilerLevel default_spoiler_level = SpoilerLevel::None;
  std::vector<std::string> default_tags;

  // Optional SHA-256 hex digest of the raw input pack file for integrity verification.
  std::string expected_sha256;

  // Import behavior flags.
  bool allow_update = false;   // False rejects duplicate game_id with DuplicateGame.
  bool validate_only = false;  // True runs full validation & staging without committing.
  std::size_t max_chunk_bytes = 1024;  // Used for Markdown / PlainText chunking.

  // Cooperative progress and cancellation hooks.
  std::function<void(const KnowledgeImportProgress&)> on_progress;
  std::shared_ptr<std::atomic<bool>> cancel_flag;
};

struct KnowledgeImportResult {
  bool ok = false;
  bool validated_only = false;
  bool updated_existing = false;
  bool cancelled = false;
  bool aborted_memory_pressure = false;
  bool index_invalidated = false;

  std::string game_id;
  std::string content_version;
  std::string description;
  std::string input_sha256;
  std::string entries_sha256;

  std::uint64_t bytes_read = 0;
  std::uint64_t entries_imported = 0;
  std::uint64_t chunks_created = 0;
  std::uint64_t duplicate_count = 0;
  std::uint64_t staged_bytes = 0;

  KnowledgeImportStage final_stage = KnowledgeImportStage::Idle;
  KnowledgeImportErrorCode primary_error = KnowledgeImportErrorCode::None;
  std::vector<KnowledgeImportError> errors;
  std::string summary;
};

class IKnowledgeImporter {
 public:
  virtual ~IKnowledgeImporter() = default;

  // Validates, stages, commits, and invalidates the affected game's index.
  virtual KnowledgeImportResult import_pack(const KnowledgeImportRequest& request) = 0;

  // Runs full validation and staging checks without committing or invalidating indexes.
  virtual KnowledgeImportResult validate_pack(const KnowledgeImportRequest& request) = 0;

  // Requests cooperative cancellation of the currently active import.
  virtual void cancel_active_import() = 0;

  // Returns true while an import or validation pass is running.
  // Callers (e.g., background indexing) should yield priority while true.
  virtual bool is_import_active() const = 0;
};

// Deterministic helper for generating canonical chunk entry IDs from source stem,
// section path, content, and 1-based chunk index.
std::string make_deterministic_chunk_id(const std::string& source_stem,
                                        const std::string& section_path,
                                        const std::string& content,
                                        std::uint32_t chunk_number);

class KnowledgeImporter : public IKnowledgeImporter {
 public:
  KnowledgeImporter(IKnowledgeStore& store,
                    IKnowledgeRetriever* retriever = nullptr,
                    ResourceManager* resource_manager = nullptr,
                    KnowledgeImportLimits limits = {});
  ~KnowledgeImporter() override = default;

  KnowledgeImporter(const KnowledgeImporter&) = delete;
  KnowledgeImporter& operator=(const KnowledgeImporter&) = delete;

  KnowledgeImportResult import_pack(const KnowledgeImportRequest& request) override;
  KnowledgeImportResult validate_pack(const KnowledgeImportRequest& request) override;
  void cancel_active_import() override;
  bool is_import_active() const override;

  const KnowledgeImportLimits& limits() const { return limits_; }

 private:
  KnowledgeImportResult run_import(const KnowledgeImportRequest& request, bool force_validate_only);

  IKnowledgeStore& store_;
  IKnowledgeRetriever* retriever_ = nullptr;
  ResourceManager* resource_manager_ = nullptr;
  KnowledgeImportLimits limits_;

  std::mutex run_mutex_;
  std::atomic<bool> active_{false};
  std::atomic<bool> internal_cancel_{false};
};

}  // namespace orbit
