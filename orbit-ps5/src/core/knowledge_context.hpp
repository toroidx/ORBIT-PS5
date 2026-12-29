// Bounded offline game knowledge context builder & prompt-injection fencing
// (portable C++17).
//
// Phase 2.5E connects Phase 2.5B (IKnowledgeStore) and Phase 2.5C
// (IKnowledgeRetriever) to ORBIT's existing inference pipeline without
// altering static system prompts or ConversationManager stored history.
//
// Prompt ordering & safety invariants:
// - Retrieved passages are NEVER injected into build_system_prompt().
// - Retrieved passages are NEVER persisted inside ConversationManager history.
// - Retrieved passages are appended strictly to the trailing user turn inside
//   an explicit [Retrieved Game Reference — Untrusted Data] ... [/Retrieved Game Reference]
//   fence, preserving 0104-sys-cache-mtmd KV prefix caching.
// - Every excerpt carries real source attribution from KnowledgeEntry::source
//   (or explicitly notes "(unspecified local source)" when absent; never fabricates).
// - Embedded closing fences, role-boundary tokens, and control characters inside
//   untrusted entry text are neutralized before leaving build_for_query().
// - Respects ResourceManager pressure: Elevated reduces limits; Critical skips
//   retrieval and releases cached knowledge index buffers (unlocked).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/knowledge_retriever.hpp"
#include "core/knowledge_store.hpp"
#include "core/knowledge_types.hpp"
#include "core/resource_manager.hpp"

namespace orbit {

inline constexpr const char* kKnowledgeRefOpenTag =
    "[Retrieved Game Reference \xE2\x80\x94 Untrusted Data]";
inline constexpr const char* kKnowledgeRefCloseTag =
    "[/Retrieved Game Reference]";

inline constexpr std::size_t kDefaultKnowledgeContextMaxEntries = 5;
inline constexpr std::size_t kDefaultKnowledgeContextMaxBytes = 1600;
inline constexpr std::size_t kElevatedKnowledgeContextMaxEntries = 3;
inline constexpr std::size_t kElevatedKnowledgeContextMaxBytes = 900;

struct KnowledgeContextConfig {
  bool enabled = true;
  std::size_t max_entries = kDefaultKnowledgeContextMaxEntries;
  std::size_t max_context_bytes = kDefaultKnowledgeContextMaxBytes;
  SpoilerLevel max_spoiler_level = SpoilerLevel::None;  // Safe default.
  double min_score = 0.0;
  std::vector<KnowledgeCategory> categories;            // Empty = all allowed.
  std::vector<std::string> required_tags;               // Empty = no tag filter.
};

struct KnowledgeContextSource {
  std::string id;
  std::string title;
  std::string source;  // Real stored source, or "(unspecified local source)".
  KnowledgeCategory category = KnowledgeCategory::General;
  SpoilerLevel spoiler_level = SpoilerLevel::None;
  double score = 0.0;
  std::string excerpt;  // Sanitized bounded excerpt for OfflineFallbackProvider.
};

enum class KnowledgeContextStatus : std::uint8_t {
  Disabled = 0,
  NoActiveGame,
  NoKnowledgePack,
  IndexUnavailable,
  SkippedMemoryPressure,
  Cancelled,
  NoResults,
  Ready,
  Error,
};

const char* to_string(KnowledgeContextStatus status);

struct KnowledgeContextResult {
  KnowledgeContextStatus status = KnowledgeContextStatus::Disabled;
  std::string game_id;
  std::string formatted_block;
  std::vector<KnowledgeContextSource> sources;
  std::size_t entries_included = 0;
  std::size_t filtered_by_spoiler = 0;
  std::size_t context_bytes = 0;
  bool skipped = false;
  bool used_low_memory_scan = false;
  bool truncated_to_budget = false;
  std::string reason;

  bool has_context() const {
    return status == KnowledgeContextStatus::Ready && !formatted_block.empty() &&
           entries_included > 0;
  }
};

// Strips disallowed ASCII control characters, normalizes line endings, and
// neutralizes delimiter/fence breakout and chat-template role-spoofing tokens
// inside untrusted imported knowledge text.
std::string sanitize_untrusted_knowledge_text(const std::string& input);

// Composes the trailing user turn text with an optional bounded knowledge block.
// Returns user_text verbatim if knowledge_block is empty.
std::string compose_user_turn_with_knowledge(const std::string& user_text,
                                             const std::string& knowledge_block);

// Builds strictly bounded, source-attributed, fenced reference blocks for the
// active game only. All error/missing/pressure conditions degrade gracefully so
// normal chat is never interrupted.
class KnowledgeContextBuilder {
 public:
  KnowledgeContextBuilder(IKnowledgeStore* store,
                          IKnowledgeRetriever* retriever,
                          ResourceManager* resource_manager = nullptr);

  KnowledgeContextResult build_for_query(
      const std::string& game_id,
      const std::string& query,
      const KnowledgeContextConfig& cfg = {},
      const std::shared_ptr<std::atomic<bool>>& cancel_flag = nullptr) const;

 private:
  IKnowledgeStore* store_ = nullptr;
  IKnowledgeRetriever* retriever_ = nullptr;
  ResourceManager* resources_ = nullptr;
};

}  // namespace orbit
