// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/memory_retriever.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/knowledge_types.hpp"

namespace orbit {

namespace {

constexpr double kMsPerDay = 86400000.0;
constexpr double kScoreTieEpsilon = 1e-9;

std::int64_t wall_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool is_ascii_alnum(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

unsigned char ascii_lower_byte(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return static_cast<unsigned char>(c + ('a' - 'A'));
  return c;
}

bool is_stopword(const std::string& tok) {
  static const std::unordered_set<std::string> kStops = {
      "the", "and", "for", "with", "that", "this", "from", "are", "was", "were",
      "have", "has", "had", "not", "but", "you", "your", "can", "will", "what",
      "how", "when", "where", "who", "why", "into", "about", "our", "out", "use",
  };
  return kStops.find(tok) != kStops.end();
}

bool scope_requested(const std::vector<MemoryScope>& scopes, MemoryScope target) {
  if (scopes.empty()) {
    return true;
  }
  return std::find(scopes.begin(), scopes.end(), target) != scopes.end();
}

std::string safe_content_hash(const std::string& existing_hash, const std::string& text) {
  if (is_valid_sha256_hex(existing_hash)) {
    return existing_hash;
  }
  return compute_sha256_hex(text);
}

std::int64_t effective_reference_ts(std::int64_t updated_at_ms,
                                    std::int64_t created_at_ms,
                                    std::int64_t last_accessed_ms) {
  if (updated_at_ms > 0) return updated_at_ms;
  if (created_at_ms > 0) return created_at_ms;
  if (last_accessed_ms > 0) return last_accessed_ms;
  return 0;
}

double half_life_for_scope(MemoryScope scope, const MemoryPolicy& policy) {
  double hl = 90.0;
  if (scope == MemoryScope::Game) {
    hl = policy.game_half_life_days;
  } else if (scope == MemoryScope::Episodic) {
    hl = policy.episodic_half_life_days;
  } else {
    hl = policy.general_half_life_days;
  }
  return (hl > 0.0) ? hl : 90.0;
}

double clamp01(double v) {
  if (v < 0.0) return 0.0;
  if (v > 1.0) return 1.0;
  return v;
}

double compute_decay_multiplier(std::int64_t ref_ts_ms,
                                std::int64_t now_ms,
                                double half_life_days) {
  if (ref_ts_ms <= 0 || now_ms <= 0 || half_life_days <= 0.0) {
    return 1.0;  // Never penalize missing or skewed timestamps.
  }
  if (now_ms <= ref_ts_ms) {
    return 1.0;  // Clamp future/skewed console clock ages to 0 days.
  }
  const double age_days = static_cast<double>(now_ms - ref_ts_ms) / kMsPerDay;
  return std::pow(0.5, age_days / half_life_days);
}

struct ScoredCandidate {
  MemorySearchHit hit;
  std::vector<std::string> tokens;
  std::string dedup_key;
  std::string norm_text;
  std::int64_t updated_at_ms = 0;
  std::int64_t created_at_ms = 0;
  bool pinned = false;
  std::size_t seq_index = 0;
  std::string stable_id;
  double raw_bm25 = 0.0;
  double effective_importance = 0.0;
  double recency_factor = 1.0;
  bool require_lexical_match = false;
};

bool is_command_or_confirmation_message(const std::string& content) {
  if (content.empty()) return true;
  if (content.compare(0, 9, "/remember") == 0 ||
      content.compare(0, 7, "/forget") == 0 ||
      content.compare(0, 9, "/memories") == 0 ||
      content.compare(0, 29, "Stored in persistent memory") == 0 ||
      content.compare(0, 20, "Forgot memory entry") == 0 ||
      content.compare(0, 24, "Saved persistent memor") == 0 ||
      content.compare(0, 29, "No saved persistent memories") == 0) {
    return true;
  }
  return false;
}

}  // namespace

const char* to_string(MemoryDuplicateKind kind) {
  switch (kind) {
    case MemoryDuplicateKind::None:
      return "none";
    case MemoryDuplicateKind::ExactDuplicate:
      return "exact_duplicate";
    case MemoryDuplicateKind::NearDuplicate:
      return "near_duplicate";
  }
  return "none";
}

std::vector<std::string> tokenize_memory_text(const std::string& text,
                                              std::size_t max_tokens) {
  std::vector<std::string> raw_tokens;
  if (text.empty() || max_tokens == 0) {
    return raw_tokens;
  }

  std::string cur;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char uc = static_cast<unsigned char>(text[i]);
    if (is_ascii_alnum(uc)) {
      cur.push_back(static_cast<char>(ascii_lower_byte(uc)));
      continue;
    }
    if (uc >= 0x80u) {
      // Preserve UTF-8 multibyte word characters as-is without splitting sequences.
      cur.push_back(static_cast<char>(uc));
      continue;
    }
    if (uc == '\'' && !cur.empty() && i + 1 < text.size() &&
        is_ascii_alnum(static_cast<unsigned char>(text[i + 1]))) {
      continue;  // Keep contractions contiguous (e.g. don't -> dont).
    }
    if (!cur.empty()) {
      raw_tokens.push_back(std::move(cur));
      cur.clear();
      if (raw_tokens.size() >= max_tokens * 2) {
        break;
      }
    }
  }
  if (!cur.empty() && raw_tokens.size() < max_tokens * 2) {
    raw_tokens.push_back(std::move(cur));
  }

