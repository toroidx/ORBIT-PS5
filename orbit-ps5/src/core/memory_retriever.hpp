// Deterministic, zero-dependency persistent-memory retriever and duplicate
// detector (portable C++17).
//
// Implements the approved Phase 2.6A scoring model over IPersistentMemoryStore:
//   rank_score = (lexical_score * 0.55)
//              + (effective_importance * 0.30)
//              + (recency_factor * 0.15)
//              + (pinned ? 0.05 : 0.0)
//
// Design & isolation invariants:
// - Strictly filters by (scope, active_game_id, conversation_id) BEFORE scoring.
// - Empty active_game_id retrieves ZERO Game-scoped memories.
// - Game A memories never appear in Game B sessions.
// - Episodic summaries respect both conversation_id and game_id provenance.
// - Never deletes memories based on timestamps; negative/zero ages clamp to 0.
// - Tie-breaking falls back deterministically to sequence order / stable ID so
//   wall-clock skew cannot reorder or drop memories.
// - Exact content duplicates collapse in search results and report ExactDuplicate;
//   near duplicates (token Jaccard >= 0.85) return an update suggestion only
//   and are NEVER silently merged.
// - Integrates with ResourceManager via an unlocked cleanup callback.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

inline constexpr double kMemoryNearDuplicateJaccard = 0.85;
inline constexpr double kMemoryWeightLexical = 0.55;
inline constexpr double kMemoryWeightImportance = 0.30;
inline constexpr double kMemoryWeightRecency = 0.15;
inline constexpr double kMemoryPinBonus = 0.05;
inline constexpr double kMemoryBm25K1 = 1.2;
inline constexpr double kMemoryBm25B = 0.75;
inline constexpr double kMemoryAccessBoostMax = 0.15;
inline constexpr double kMemoryAccessBoostScale = 0.05;
inline constexpr std::size_t kMemoryMaxResultsNormal = 6;
inline constexpr std::size_t kMemoryMaxResultsElevated = 3;
inline constexpr std::size_t kMemoryMaxContextBytesNormal = 1024;
inline constexpr std::size_t kMemoryMaxContextBytesElevated = 512;
inline constexpr std::size_t kMemoryMaxQueryTokens = 32;
inline constexpr std::size_t kMemoryMaxDocTokens = 128;

enum class MemoryDuplicateKind : std::uint8_t {
  None = 0,
  ExactDuplicate,
  NearDuplicate,
};

const char* to_string(MemoryDuplicateKind kind);

struct MemoryDuplicateCheckResult {
  MemoryDuplicateKind kind = MemoryDuplicateKind::None;
  std::string existing_id;
  MemoryScope existing_scope = MemoryScope::General;
  std::string existing_game_id;
  double similarity = 0.0;
  std::string suggestion;

  bool is_exact() const { return kind == MemoryDuplicateKind::ExactDuplicate; }
  bool is_near_duplicate() const { return kind == MemoryDuplicateKind::NearDuplicate; }
};

struct MemoryRetrievalResult {
  MemoryResult result;
  std::vector<MemorySearchHit> hits;
  std::size_t candidates_scanned = 0;
  std::size_t exact_duplicates_collapsed = 0;
  std::size_t excluded_by_scope = 0;
  bool cache_suspended = false;
  bool used_search_cache = false;
  std::uint64_t estimated_cache_bytes = 0;
};

// Pure deterministic helpers (exported for unit tests).
std::vector<std::string> tokenize_memory_text(const std::string& text,
                                              std::size_t max_tokens = kMemoryMaxDocTokens);
std::string normalize_memory_text_for_dedup(const std::string& text);
double compute_memory_jaccard_similarity(const std::vector<std::string>& a,
                                         const std::vector<std::string>& b);
double compute_effective_importance(const MemoryRecord& rec,
                                    std::int64_t now_ms,
                                    const MemoryPolicy& policy = {});
double compute_summary_effective_importance(const EpisodicSummary& summary,
                                            std::int64_t now_ms,
                                            const MemoryPolicy& policy = {});
double compute_recency_factor(std::int64_t ref_ts_ms,
                              std::int64_t now_ms,
                              double half_life_days);

class IMemoryRetriever {
 public:
  virtual ~IMemoryRetriever() = default;

  virtual MemoryRetrievalResult search(const MemoryQuery& query,
                                       std::int64_t now_ms = 0,
                                       const MemoryPolicy& policy = {}) const = 0;

  virtual MemoryDuplicateCheckResult check_duplicate(
      const MemoryRecord& candidate,
      const MemoryPolicy& policy = {}) const = 0;

  virtual void release_cache(PressureLevel level, const std::string& reason) = 0;
  virtual bool is_cache_suspended() const = 0;
  virtual std::uint64_t estimated_cache_bytes() const = 0;
};

class MemoryRetriever : public IMemoryRetriever {
 public:
  explicit MemoryRetriever(IPersistentMemoryStore& store,
                           std::uint64_t cache_budget_bytes = kDefaultMemoryCacheBudgetBytes);
  ~MemoryRetriever() override = default;

  MemoryRetriever(const MemoryRetriever&) = delete;
  MemoryRetriever& operator=(const MemoryRetriever&) = delete;

  MemoryRetrievalResult search(const MemoryQuery& query,
                               std::int64_t now_ms = 0,
                               const MemoryPolicy& policy = {}) const override;

  MemoryDuplicateCheckResult check_duplicate(
      const MemoryRecord& candidate,
      const MemoryPolicy& policy = {}) const override;

  void release_cache(PressureLevel level, const std::string& reason) override;
  bool is_cache_suspended() const override;
  std::uint64_t estimated_cache_bytes() const override;

  // Allows re-enabling cached tokenization once pressure returns below Critical.
  void set_cache_suspended(bool suspended);

 private:
  struct CachedDocTokens {
    std::string content_hash;
    std::vector<std::string> tokens;
  };

  std::vector<std::string> get_or_tokenize_locked(const std::string& cache_key,
                                                  const std::string& content_hash,
                                                  const std::string& text) const;
  std::uint64_t compute_cache_bytes_locked() const;
  void trim_cache_locked() const;

  IPersistentMemoryStore& store_;
  std::uint64_t cache_budget_bytes_ = kDefaultMemoryCacheBudgetBytes;

  mutable std::mutex mutex_;
  mutable bool cache_suspended_ = false;
  mutable std::unordered_map<std::string, CachedDocTokens> token_cache_;
};

// Registers a named "persistent_memory" cleanup callback on ResourceManager.
// Elevated pressure evicts cached token buffers; Critical pressure evicts all
// cached token buffers and suspends caching until pressure eases.
// Callbacks execute without holding ResourceManager::mutex_.
void register_memory_retriever_cleanup(ResourceManager& rm, IMemoryRetriever& retriever);

}  // namespace orbit
