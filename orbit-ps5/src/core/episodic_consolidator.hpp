// Offline, deterministic episodic consolidation engine (portable C++17).
//
// Phase 2.6D.3 converts lengthy raw episodic conversation histories (active +
// immutable archived segments) into compact, structured, conversation-specific
// EpisodicSummary records persisted in episodic/summaries.jsonl.
//
// Guarantees:
// - 100% offline and deterministic: no LLM, no API, no embeddings, no SQLite.
// - Evidence-backed extraction only (no hallucination or guessing beyond source
//   messages).
// - Preserves raw episodic transcripts and archive segments intact.
// - Preserves chronological plan changes and contradictory statements with
//   explicit `supersedes_id` links rather than silently overwriting earlier facts.
// - Strict (conversation_id, game_id) isolation; NEVER promotes anything to
//   MemoryScope::General or MemoryScope::Game.
// - Idempotent: rerunning over unchanged messages yields zero duplicates and
//   zero unnecessary writes.
// - Bounded-batch scanning respecting ResourceManager pressure (Normal,
//   Elevated, Critical) without duplicating full transcripts in RAM.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/memory_retriever.hpp"
#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

inline constexpr std::size_t kDefaultConsolidationBatchSize = 16;
inline constexpr std::size_t kMaxConsolidationBatchSize = 64;
inline constexpr std::size_t kDefaultMaxSummariesPerConversation = 32;
inline constexpr std::size_t kElevatedMaxSummariesPerConversation = 8;
inline constexpr std::size_t kElevatedMaxSummaryBytes = 512;

struct EpisodicConsolidationConfig {
  std::size_t batch_size = kDefaultConsolidationBatchSize;
  std::size_t max_summaries_per_conversation = kDefaultMaxSummariesPerConversation;
  std::size_t max_summary_bytes = kMaxEpisodicSummaryBytes;
  std::size_t max_source_ids_per_summary = kMaxSummarySourceMessageIds;
  std::size_t max_entity_summaries = 4;
  bool include_archived = true;
  bool force_rebuild = false;
  std::uint32_t consolidation_version = kEpisodicConsolidationVersion;
  std::int64_t now_ms = 0;
  std::shared_ptr<std::atomic<bool>> cancel_flag;
};

struct EpisodicConsolidationResult {
  MemoryResult result = MemoryResult::success();
  std::string conversation_id;
  std::uint32_t batches_processed = 0;
  std::uint32_t messages_scanned = 0;
  std::uint32_t messages_skipped_noise = 0;
  std::uint32_t summaries_before = 0;
  std::uint32_t summaries_after = 0;
  std::uint32_t summaries_added = 0;
  std::uint32_t summaries_updated = 0;
  std::uint32_t summaries_unchanged = 0;
  std::uint32_t summaries_invalidated = 0;
  std::size_t effective_batch_size = 0;
  std::size_t effective_summary_cap = 0;
  bool aborted_memory_pressure = false;
  bool cancelled = false;
  bool idempotent_noop = false;
  bool recovered_interrupted = false;
  std::string reason;
};

// Pure deterministic helper exported for unit testing.
// Returns the calibrated base importance for a consolidated summary category
// (strictly below explicit user-saved memory importance).
float default_importance_for_summary_category(EpisodicSummaryCategory category);

class EpisodicConsolidator {
 public:
  EpisodicConsolidator(IPersistentMemoryStore& store,
                       ResourceManager* resource_manager = nullptr);

  // Deterministically consolidates one conversation's episodic history into
  // episodic/summaries.jsonl. Does NOT modify raw messages, archives, General
  // memory, or Game memory.
  EpisodicConsolidationResult consolidate_conversation(
      const std::string& conversation_id,
      const EpisodicConsolidationConfig& cfg = {});

  // Deletes `deleted_message_id` from the conversation (if still present),
  // invalidates any summaries whose `source_message_ids` cite it, and rebuilds
  // the conversation's summaries cleanly from the remaining valid messages.
  // Optional `retriever` cache is cleared so stale tokens are never served.
  EpisodicConsolidationResult invalidate_for_deleted_message(
      const std::string& conversation_id,
      const std::string& deleted_message_id,
      const EpisodicConsolidationConfig& cfg = {},
      IMemoryRetriever* retriever = nullptr);

  // Scans existing summaries for `conversation_id` and rebuilds if any summary
  // references a source message ID that no longer exists in the store.
  EpisodicConsolidationResult reconcile_missing_sources(
      const std::string& conversation_id,
      const EpisodicConsolidationConfig& cfg = {},
      IMemoryRetriever* retriever = nullptr);

 private:
  IPersistentMemoryStore& store_;
  ResourceManager* resources_ = nullptr;
};

}  // namespace orbit