  // Filter stopwords only when non-stopwords exist, keeping single-word queries intact.
  std::vector<std::string> filtered;
  filtered.reserve(std::min(raw_tokens.size(), max_tokens));
  for (const auto& tok : raw_tokens) {
    if (tok.size() == 1 && static_cast<unsigned char>(tok[0]) < 0x80u &&
        !(tok[0] >= '0' && tok[0] <= '9')) {
      continue;
    }
    if (is_stopword(tok)) {
      continue;
    }
    filtered.push_back(tok);
    if (filtered.size() >= max_tokens) {
      break;
    }
  }
  if (!filtered.empty()) {
    return filtered;
  }

  if (raw_tokens.size() > max_tokens) {
    raw_tokens.resize(max_tokens);
  }
  return raw_tokens;
}

std::string normalize_memory_text_for_dedup(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  bool prev_space = true;
  for (unsigned char uc : text) {
    if (uc == ' ' || uc == '\t' || uc == '\n' || uc == '\r') {
      if (!prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    if (uc < 0x20u || uc == 0x7Fu) {
      continue;
    }
    out.push_back(static_cast<char>(ascii_lower_byte(uc)));
    prev_space = false;
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

double compute_memory_jaccard_similarity(const std::vector<std::string>& a,
                                         const std::vector<std::string>& b) {
  if (a.empty() && b.empty()) return 1.0;
  if (a.empty() || b.empty()) return 0.0;

  std::unordered_set<std::string> set_a(a.begin(), a.end());
  std::unordered_set<std::string> set_b(b.begin(), b.end());

  std::size_t intersection = 0;
  for (const auto& tok : set_a) {
    if (set_b.find(tok) != set_b.end()) {
      ++intersection;
    }
  }
  const std::size_t uni = set_a.size() + set_b.size() - intersection;
  if (uni == 0) return 0.0;
  return static_cast<double>(intersection) / static_cast<double>(uni);
}

double compute_recency_factor(std::int64_t ref_ts_ms,
                              std::int64_t now_ms,
                              double half_life_days) {
  return clamp01(compute_decay_multiplier(ref_ts_ms, now_ms, half_life_days));
}

double compute_effective_importance(const MemoryRecord& rec,
                                    std::int64_t now_ms,
                                    const MemoryPolicy& policy) {
  if (rec.pinned) {
    return 1.0;
  }
  double base = static_cast<double>(rec.importance);
  if (base <= 0.0) {
    base = static_cast<double>(default_importance_for_source(rec.source));
  }
  const double access_boost =
      std::min(kMemoryAccessBoostMax,
               std::log1p(static_cast<double>(rec.access_count)) * kMemoryAccessBoostScale);
  const double boosted = clamp01(base + access_boost);
  if (!policy.decay_enabled) {
    return boosted;
  }
  const std::int64_t ref_ts =
      effective_reference_ts(rec.updated_at_ms, rec.created_at_ms, rec.last_accessed_ms);
  return clamp01(boosted * compute_decay_multiplier(ref_ts, now_ms,
                                                    half_life_for_scope(rec.scope, policy)));
}

double compute_summary_effective_importance(const EpisodicSummary& summary,
                                            std::int64_t now_ms,
                                            const MemoryPolicy& policy) {
  if (summary.pinned) {
    return 1.0;
  }
  double base = static_cast<double>(summary.importance);
  if (base <= 0.0) {
    base = static_cast<double>(default_importance_for_source(summary.source));
  }
  const double access_boost =
      std::min(kMemoryAccessBoostMax,
               std::log1p(static_cast<double>(summary.access_count)) * kMemoryAccessBoostScale);
  const double boosted = clamp01(base + access_boost);
  if (!policy.decay_enabled) {
    return boosted;
  }
  const std::int64_t ref_ts =
      effective_reference_ts(summary.updated_at_ms, summary.created_at_ms, summary.last_accessed_ms);
  return clamp01(boosted * compute_decay_multiplier(ref_ts, now_ms,
                                                    half_life_for_scope(MemoryScope::Episodic, policy)));
}

MemoryRetriever::MemoryRetriever(IPersistentMemoryStore& store,
                                 std::uint64_t cache_budget_bytes)
    : store_(store), cache_budget_bytes_(cache_budget_bytes) {}

std::uint64_t MemoryRetriever::compute_cache_bytes_locked() const {
  std::uint64_t total = 0;
  for (const auto& kv : token_cache_) {
    total += kv.first.size() + kv.second.content_hash.size() + 64;
    for (const auto& t : kv.second.tokens) {
      total += t.size() + 32;
    }
  }
  return total;
}

void MemoryRetriever::trim_cache_locked() const {
  if (cache_budget_bytes_ == 0) {
    token_cache_.clear();
    return;
  }
  if (compute_cache_bytes_locked() > cache_budget_bytes_) {
    token_cache_.clear();
  }
}

std::vector<std::string> MemoryRetriever::get_or_tokenize_locked(
    const std::string& cache_key,
    const std::string& content_hash,
    const std::string& text) const {
  if (!cache_suspended_) {
    const auto it = token_cache_.find(cache_key);
    if (it != token_cache_.end() && it->second.content_hash == content_hash) {
      return it->second.tokens;
    }
  }

  std::vector<std::string> tokens = tokenize_memory_text(text, kMemoryMaxDocTokens);
  if (!cache_suspended_ && cache_budget_bytes_ > 0) {
    CachedDocTokens entry;
    entry.content_hash = content_hash;
    entry.tokens = tokens;
    token_cache_[cache_key] = std::move(entry);
    trim_cache_locked();
  }
  return tokens;
}

void MemoryRetriever::release_cache(PressureLevel level, const std::string& /*reason*/) {
  std::lock_guard<std::mutex> lock(mutex_);
  token_cache_.clear();
  if (level == PressureLevel::Critical) {
    cache_suspended_ = true;
  } else if (level == PressureLevel::Normal || level == PressureLevel::Unknown) {
    cache_suspended_ = false;
  }
}

bool MemoryRetriever::is_cache_suspended() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return cache_suspended_;
}

void MemoryRetriever::set_cache_suspended(bool suspended) {
  std::lock_guard<std::mutex> lock(mutex_);
  cache_suspended_ = suspended;
  if (suspended) {
    token_cache_.clear();
  }
}

std::uint64_t MemoryRetriever::estimated_cache_bytes() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return compute_cache_bytes_locked();
}

MemoryDuplicateCheckResult MemoryRetriever::check_duplicate(
    const MemoryRecord& candidate,
    const MemoryPolicy& /*policy*/) const {
  MemoryDuplicateCheckResult out;
  if (candidate.text.empty()) {
    return out;
  }
  if (candidate.scope == MemoryScope::Game) {
    if (candidate.game_id.empty() || !is_valid_game_id(candidate.game_id)) {
      return out;
    }
  } else if (candidate.scope == MemoryScope::General) {
    if (!candidate.game_id.empty()) {
      return out;
    }
  } else {
    return out;
  }

  std::vector<MemoryRecord> existing;
  const MemoryResult lres = store_.list_records(candidate.scope,
                                                candidate.scope == MemoryScope::Game
                                                    ? candidate.game_id
                                                    : std::string(),
                                                existing);
  if (!lres.ok) {
    return out;
  }

  const std::string cand_hash = safe_content_hash(candidate.content_hash, candidate.text);
  const std::string cand_norm = normalize_memory_text_for_dedup(candidate.text);
  const std::vector<std::string> cand_tokens =
      tokenize_memory_text(candidate.text, kMemoryMaxDocTokens);

  double best_jaccard = 0.0;
  std::string best_id;
  MemoryScope best_scope = candidate.scope;
  std::string best_game_id;

  for (const auto& rec : existing) {
    if (!candidate.id.empty() && rec.id == candidate.id) {
      continue;
    }
    // Enforce exact scope & game isolation even defensively.
    if (rec.scope != candidate.scope) continue;
    if (candidate.scope == MemoryScope::General && !rec.game_id.empty()) continue;
    if (candidate.scope == MemoryScope::Game && rec.game_id != candidate.game_id) continue;

    const std::string rec_hash = safe_content_hash(rec.content_hash, rec.text);
    const std::string rec_norm = normalize_memory_text_for_dedup(rec.text);
    if (rec_hash == cand_hash || (!cand_norm.empty() && rec_norm == cand_norm)) {
      out.kind = MemoryDuplicateKind::ExactDuplicate;
      out.existing_id = rec.id;
      out.existing_scope = rec.scope;
      out.existing_game_id = rec.game_id;
      out.similarity = 1.0;
      out.suggestion = "Identical memory already stored (id=" + rec.id +
                       "); reuse or bump existing entry instead of duplicating.";
      return out;
    }

    const std::vector<std::string> rec_tokens =
        tokenize_memory_text(rec.text, kMemoryMaxDocTokens);
    const double jaccard = compute_memory_jaccard_similarity(cand_tokens, rec_tokens);
    if (jaccard >= kMemoryNearDuplicateJaccard && jaccard > best_jaccard) {
      best_jaccard = jaccard;
      best_id = rec.id;
      best_scope = rec.scope;
      best_game_id = rec.game_id;
    }
  }

  if (!best_id.empty()) {
    out.kind = MemoryDuplicateKind::NearDuplicate;
    out.existing_id = best_id;
    out.existing_scope = best_scope;
    out.existing_game_id = best_game_id;
    out.similarity = best_jaccard;
    out.suggestion = "Similar memory exists (id=" + best_id +
                     "); consider updating it explicitly instead of silently merging.";
  }
  return out;
}

MemoryRetrievalResult MemoryRetriever::search(const MemoryQuery& query,
                                              std::int64_t now_ms,
                                              const MemoryPolicy& policy) const {
  MemoryRetrievalResult out;
  if (query.max_results == 0) {
    out.result = MemoryResult::success();
    out.cache_suspended = is_cache_suspended();
    return out;
  }

  const std::int64_t effective_now = (now_ms > 0) ? now_ms : wall_now_ms();
  const bool want_general = scope_requested(query.scopes, MemoryScope::General);
  const bool want_game = scope_requested(query.scopes, MemoryScope::Game);
  const bool want_episodic = scope_requested(query.scopes, MemoryScope::Episodic);

  const bool has_valid_active_game =
      !query.active_game_id.empty() && is_valid_game_id(query.active_game_id);

  std::vector<ScoredCandidate> candidates;
  std::size_t seq = 0;

  bool suspended_snapshot = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    suspended_snapshot = cache_suspended_;
  }
  out.cache_suspended = suspended_snapshot;
  out.used_search_cache = !suspended_snapshot;

  auto ingest_record = [&](const MemoryRecord& rec) {
    // Hard defensive scope/game isolation check.
    if (rec.scope == MemoryScope::General) {
      if (!rec.game_id.empty()) {
        ++out.excluded_by_scope;
        return;
      }
    } else if (rec.scope == MemoryScope::Game) {
      if (!has_valid_active_game || rec.game_id != query.active_game_id) {
        ++out.excluded_by_scope;
        return;
      }
    } else {
      ++out.excluded_by_scope;
      return;
    }

    if (query.pinned_only && !rec.pinned) {
      return;
    }
    if (!query.category.empty() && rec.category != query.category) {
      return;
    }
    // Durable General and Game memories persist across conversations;
    // conversation_id provenance isolation applies strictly to Episodic summaries.

    const std::string hash = safe_content_hash(rec.content_hash, rec.text);
    const std::string cache_key =
        std::string(to_string(rec.scope)) + ":" + rec.game_id + ":" + rec.id;

    ScoredCandidate sc;
    sc.hit.scope = rec.scope;
    sc.hit.record = rec;
    sc.hit.is_summary = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sc.tokens = get_or_tokenize_locked(cache_key, hash, rec.text);
    }
    sc.dedup_key = std::string(to_string(rec.scope)) + "|" + rec.game_id + "|" + hash;
    sc.norm_text = normalize_memory_text_for_dedup(rec.text);
    sc.updated_at_ms = rec.updated_at_ms;
    sc.created_at_ms = rec.created_at_ms;
    sc.pinned = rec.pinned;
    sc.seq_index = seq++;
    sc.stable_id = rec.id;
    sc.effective_importance = compute_effective_importance(rec, effective_now, policy);
    const std::int64_t ref_ts =
        effective_reference_ts(rec.updated_at_ms, rec.created_at_ms, rec.last_accessed_ms);
    sc.recency_factor = rec.pinned
                            ? 1.0
                            : compute_recency_factor(ref_ts, effective_now,
                                                     half_life_for_scope(rec.scope, policy));
    candidates.push_back(std::move(sc));
  };

  if (want_general) {
    std::vector<MemoryRecord> general;
    const MemoryResult gres = store_.list_records(MemoryScope::General, {}, general);
    if (gres.ok) {
      for (const auto& rec : general) {
        ingest_record(rec);
      }
    }
  }

  // Strictly match active_game_id: empty active_game_id loads ZERO game memories.
  if (want_game && has_valid_active_game) {
    std::vector<MemoryRecord> game_recs;
    const MemoryResult gr =
        store_.list_records(MemoryScope::Game, query.active_game_id, game_recs);
    if (gr.ok) {
      for (const auto& rec : game_recs) {
        ingest_record(rec);
      }
    }
  }

  if (want_episodic) {
    std::vector<EpisodicSummary> summaries;
    const MemoryResult sres = store_.list_episodic_summaries(summaries);
    if (sres.ok) {
      for (const auto& summary : summaries) {
        // Episodic provenance isolation:
        // - If a summary carries a game_id, it MUST exactly match a valid active_game_id.
        // - If query.conversation_id is set, summary.conversation_id MUST match it.
        if (!summary.game_id.empty()) {
          if (!has_valid_active_game || summary.game_id != query.active_game_id) {
            ++out.excluded_by_scope;
            continue;
          }
        }
        if (!query.conversation_id.empty() && summary.conversation_id != query.conversation_id) {
          ++out.excluded_by_scope;
          continue;
        }
        if (query.pinned_only && !summary.pinned) {
          continue;
        }
        if (!query.category.empty() && query.category != "episodic" &&
            query.category != to_string(summary.category)) {
          continue;
        }

        const std::string hash = safe_content_hash(summary.content_hash, summary.text);
        const std::string cache_key =
            "episodic:" + summary.conversation_id + ":" + summary.game_id + ":" + summary.id;

        ScoredCandidate sc;
        sc.hit.scope = MemoryScope::Episodic;
        sc.hit.summary = summary;
        sc.hit.is_summary = true;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          sc.tokens = get_or_tokenize_locked(cache_key, hash, summary.text);
        }
        sc.dedup_key = "episodic|" + summary.conversation_id + "|" + summary.game_id + "|" + hash;
        sc.norm_text = normalize_memory_text_for_dedup(summary.text);
        sc.updated_at_ms = summary.updated_at_ms;
        sc.created_at_ms = summary.created_at_ms;
        sc.pinned = summary.pinned;
        sc.seq_index = seq++;
        sc.stable_id = summary.id;
        sc.effective_importance =
            compute_summary_effective_importance(summary, effective_now, policy);
        const std::int64_t ref_ts = effective_reference_ts(
            summary.updated_at_ms, summary.created_at_ms, summary.last_accessed_ms);
        sc.recency_factor =
            summary.pinned ? 1.0
                           : compute_recency_factor(ref_ts, effective_now,
                                                    half_life_for_scope(MemoryScope::Episodic, policy));
        candidates.push_back(std::move(sc));
      }
    }

    // Phase 2.6D.2: Search active and archived episodic transcript messages strictly
    // within the requested valid conversation_id so unrelated conversations are never mixed.
    if (query.include_episodic_messages && !query.conversation_id.empty() &&
        is_valid_conversation_id(query.conversation_id) && !query.pinned_only) {
      auto ingest_episodic_msg = [&](const EpisodicMessageRecord& msg, bool is_archived) {
        if (msg.conversation_id != query.conversation_id) {
          ++out.excluded_by_scope;
          return;
        }
        if (!msg.game_id.empty()) {
          if (!has_valid_active_game || msg.game_id != query.active_game_id) {
            ++out.excluded_by_scope;
            return;
          }
        }
        if (!query.exclude_message_id.empty() && msg.message.id == query.exclude_message_id) {
          return;
        }
        if (!query.category.empty() && query.category != "episodic" &&
            !(is_archived && query.category == "episodic_archive")) {
          return;
        }
        if (is_command_or_confirmation_message(msg.message.content)) {
          return;
        }

        const std::string hash = safe_content_hash(msg.content_hash, msg.message.content);
        const std::string cache_key =
            (is_archived ? std::string("ep_arch:") : std::string("ep_act:")) +
            msg.conversation_id + ":" + msg.game_id + ":" + msg.message.id;

        ScoredCandidate sc;
        sc.hit.scope = MemoryScope::Episodic;
        sc.hit.episodic_message = msg;
        sc.hit.is_summary = false;
        sc.hit.is_message = true;
        sc.hit.is_archived = is_archived;
        {
          std::lock_guard<std::mutex> lock(mutex_);
          sc.tokens = get_or_tokenize_locked(cache_key, hash, msg.message.content);
        }
        sc.dedup_key = "epmsg|" + msg.conversation_id + "|" + msg.game_id + "|" + hash;
        sc.norm_text = normalize_memory_text_for_dedup(msg.message.content);
        sc.updated_at_ms = msg.message.timestamp_ms;
        sc.created_at_ms = msg.message.timestamp_ms;
        sc.pinned = false;
        sc.seq_index = seq++;
        sc.stable_id = msg.message.id;
        sc.require_lexical_match = true;
        const double base_imp = is_archived ? 0.25 : 0.35;
        sc.effective_importance =
            policy.decay_enabled
                ? clamp01(base_imp *
                          compute_decay_multiplier(msg.message.timestamp_ms, effective_now,
                                                   half_life_for_scope(MemoryScope::Episodic, policy)))
                : base_imp;
        sc.recency_factor = compute_recency_factor(
            msg.message.timestamp_ms, effective_now,
            half_life_for_scope(MemoryScope::Episodic, policy));
        candidates.push_back(std::move(sc));
      };

      std::vector<EpisodicMessageRecord> active_msgs;
      if (store_.list_episodic_messages(query.conversation_id, active_msgs).ok) {
        for (const auto& m : active_msgs) {
          ingest_episodic_msg(m, /*is_archived=*/false);
        }
      }
      if (query.include_archived_episodic) {
        std::vector<EpisodicMessageRecord> archived_msgs;
        if (store_.list_archived_episodic_messages(query.conversation_id, archived_msgs).ok) {
          for (const auto& m : archived_msgs) {
            ingest_episodic_msg(m, /*is_archived=*/true);
          }
        }
      }
    }
  }

