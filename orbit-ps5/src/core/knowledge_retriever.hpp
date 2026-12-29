// Offline BM25 lexical retrieval engine and compact persistent inverted index
// (portable C++17).
//
// Phase 2.5C implements strictly offline game-scoped retrieval on top of
// Phase 2.5B's IKnowledgeStore without modifying inference, system prompts,
// conversation history, or UI.
//
// Persistent index layout under <knowledge_root>/games/<game_id>/:
//   index.dat        Compact little-endian inverted index (magic "ORBX", CRC-32)
//   index.meta.json  Source SHA-256, size, entry count, format version, validation
//
// Strict invariants:
// - Single active game index resident in RAM at any time.
// - Hard game_id isolation; cross-game results are never returned.
// - Spoiler filtering executes before results leave search().
// - Default context budget is 1,600 bytes (~400 tokens) and is strictly enforced.
// - Reuses IKnowledgeStore::read_entry_at_offset() so full entry text is never
//   held in RAM during indexing or ranking.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/knowledge_store.hpp"
#include "core/knowledge_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

inline constexpr std::uint32_t kKnowledgeIndexFormatVersion = 1;
inline constexpr std::size_t kDefaultMaxSearchResults = 5;
inline constexpr std::size_t kMaxSearchResultsCap = 20;
inline constexpr std::size_t kDefaultSearchContextBytes = 1600;   // ~400 tokens
inline constexpr std::size_t kMaxSearchContextBytesCap = 4096;
inline constexpr std::size_t kMaxTokenLength = 48;
inline constexpr std::size_t kMaxQueryTokens = 64;
inline constexpr std::size_t kMaxDocTokens = 1024;
inline constexpr std::size_t kMaxIndexDatBytes = 16777216;        // 16 MiB hard cap
inline constexpr std::size_t kMaxIndexMetaBytes = 65536;          // 64 KiB hard cap
inline constexpr std::size_t kMaxIndexTermCount = 200000;

struct Bm25Config {
  double k1 = 1.5;
  double b = 0.75;
  double title_exact_boost = 2.0;
  double title_term_boost = 0.6;
  double tag_match_boost = 0.45;
  double category_match_boost = 0.35;
  double entity_exact_boost = 0.8;
};

struct KnowledgeSearchOptions {
  std::string game_id;
  std::size_t max_results = kDefaultMaxSearchResults;
  std::size_t max_context_bytes = kDefaultSearchContextBytes;
  double min_score = 0.0;
  SpoilerLevel max_spoiler_level = SpoilerLevel::None;  // Safe default; never silently raised.
  std::vector<KnowledgeCategory> categories;            // Empty = all categories allowed.
  std::vector<std::string> required_tags;               // Empty = no tag restriction.
};

struct KnowledgeSearchHit {
  KnowledgeEntry entry;
  double score = 0.0;
  std::string match_reason;
  std::vector<std::string> matched_terms;
};

struct KnowledgeSearchResult {
  KnowledgeResult result;
  std::vector<KnowledgeSearchHit> hits;
  std::size_t total_context_bytes = 0;
  std::size_t candidates_scored = 0;
  std::size_t filtered_by_spoiler = 0;
  bool used_low_memory_scan = false;
  double query_time_ms = 0.0;
};

struct KnowledgeRetrieverStatus {
  bool initialized = false;
  std::string active_game_id;
  bool index_loaded = false;
  bool index_loaded_from_disk = false;
  bool index_rebuilt = false;
  bool index_stale = false;
  bool low_memory_mode = false;
  bool cache_suspended = false;
  std::uint32_t doc_count = 0;
  std::uint32_t term_count = 0;
  double avg_doc_length = 0.0;
  // Estimated heap footprint (NOT measured OS RSS).
  std::uint64_t index_ram_bytes = 0;
  std::uint64_t search_buffer_ram_bytes = 0;
  // Configured caps (explicitly budgeted).
  std::uint64_t index_budget_bytes = kDefaultKnowledgeCacheBudgetBytes;
  std::uint64_t search_buffer_budget_bytes = kDefaultKnowledgeSearchBufferBudgetBytes;
  std::uint64_t index_disk_bytes = 0;
  std::uint64_t searches_completed = 0;
  std::uint64_t rebuild_count = 0;
  double last_build_ms = 0.0;
  double last_query_ms = 0.0;
  std::string last_error;
};

