// Bounded, sanitized persistent-memory context builder & prompt-injection
// fencing (portable C++17).
//
// Phase 2.6C mirrors Phase 2.5E's KnowledgeContextBuilder safety invariants:
// - Retrieved memories are NEVER injected into build_system_prompt().
// - Retrieved memories are NEVER persisted inside ConversationManager history.
// - Retrieved memories are appended strictly to a copy of the outbound trailing
//   user turn inside explicit:
//     [Saved Personal Memory — Untrusted Data] ... [/Saved Personal Memory]
//   fences, keeping memory and retrieved knowledge blocks separately identifiable
//   and preserving 0104-sys-cache-mtmd KV prefix caching.
// - Embedded closing fences, role-boundary tokens, and C0/DEL control chars are
//   neutralized before leaving build_for_query().
// - UTF-8-safe truncation prevents splitting multi-byte sequences.
// - Respects ResourceManager pressure:
//     Normal   -> up to 6 results, 1,024-byte context
//     Elevated -> up to 3 results,   512-byte context
//     Critical -> no retrieval,        0-byte injection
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
#include "core/memory_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

inline constexpr const char* kMemoryContextOpenTag =
    "[Saved Personal Memory \xE2\x80\x94 Untrusted Data]";
inline constexpr const char* kMemoryContextCloseTag =
    "[/Saved Personal Memory]";

struct MemoryContextConfig {
  bool enabled = true;
  bool include_episodic = true;
  bool include_episodic_messages = true;
  bool include_archived_episodic = true;
  std::string exclude_message_id;
  std::size_t max_entries = kMemoryMaxResultsNormal;
  std::size_t max_context_bytes = kMemoryMaxContextBytesNormal;
  double min_score = 0.0;
  std::string category;
  bool pinned_only = false;
};

struct MemoryContextItem {
  std::string id;
  MemoryScope scope = MemoryScope::General;
  std::string game_id;
  std::string conversation_id;
  std::string category;
  bool pinned = false;
  bool is_summary = false;
  bool is_message = false;
  bool is_archived = false;
  double score = 0.0;
  std::string text;  // Sanitized bounded text for OfflineFallbackProvider / diagnostics.
};

enum class MemoryContextStatus : std::uint8_t {
  Disabled = 0,
  SkippedMemoryPressure,
  Cancelled,
  NoResults,
  Ready,
  Error,
};

const char* to_string(MemoryContextStatus status);

struct MemoryContextResult {
  MemoryContextStatus status = MemoryContextStatus::Disabled;
  std::string active_game_id;
  std::string conversation_id;
  std::string formatted_block;
  std::vector<MemoryContextItem> items;
  std::size_t entries_included = 0;
  std::size_t context_bytes = 0;
  std::size_t exact_duplicates_collapsed = 0;
  bool skipped = false;
  bool truncated_to_budget = false;
  std::string reason;

  bool has_context() const {
    return status == MemoryContextStatus::Ready && !formatted_block.empty() &&
           entries_included > 0;
  }
};

// Strips disallowed control chars, neutralizes chat-template role-spoofing
// markers (shared with KnowledgeContext), and neutralizes memory fence breakout.
std::string sanitize_untrusted_memory_text(const std::string& input);

// Truncates `text` to at most `max_bytes` without cutting inside a UTF-8 sequence.
std::string truncate_memory_utf8_bytes(const std::string& text, std::size_t max_bytes);

// Composes the outbound trailing user turn with optional personal-memory and
// retrieved-knowledge blocks kept separately identifiable.
// Returns user_text verbatim when both blocks are empty.
std::string compose_user_turn_with_contexts(const std::string& user_text,
                                            const std::string& memory_block,
                                            const std::string& knowledge_block);

class MemoryContextBuilder {
 public:
  explicit MemoryContextBuilder(IMemoryRetriever* retriever,
                                ResourceManager* resource_manager = nullptr);

  IMemoryRetriever* retriever() const { return retriever_; }

  MemoryContextResult build_for_query(
      const std::string& active_game_id,
      const std::string& conversation_id,
      const std::string& query,
      const MemoryContextConfig& cfg = {},
      std::int64_t now_ms = 0,
      const std::shared_ptr<std::atomic<bool>>& cancel_flag = nullptr) const;

 private:
  IMemoryRetriever* retriever_ = nullptr;
  ResourceManager* resources_ = nullptr;
};

}  // namespace orbit