  out.candidates_scanned = candidates.size();
  out.estimated_cache_bytes = estimated_cache_bytes();

  if (candidates.empty()) {
    out.result = MemoryResult::success();
    return out;
  }

  // Deterministic BM25-lite lexical scoring.
  const std::vector<std::string> qtokens = tokenize_memory_text(query.text, kMemoryMaxQueryTokens);
  std::unordered_set<std::string> unique_q(qtokens.begin(), qtokens.end());

  if (!unique_q.empty()) {
    const double n_docs = static_cast<double>(candidates.size());
    double total_len = 0.0;
    std::unordered_map<std::string, std::size_t> df;

    for (const auto& c : candidates) {
      total_len += static_cast<double>(c.tokens.size());
      std::unordered_set<std::string> seen;
      for (const auto& tok : c.tokens) {
        if (unique_q.find(tok) != unique_q.end() && seen.insert(tok).second) {
          df[tok] += 1;
        }
      }
    }
    const double avg_dl = total_len > 0.0 ? (total_len / n_docs) : 1.0;

    for (auto& c : candidates) {
      std::unordered_map<std::string, std::size_t> tf;
      for (const auto& tok : c.tokens) {
        if (unique_q.find(tok) != unique_q.end()) {
          tf[tok] += 1;
        }
      }
      const double dl = static_cast<double>(c.tokens.size());
      double bm25 = 0.0;
      for (const auto& term : unique_q) {
        const auto tf_it = tf.find(term);
        if (tf_it == tf.end()) continue;
        const double f = static_cast<double>(tf_it->second);
        const auto df_it = df.find(term);
        const double doc_freq = (df_it != df.end()) ? static_cast<double>(df_it->second) : 0.0;
        const double idf = std::log(((n_docs - doc_freq + 0.5) / (doc_freq + 0.5)) + 1.0);
        const double denom = f + kMemoryBm25K1 * (1.0 - kMemoryBm25B + kMemoryBm25B * (dl / avg_dl));
        bm25 += idf * ((f * (kMemoryBm25K1 + 1.0)) / (denom > 0.0 ? denom : 1.0));
      }
      c.raw_bm25 = bm25;
    }
  }