// Lightweight deterministic UTF-8-safe tokenizer (exported for unit tests).
// Preserves short game-specific identifiers (e.g., "hp", "mp", "ak", "47", "v", "ii")
// and only filters an explicit compact stop-word list.
std::vector<std::string> tokenize_knowledge_text(const std::string& text,
                                                 std::size_t max_tokens = kMaxDocTokens,
                                                 bool filter_stop_words = true);

// Lowercases ASCII and collapses punctuation/whitespace to single spaces.
std::string normalize_knowledge_phrase(const std::string& text);

class IKnowledgeRetriever {
 public:
  virtual ~IKnowledgeRetriever() = default;

  // Initializes retrieval for a single active game (unloads any prior game's index).
  virtual KnowledgeResult init_game(const std::string& game_id) = 0;

  // Loads a valid persisted index if fresh and verified, or rebuilds it atomically
  // from entries.jsonl via IKnowledgeStore.
  virtual KnowledgeResult build_or_load_index(const std::string& game_id,
                                              bool force_rebuild = false) = 0;

  // Searches strictly within opts.game_id and returns ranked KnowledgeEntry hits.
  virtual KnowledgeSearchResult search(const std::string& query,
                                       const KnowledgeSearchOptions& opts) = 0;

  // Releases resident index and search scratch buffers without deleting disk files.
  virtual std::uint64_t release_cache(PressureLevel level = PressureLevel::Critical,
                                      const std::string& reason = "manual") = 0;

  // Marks a game's index stale without deleting persisted files or rebuilding eagerly.
  // The next build_or_load_index() / init_game() will rebuild cleanly from entries.jsonl.
  virtual void mark_index_stale(const std::string& game_id) { (void)game_id; }

  // Clears the active game and unloads its resident index/buffers without setting
  // cache_suspended_ or deleting persisted index files.
  virtual void clear_active_game() {}

  // Reports indexing, memory budget, and search status.
  virtual KnowledgeRetrieverStatus status() const = 0;
};

class Bm25KnowledgeRetriever : public IKnowledgeRetriever {
 public:
  explicit Bm25KnowledgeRetriever(
      IKnowledgeStore& store,
      Bm25Config config = {},
      std::uint64_t index_budget_bytes = kDefaultKnowledgeCacheBudgetBytes,
      std::uint64_t search_buffer_budget_bytes = kDefaultKnowledgeSearchBufferBudgetBytes);
  ~Bm25KnowledgeRetriever() override = default;

  Bm25KnowledgeRetriever(const Bm25KnowledgeRetriever&) = delete;
  Bm25KnowledgeRetriever& operator=(const Bm25KnowledgeRetriever&) = delete;

  KnowledgeResult init_game(const std::string& game_id) override;
  KnowledgeResult build_or_load_index(const std::string& game_id,
                                      bool force_rebuild = false) override;
  KnowledgeSearchResult search(const std::string& query,
                               const KnowledgeSearchOptions& opts) override;
  std::uint64_t release_cache(PressureLevel level = PressureLevel::Critical,
                              const std::string& reason = "manual") override;
  void mark_index_stale(const std::string& game_id) override;
  void clear_active_game() override;
  KnowledgeRetrieverStatus status() const override;

  void set_config(const Bm25Config& config);
  Bm25Config config() const;
  void set_budgets(std::uint64_t index_budget_bytes,
                   std::uint64_t search_buffer_budget_bytes);

 private:
  static constexpr std::uint8_t kPostingTitle = 1u << 0;
  static constexpr std::uint8_t kPostingTag = 1u << 1;

  struct IndexedDoc {
    std::string id;
    std::string normalized_title;
    std::vector<std::string> tags_lower;
    KnowledgeCategory category = KnowledgeCategory::General;
    SpoilerLevel spoiler_level = SpoilerLevel::None;
    std::uint64_t byte_offset = 0;
    std::uint32_t byte_length = 0;
    std::uint32_t doc_len = 0;
  };

  struct Posting {
    std::uint32_t doc_idx = 0;
    std::uint16_t tf = 0;
    std::uint8_t flags = 0;
    std::uint8_t reserved = 0;
  };

