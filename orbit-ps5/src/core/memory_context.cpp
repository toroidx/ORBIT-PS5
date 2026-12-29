// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/memory_context.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <exception>
#include <sstream>
#include <utility>

#include "core/knowledge_context.hpp"
#include "core/knowledge_types.hpp"

namespace orbit {

namespace {

std::string ascii_lower_str(const std::string& s) {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return out;
}

void replace_all_ci_str(std::string& text, const char* needle, const char* replacement) {
  const std::size_t needle_len = std::strlen(needle);
  if (needle_len == 0 || text.empty()) return;
  const std::string lower_needle = ascii_lower_str(needle);
  const std::string lower_rep = ascii_lower_str(replacement);
  const std::size_t rep_len = std::strlen(replacement);

  std::string lower_text = ascii_lower_str(text);
  std::size_t pos = 0;
  while ((pos = lower_text.find(lower_needle, pos)) != std::string::npos) {
    text.replace(pos, needle_len, replacement, rep_len);
    lower_text.replace(pos, needle_len, lower_rep);
    pos += rep_len;
  }
}

std::string sanitize_single_line_memory(const std::string& input) {
  std::string s = sanitize_untrusted_memory_text(input);
  for (char& c : s) {
    if (c == '\n' || c == '\t') c = ' ';
  }
  std::string out;
  out.reserve(s.size());
  bool prev_space = false;
  for (char c : s) {
    if (c == ' ') {
      if (prev_space || out.empty()) continue;
      prev_space = true;
    } else {
      prev_space = false;
    }
    out.push_back(c);
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string format_scope_tag(const MemorySearchHit& hit) {
  std::ostringstream oss;
  if (hit.is_message) {
    oss << (hit.is_archived ? "episodic archive" : "episodic");
    if (!hit.episodic_message.conversation_id.empty()) {
      oss << ": " << sanitize_single_line_memory(hit.episodic_message.conversation_id);
    }
    if (!hit.episodic_message.game_id.empty()) {
      oss << ", game=" << sanitize_single_line_memory(hit.episodic_message.game_id);
    }
    return oss.str();
  }
  if (hit.is_summary || hit.scope == MemoryScope::Episodic) {
    oss << "episodic summary";
    if (hit.summary.category != EpisodicSummaryCategory::General) {
      oss << " " << to_string(hit.summary.category);
    }
    if (hit.summary.consolidation_version > 0) {
      oss << ", consolidated";
    }
    if (!hit.summary.conversation_id.empty()) {
      oss << ": " << sanitize_single_line_memory(hit.summary.conversation_id);
    }
    if (!hit.summary.game_id.empty()) {
      oss << ", game=" << sanitize_single_line_memory(hit.summary.game_id);
    }
    if (!hit.summary.source_message_ids.empty()) {
      oss << ", src=" << hit.summary.source_message_ids.size();
    }
    if (!hit.summary.supersedes_id.empty()) {
      oss << ", update";
    }
    if (hit.summary.pinned) {
      oss << ", pinned";
    }
    return oss.str();
  }
  if (hit.scope == MemoryScope::Game) {
    oss << "game: " << sanitize_single_line_memory(hit.record.game_id);
    if (hit.record.pinned) {
      oss << ", pinned";
    }
    return oss.str();
  }
  oss << "general";
  if (hit.record.pinned) {
    oss << ", pinned";
  }
  return oss.str();
}

}  // namespace

const char* to_string(MemoryContextStatus status) {
  switch (status) {
    case MemoryContextStatus::Disabled:
      return "disabled";
    case MemoryContextStatus::SkippedMemoryPressure:
      return "skipped_memory_pressure";
    case MemoryContextStatus::Cancelled:
      return "cancelled";
    case MemoryContextStatus::NoResults:
      return "no_results";
    case MemoryContextStatus::Ready:
      return "ready";
    case MemoryContextStatus::Error:
      return "error";
  }
  return "error";
}

std::string sanitize_untrusted_memory_text(const std::string& input) {
  if (input.empty()) return {};

  // Reuse Phase 2.5E sanitizer for C0/DEL control stripping, newline capping,
  // knowledge-fence defense, and chat-template role-spoofing neutralization.
  std::string cleaned = sanitize_untrusted_knowledge_text(input);

  // Neutralize closing/opening memory-fence breakouts (case-insensitive).
  replace_all_ci_str(cleaned, "[/saved personal memory]", "(/saved personal memory)");
  replace_all_ci_str(cleaned, "[/saved personal memory", "(/saved personal memory");
  replace_all_ci_str(cleaned, "[saved personal memory", "(saved personal memory");

  // Neutralize additional common prompt-boundary markers used in role spoofing.
  replace_all_ci_str(cleaned, "### system:", "### (system):");
  replace_all_ci_str(cleaned, "### instruction:", "### (instruction):");
  replace_all_ci_str(cleaned, "\nsystem:", "\n(system):");
  if (ascii_lower_str(cleaned).compare(0, 7, "system:") == 0) {
    cleaned.replace(0, 7, "(system):");
  }

  while (!cleaned.empty() &&
         (cleaned.back() == '\n' || cleaned.back() == ' ' || cleaned.back() == '\t')) {
    cleaned.pop_back();
  }
  return cleaned;
}

std::string truncate_memory_utf8_bytes(const std::string& text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) return text;
  if (max_bytes == 0) return {};
  std::size_t end = max_bytes;
  // Back up over UTF-8 continuation bytes (10xxxxxx).
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) {
    --end;
  }
  return text.substr(0, end);
}

std::string compose_user_turn_with_contexts(const std::string& user_text,
                                            const std::string& memory_block,
                                            const std::string& knowledge_block) {
  if (memory_block.empty() && knowledge_block.empty()) {
    return user_text;
  }
  std::string out;
  if (!memory_block.empty()) {
    out += memory_block;
  }
  if (!knowledge_block.empty()) {
    if (!out.empty()) out += "\n\n";
    out += knowledge_block;
  }
  if (!user_text.empty()) {
    out += "\n\nUser question:\n";
    out += user_text;
  }
  return out;
}

MemoryContextBuilder::MemoryContextBuilder(IMemoryRetriever* retriever,
                                           ResourceManager* resource_manager)
    : retriever_(retriever), resources_(resource_manager) {}

MemoryContextResult MemoryContextBuilder::build_for_query(
    const std::string& active_game_id,
    const std::string& conversation_id,
    const std::string& query,
    const MemoryContextConfig& cfg,
    std::int64_t now_ms,
    const std::shared_ptr<std::atomic<bool>>& cancel_flag) const {
  MemoryContextResult out;
  out.active_game_id = active_game_id;
  out.conversation_id = conversation_id;

  if (!cfg.enabled) {
    out.status = MemoryContextStatus::Disabled;
    out.skipped = true;
    out.reason = "Persistent memory retrieval disabled";
    return out;
  }
  if (cancel_flag && cancel_flag->load()) {
    out.status = MemoryContextStatus::Cancelled;
    out.skipped = true;
    out.reason = "Memory retrieval cancelled";
    return out;
  }
  if (retriever_ == nullptr) {
    out.status = MemoryContextStatus::Disabled;
    out.skipped = true;
    out.reason = "Memory retriever not initialized";
    return out;
  }

  // Enforce ResourceManager pressure caps (unlocked).
  std::size_t eff_max_entries = std::min(cfg.max_entries, kMemoryMaxResultsNormal);
  std::size_t eff_max_bytes = std::min(cfg.max_context_bytes, kMemoryMaxContextBytesNormal);
  PressureLevel pressure = PressureLevel::Unknown;
  if (resources_ != nullptr) {
    pressure = resources_->pressure_level();
    if (pressure == PressureLevel::Critical) {
      retriever_->release_cache(PressureLevel::Critical, "critical_pressure_skip_memory");
      out.status = MemoryContextStatus::SkippedMemoryPressure;
      out.skipped = true;
      out.reason = "Skipped memory retrieval under critical memory pressure";
      return out;
    }
    if (pressure == PressureLevel::Elevated) {
      eff_max_entries = std::min(eff_max_entries, kMemoryMaxResultsElevated);
      eff_max_bytes = std::min(eff_max_bytes, kMemoryMaxContextBytesElevated);
    }
  }

  if (eff_max_entries == 0 || eff_max_bytes == 0) {
    out.status = MemoryContextStatus::Disabled;
    out.skipped = true;
    out.reason = "Memory context budget set to zero";
    return out;
  }

  const bool has_valid_game = !active_game_id.empty() && is_valid_game_id(active_game_id);

  try {
    MemoryQuery mquery;
    mquery.text = query;
    mquery.active_game_id = has_valid_game ? active_game_id : std::string();
    mquery.conversation_id = conversation_id;
    mquery.category = cfg.category;
    mquery.exclude_message_id = cfg.exclude_message_id;
    mquery.pinned_only = cfg.pinned_only;
    mquery.include_episodic_messages = cfg.include_episodic_messages;
    mquery.include_archived_episodic = cfg.include_archived_episodic;
    mquery.max_results = eff_max_entries;
    mquery.max_context_bytes = eff_max_bytes;

    mquery.scopes.push_back(MemoryScope::General);
    if (has_valid_game) {
      mquery.scopes.push_back(MemoryScope::Game);
    }
    if (cfg.include_episodic) {
      mquery.scopes.push_back(MemoryScope::Episodic);
    }

    const MemoryRetrievalResult rres = retriever_->search(mquery, now_ms);
    out.exact_duplicates_collapsed = rres.exact_duplicates_collapsed;

    if (cancel_flag && cancel_flag->load()) {
      out.status = MemoryContextStatus::Cancelled;
      out.skipped = true;
      out.reason = "Memory retrieval cancelled";
      return out;
    }

    if (!rres.result.ok) {
      out.status = MemoryContextStatus::Error;
      out.skipped = true;
      out.reason = rres.result.error.empty() ? "Memory retrieval failed" : rres.result.error;
      return out;
    }
    if (rres.hits.empty()) {
      out.status = MemoryContextStatus::NoResults;
      out.reason = "No matching persistent memories";
      return out;
    }

    std::string header = std::string(kMemoryContextOpenTag) + "\n";
    const std::string footer = std::string("\n") + kMemoryContextCloseTag;

    if (header.size() + footer.size() + 16 > eff_max_bytes) {
      out.status = MemoryContextStatus::SkippedMemoryPressure;
      out.skipped = true;
      out.truncated_to_budget = true;
      out.reason = "Memory context byte budget too small for fenced header";
      return out;
    }

    std::string body;
    std::size_t included = 0;

    for (const auto& hit : rres.hits) {
      if (included >= eff_max_entries) break;
      if (hit.score < cfg.min_score) continue;

      // Defensive isolation double-check before anything enters the prompt.
      if (hit.scope == MemoryScope::General && !hit.record.game_id.empty()) {
        continue;
      }
      if (hit.scope == MemoryScope::Game &&
          (!has_valid_game || hit.record.game_id != active_game_id)) {
        continue;
      }
      if (hit.is_message) {
        if (!hit.episodic_message.game_id.empty() &&
            (!has_valid_game || hit.episodic_message.game_id != active_game_id)) {
          continue;
        }
        if (!conversation_id.empty() && hit.episodic_message.conversation_id != conversation_id) {
          continue;
        }
      } else if (hit.scope == MemoryScope::Episodic || hit.is_summary) {
        if (!hit.summary.game_id.empty() &&
            (!has_valid_game || hit.summary.game_id != active_game_id)) {
          continue;
        }
        if (!conversation_id.empty() && hit.summary.conversation_id != conversation_id) {
          continue;
        }
      }

      const std::string raw_text = hit.is_summary
                                       ? hit.summary.text
                                       : (hit.is_message ? hit.episodic_message.message.content
                                                         : hit.record.text);
      const std::string clean_text = sanitize_single_line_memory(raw_text);
      if (clean_text.empty()) continue;

      const std::string prefix = (included == 0 ? "- (" : "\n- (") + format_scope_tag(hit) + ") ";
      const std::size_t current_size = header.size() + body.size() + footer.size();
      if (current_size >= eff_max_bytes) {
        out.truncated_to_budget = true;
        break;
      }
      const std::size_t remaining = eff_max_bytes - current_size;
      if (remaining <= prefix.size()) {
        out.truncated_to_budget = true;
        break;
      }

      const std::size_t text_budget = remaining - prefix.size();
      std::string bounded = clean_text;
      if (bounded.size() > text_budget) {
        const std::string ellipsis = "...";
        if (text_budget < 12) {
          out.truncated_to_budget = true;
          break;
        }
        const std::size_t keep =
            text_budget > ellipsis.size() ? text_budget - ellipsis.size() : text_budget;
        bounded = truncate_memory_utf8_bytes(bounded, keep);
        while (!bounded.empty() && bounded.back() == ' ') {
          bounded.pop_back();
        }
        if (bounded.empty()) {
          out.truncated_to_budget = true;
          break;
        }
        if (bounded.size() + ellipsis.size() <= text_budget) {
          bounded += ellipsis;
        }
        out.truncated_to_budget = true;
      }

      body += prefix;
      body += bounded;

      MemoryContextItem item;
      item.id = hit.is_summary
                    ? hit.summary.id
                    : (hit.is_message ? hit.episodic_message.message.id : hit.record.id);
      item.scope = hit.scope;
      item.game_id = hit.is_summary
                         ? hit.summary.game_id
                         : (hit.is_message ? hit.episodic_message.game_id : hit.record.game_id);
      item.conversation_id = hit.is_summary
                                 ? hit.summary.conversation_id
                                 : (hit.is_message ? hit.episodic_message.conversation_id
                                                   : hit.record.conversation_id);
      item.category = hit.is_summary
                          ? (hit.summary.category == EpisodicSummaryCategory::General
                                 ? "episodic"
                                 : to_string(hit.summary.category))
                          : (hit.is_message ? (hit.is_archived ? "episodic_archive" : "episodic")
                                            : hit.record.category);
      item.pinned = hit.is_summary ? hit.summary.pinned : (hit.is_message ? false : hit.record.pinned);
      item.is_summary = hit.is_summary;
      item.is_message = hit.is_message;
      item.is_archived = hit.is_archived;
      item.score = hit.score;
      item.text = bounded;
      out.items.push_back(std::move(item));
      ++included;
    }

    if (included == 0) {
      out.status = MemoryContextStatus::NoResults;
      out.reason = out.truncated_to_budget
                       ? "Matched memories exceeded configured context byte budget"
                       : "No usable persistent memories matched";
      return out;
    }

    out.formatted_block = header + body + footer;
    out.entries_included = included;
    out.context_bytes = out.formatted_block.size();
    out.status = MemoryContextStatus::Ready;
    out.reason = (pressure == PressureLevel::Elevated)
                     ? "Retrieved personal memories (reduced budget due to elevated memory pressure)"
                     : "Retrieved personal memories";
    return out;
  } catch (const std::exception& ex) {
    out.status = MemoryContextStatus::Error;
    out.skipped = true;
    out.reason = std::string("Memory retrieval error: ") + ex.what();
    return out;
  } catch (...) {
    out.status = MemoryContextStatus::Error;
    out.skipped = true;
    out.reason = "Memory retrieval encountered an unknown error";
    return out;
  }
}

}  // namespace orbit