  // Filter out raw episodic transcript lines lacking lexical match so ordinary
  // chat filler never crowds out durable memories or summaries.
  candidates.erase(
      std::remove_if(candidates.begin(), candidates.end(),
                     [](const ScoredCandidate& c) {
                       return c.require_lexical_match && c.raw_bm25 <= 0.0;
                     }),
      candidates.end());

  if (candidates.empty()) {
    out.result = MemoryResult::success();
    return out;
  }

  for (auto& c : candidates) {
    const double lexical_norm =
        (c.raw_bm25 > 0.0) ? (c.raw_bm25 / (c.raw_bm25 + 1.0)) : 0.0;
    double score = (lexical_norm * kMemoryWeightLexical) +
                   (c.effective_importance * kMemoryWeightImportance) +
                   (c.recency_factor * kMemoryWeightRecency);
    if (c.pinned) {
      score += kMemoryPinBonus;
    }
    c.hit.score = score;
  }

  // Sort deterministically: score desc, pinned desc, reliable timestamp tie-break,
  // then stable sequence index / ID so wall-clock skew never breaks ordering.
  std::sort(candidates.begin(), candidates.end(),
            [](const ScoredCandidate& a, const ScoredCandidate& b) {
              if (std::fabs(a.hit.score - b.hit.score) > kScoreTieEpsilon) {
                return a.hit.score > b.hit.score;
              }
              if (a.pinned != b.pinned) {
                return a.pinned && !b.pinned;
              }
              if (a.updated_at_ms > 0 && b.updated_at_ms > 0 &&
                  a.updated_at_ms != b.updated_at_ms) {
                return a.updated_at_ms > b.updated_at_ms;
              }
              if (a.created_at_ms > 0 && b.created_at_ms > 0 &&
                  a.created_at_ms != b.created_at_ms) {
                return a.created_at_ms > b.created_at_ms;
              }
              if (a.seq_index != b.seq_index) {
                return a.seq_index < b.seq_index;
              }
              return a.stable_id < b.stable_id;
            });