  struct InvertedIndex {
    std::string game_id;
    std::string source_entries_sha256;
    std::string source_content_version;
    std::uint64_t source_entries_bytes = 0;
    std::uint64_t source_entry_count = 0;
    std::uint64_t total_doc_len = 0;
    std::vector<IndexedDoc> docs;
    std::vector<std::string> terms;
    std::unordered_map<std::string, std::uint32_t> term_to_id;
    std::vector<std::vector<Posting>> postings;
    std::uint64_t estimated_ram_bytes = 0;
  };

  struct RankedCandidate {
    std::uint32_t doc_idx = 0;
    double score = 0.0;
    double bm25_base = 0.0;
    std::uint32_t title_term_hits = 0;
    std::uint32_t tag_term_hits = 0;
    bool exact_title = false;
    bool exact_entity = false;
    bool category_boosted = false;
    std::vector<std::string> matched_terms;
  };

  KnowledgeResult try_load_persisted_index_locked(const std::string& game_id,
                                                  const GameKnowledgeManifest& manifest,
                                                  std::uint64_t actual_entries_size,
                                                  InvertedIndex& out,
                                                  std::uint64_t* dat_bytes_out) const;
  KnowledgeResult rebuild_index_from_store_locked(const std::string& game_id,
                                                  const GameKnowledgeManifest& manifest,
                                                  std::uint64_t actual_entries_size,
                                                  InvertedIndex& out,
                                                  std::uint64_t* dat_bytes_out);
  KnowledgeResult persist_index_locked(const std::string& game_id,
                                       const InvertedIndex& idx,
                                       std::uint64_t* dat_bytes_out) const;
  bool validate_index_offsets_locked(const InvertedIndex& idx,
                                     std::uint64_t actual_entries_size) const;
  KnowledgeSearchResult search_with_index_locked(const std::string& query,
                                                 const std::string& norm_query,
                                                 const std::vector<std::string>& query_tokens,
                                                 const KnowledgeSearchOptions& opts);
  KnowledgeSearchResult search_streaming_low_mem_locked(
      const std::string& query,
      const std::string& norm_query,
      const std::vector<std::string>& query_tokens,
      const KnowledgeSearchOptions& opts);

  void release_index_locked();
  void shrink_search_buffers_locked();
  std::uint64_t compute_search_buffer_bytes_locked() const;
  static std::uint64_t estimate_index_bytes(const InvertedIndex& idx);

  IKnowledgeStore& store_;
  mutable std::mutex mutex_;
  Bm25Config config_;
  std::uint64_t index_budget_bytes_ = kDefaultKnowledgeCacheBudgetBytes;
  std::uint64_t search_buffer_budget_bytes_ = kDefaultKnowledgeSearchBufferBudgetBytes;

  bool has_active_game_ = false;
  std::string active_game_id_;
  bool index_loaded_ = false;
  bool index_loaded_from_disk_ = false;
  bool index_rebuilt_ = false;
  bool index_stale_ = false;
  bool low_memory_mode_ = false;
  bool cache_suspended_ = false;
  std::uint64_t index_disk_bytes_ = 0;
  std::uint64_t searches_completed_ = 0;
  std::uint64_t rebuild_count_ = 0;
  double last_build_ms_ = 0.0;
  double last_query_ms_ = 0.0;
  std::string last_error_;

  InvertedIndex index_;

  // Reused scratch buffers to avoid repeated per-query allocations.
  std::vector<double> score_buf_;
  std::vector<double> bm25_buf_;
  std::vector<std::uint16_t> title_hits_buf_;
  std::vector<std::uint16_t> tag_hits_buf_;
  std::vector<std::uint32_t> seen_stamp_buf_;
  std::vector<std::uint32_t> touched_docs_buf_;
  std::uint32_t current_stamp_ = 1;
};

// Registers a named "knowledge_retriever_index" cleanup callback with ResourceManager.
// Elevated pressure shrinks scratch buffers (and releases index if above half budget);
// Critical pressure releases the active index and scratch buffers while preserving
// persistent index.dat / index.meta.json files on disk.
void register_knowledge_retriever_cleanup(ResourceManager& rm, IKnowledgeRetriever& retriever);

}  // namespace orbit