  // Collapse exact duplicates within the same (scope, game_id) keeping the highest-ranked hit.
  std::unordered_set<std::string> seen_hashes;
  std::unordered_set<std::string> seen_norm;
  out.hits.reserve(std::min(query.max_results, candidates.size()));

  for (auto& c : candidates) {
    if (out.hits.size() >= query.max_results) {
      break;
    }
    const std::string item_conv = c.hit.is_summary
                                      ? c.hit.summary.conversation_id
                                      : (c.hit.is_message ? c.hit.episodic_message.conversation_id
                                                          : std::string());
    const std::string item_game = c.hit.is_summary
                                      ? c.hit.summary.game_id
                                      : (c.hit.is_message ? c.hit.episodic_message.game_id
                                                          : c.hit.record.game_id);
    const std::string norm_key = std::string(to_string(c.hit.scope)) + "|" +
                                 ((c.hit.is_summary || c.hit.is_message)
                                      ? (item_conv + "|" + item_game)
                                      : item_game) +
                                 "|" + c.norm_text;
    const bool dup_hash = !seen_hashes.insert(c.dedup_key).second;
    const bool dup_norm = !c.norm_text.empty() && !seen_norm.insert(norm_key).second;
    if (dup_hash || dup_norm) {
      ++out.exact_duplicates_collapsed;
      continue;
    }
    out.hits.push_back(std::move(c.hit));
  }

  out.result = MemoryResult::success();
  return out;
}

void register_memory_retriever_cleanup(ResourceManager& rm, IMemoryRetriever& retriever) {
  rm.register_cleanup_callback(
      "persistent_memory",
      [&retriever](PressureLevel level, const std::string& reason) -> std::uint64_t {
        const std::uint64_t before = retriever.estimated_cache_bytes();
        if (level == PressureLevel::Elevated || level == PressureLevel::Critical) {
          retriever.release_cache(level, reason);
        } else if (level == PressureLevel::Normal) {
          retriever.release_cache(PressureLevel::Normal, reason);
        }
        const std::uint64_t after = retriever.estimated_cache_bytes();
        return before > after ? (before - after) : 0ull;
      });
}

}  // namespace orbit
