// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/episodic_consolidator.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace orbit {

namespace {

std::int64_t wall_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

unsigned char ascii_lower_byte(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return static_cast<unsigned char>(c + ('a' - 'A'));
  return c;
}

bool is_ascii_alpha(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_ascii_upper(unsigned char c) {
  return c >= 'A' && c <= 'Z';
}

bool is_ascii_alnum(unsigned char c) {
  return is_ascii_alpha(c) || (c >= '0' && c <= '9');
}

bool is_ascii_ws(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string to_ascii_lower(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(ascii_lower_byte(c)));
  }
  return out;
}

// Collapses ASCII whitespace and strips disallowed C0/DEL control bytes while
// preserving all valid multi-byte UTF-8 sequences verbatim.
std::string clean_clause_text(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  bool prev_space = true;
  for (unsigned char c : raw) {
    if (is_ascii_ws(c)) {
      if (!prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    if (c < 0x20u || c == 0x7Fu) {
      continue;
    }
    out.push_back(static_cast<char>(c));
    prev_space = false;
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

std::string normalize_key_text(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  bool prev_space = true;
  for (unsigned char c : s) {
    if (is_ascii_ws(c)) {
      if (!prev_space) {
        out.push_back(' ');
        prev_space = true;
      }
      continue;
    }
    if (c < 0x20u || c == 0x7Fu) {
      continue;
    }
    // Strip trailing/repeated ASCII punctuation for matching stability only.
    if (c == '.' || c == '!' || c == ',' || c == ';' || c == ':') {
      continue;
    }
    out.push_back(static_cast<char>(ascii_lower_byte(c)));
    prev_space = false;
  }
  while (!out.empty() && out.back() == ' ') {
    out.pop_back();
  }
  return out;
}

std::string truncate_utf8_safe(const std::string& text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) return text;
  if (max_bytes == 0) return {};
  std::size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) {
    --end;
  }
  return text.substr(0, end);
}

std::string truncate_with_ellipsis_utf8(const std::string& text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) return text;
  if (max_bytes == 0) return {};
  if (max_bytes < 8) return truncate_utf8_safe(text, max_bytes);
  std::string out = truncate_utf8_safe(text, max_bytes - 3);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  if (out.size() + 3 <= max_bytes) {
    out += "...";
  }
  return out;
}

bool is_command_or_noise_message(const EpisodicMessageRecord& rec) {
  if (rec.message.role == MessageRole::System) return true;
  if (rec.message.is_fallback) return true;
  const std::string c = clean_clause_text(rec.message.content);
  if (c.empty()) return true;
  if (c.compare(0, 9, "/remember") == 0 ||
      c.compare(0, 7, "/forget") == 0 ||
      c.compare(0, 9, "/memories") == 0 ||
      c.compare(0, 27, "Stored in persistent memory") == 0 ||
      c.compare(0, 19, "Forgot memory entry") == 0 ||
      c.compare(0, 23, "Saved persistent memor") == 0 ||
      c.compare(0, 28, "No saved persistent memories") == 0) {
    return true;
  }
  return false;
}

// Case-insensitive phrase check requiring ASCII word boundaries where edges are alnum.
bool contains_phrase_ci(const std::string& lower_text, const char* lower_phrase) {
  const std::string phrase(lower_phrase);
  if (phrase.empty() || lower_text.size() < phrase.size()) return false;
  const bool edge_l = is_ascii_alnum(static_cast<unsigned char>(phrase.front()));
  const bool edge_r = is_ascii_alnum(static_cast<unsigned char>(phrase.back()));
  std::size_t pos = 0;
  while ((pos = lower_text.find(phrase, pos)) != std::string::npos) {
    const bool left_ok =
        !edge_l || pos == 0 || !is_ascii_alnum(static_cast<unsigned char>(lower_text[pos - 1]));
    const std::size_t end = pos + phrase.size();
    const bool right_ok =
        !edge_r || end >= lower_text.size() ||
        !is_ascii_alnum(static_cast<unsigned char>(lower_text[end]));
    if (left_ok && right_ok) {
      return true;
    }
    ++pos;
  }
  return false;
}

bool contains_any_phrase(const std::string& lower_text,
                         const char* const* phrases,
                         std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    if (contains_phrase_ci(lower_text, phrases[i])) return true;
  }
  return false;
}

bool is_stopword(const std::string& lower_tok) {
  static const std::unordered_set<std::string> kStops = {
      "the", "and", "for", "with", "that", "this", "from", "are", "was", "were",
      "have", "has", "had", "not", "but", "you", "your", "can", "will", "what",
      "how", "when", "where", "who", "why", "into", "about", "our", "out", "use",
      "just", "very", "also", "then", "than", "them", "they", "their", "there",
      "here", "been", "being", "does", "did", "doing", "done", "more", "some",
      "such", "only", "over", "after", "before", "going", "want", "like", "dont",
      "decided", "decision", "prefer", "preference", "instead", "actually",
      "plan", "changed", "mind", "switched", "switching", "still", "need",
      "needs", "using", "chose", "choose", "agreed", "always", "never", "avoid",
      "please", "keep", "make", "sure", "thing", "things", "really", "well",
      "nice", "good", "okay", "yeah", "sure", "maybe", "today", "yesterday",
      "tomorrow", "again", "back", "next", "last", "first", "second", "third",
      "one", "two", "three", "much", "many", "very", "too", "yet", "now", "all",
      "any", "each", "both", "its", "him", "her", "she", "his", "would", "could",
      "should", "might", "shall", "let", "lets", "got", "get", "getting",
  };
  return kStops.find(lower_tok) != kStops.end();
}

std::vector<std::string> extract_topic_tokens(const std::string& text) {
  std::vector<std::string> out;
  std::string cur;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char uc = static_cast<unsigned char>(text[i]);
    if (is_ascii_alnum(uc)) {
      cur.push_back(static_cast<char>(ascii_lower_byte(uc)));
    } else if (uc >= 0x80u) {
      cur.push_back(static_cast<char>(uc));
    } else {
      if (cur.size() >= 3 && !is_stopword(cur)) {
        out.push_back(std::move(cur));
      }
      cur.clear();
    }
  }
  if (cur.size() >= 3 && !is_stopword(cur)) {
    out.push_back(std::move(cur));
  }
  return out;
}

std::size_t count_shared_tokens(const std::vector<std::string>& a,
                                const std::vector<std::string>& b) {
  if (a.empty() || b.empty()) return 0;
  std::unordered_set<std::string> sa(a.begin(), a.end());
  std::unordered_set<std::string> counted;
  std::size_t hits = 0;
  for (const auto& t : b) {
    if (sa.count(t) != 0 && counted.insert(t).second) {
      ++hits;
    }
  }
  return hits;
}

int detect_polarity(const std::string& lower_text) {
  static const char* const kNeg[] = {
      "do not", "don't", "never", "avoid", "no longer", "stopped", "stop ",
      "dislike", "hate", "skip", "disable", "disabled", "drop", "dropped",
      "cancel", "cancelled", "canceled", "without", "not using", "won't",
      "will not", "against", "reject", "rejected", "instead of", "rather than",
  };
  static const char* const kPos[] = {
      "prefer", "like", "love", "always", "use", "using", "enable", "enabled",
      "keep", "choose", "chose", "decided to", "going with", "settled on",
      "switched to", "switching to", "pick", "picked", "want to", "favor",
      "favour",
  };
  const bool has_neg = contains_any_phrase(lower_text, kNeg, sizeof(kNeg) / sizeof(kNeg[0]));
  const bool has_pos = contains_any_phrase(lower_text, kPos, sizeof(kPos) / sizeof(kPos[0]));
  if (has_neg && !has_pos) return -1;
  if (has_pos && !has_neg) return 1;
  if (has_neg && has_pos) return -1;  // e.g. "I decided not to use X" / "instead of X"
  return 0;
}

// Splits a message into clean sentence-like clauses without splitting inside
// UTF-8 multi-byte sequences or decimal numbers.
std::vector<std::string> split_clauses(const std::string& text) {
  std::vector<std::string> clauses;
  std::string cur;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c == '\n' || c == '\r' || c == ';' || c == '!' || c == '?') {
      if (c == '?' || c == '!') {
        cur.push_back(static_cast<char>(c));
      }
      const std::string cleaned = clean_clause_text(cur);
      if (cleaned.size() >= 6) {
        clauses.push_back(cleaned);
      }
      cur.clear();
      continue;
    }
    if (c == '.') {
      const bool prev_digit =
          (i > 0 && text[i - 1] >= '0' && text[i - 1] <= '9');
      const bool next_digit =
          (i + 1 < text.size() && text[i + 1] >= '0' && text[i + 1] <= '9');
      const bool next_boundary =
          (i + 1 >= text.size() || is_ascii_ws(static_cast<unsigned char>(text[i + 1])));
      if (!(prev_digit && next_digit) && next_boundary) {
        const std::string cleaned = clean_clause_text(cur);
        if (cleaned.size() >= 6) {
          clauses.push_back(cleaned);
        }
        cur.clear();
        continue;
      }
    }
    cur.push_back(static_cast<char>(c));
  }
  const std::string tail = clean_clause_text(cur);
  if (tail.size() >= 6) {
    clauses.push_back(tail);
  }
  return clauses;
}

bool is_trivial_question(const std::string& lower_clause) {
  static const char* const kTrivial[] = {
      "how are you", "what's up", "whats up", "are you there",
      "can you hear", "hello?", "hi?", "hey?", "ok?", "okay?",
      "really?", "right?", "you sure?",
  };
  return contains_any_phrase(lower_clause, kTrivial, sizeof(kTrivial) / sizeof(kTrivial[0]));
}

bool is_plan_change_clause(const std::string& lower_clause) {
  static const char* const kMarkers[] = {
      "changed my mind", "change of plan", "changed our plan", "updated plan",
      "revised plan", "new plan", "switching to", "switched to",
      "switching from", "switched from", "no longer", "moved from",
      "rather than", "instead of", "scratch that", "forget that plan",
      "cancel that", "cancelled that", "canceled that", "we pivoted",
      "pivot to", "pivoted to", "replacing ", "override previous",
      "actually,", "actually ", "not anymore", "decided against",
  };
  return contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]));
}

bool is_decision_clause(const std::string& lower_clause) {
  static const char* const kMarkers[] = {
      "decided to", "decided on", "decision:", "decision is", "we will",
      "we'll", "i will", "i'll", "let's", "lets go with", "going with",
      "chose to", "choose to", "chosen ", "settled on", "agreed to",
      "agreed on", "confirmed we", "plan is to", "our plan is", "my plan is",
      "commit to", "committed to", "locking in",
  };
  return contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]));
}

bool is_preference_clause(const std::string& lower_clause) {
  static const char* const kMarkers[] = {
      "i prefer", "prefer ", "my preference", "preference is", "i like to",
      "i really like", "i love ", "i dislike", "i hate ", "i avoid",
      "don't like", "do not like", "please keep", "always use", "never use",
      "rather use", "favorite ", "favourite ", "i favor", "i favour",
      "keep responses", "spoiler-free", "no spoilers", "without spoilers",
  };
  return contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]));
}

// Returns 0 = none, 1 = completed/succeeded, 2 = failed/blocked.
int classify_outcome_clause(const std::string& lower_clause) {
  static const char* const kFail[] = {
      "failed", "failure", "crashed", "crash", "broken", "blocked by",
      "couldn't", "could not", "unable to", "timed out", "timeout",
      "error:", "aborted", "lost to", "died to", "stuck on", "didn't work",
      "did not work", "build failed", "test failed", "rejected",
  };
  static const char* const kComplete[] = {
      "completed", "finished", "succeeded", "success", "passed", "fixed",
      "resolved", "unlocked", "defeated", "beat the", "cleared the",
      "cleared ", "deployed", "works now", "working now", "solved",
      "achieved", "done with", "won against", "verified",
  };
  if (contains_any_phrase(lower_clause, kFail, sizeof(kFail) / sizeof(kFail[0]))) {
    return 2;
  }
  if (contains_any_phrase(lower_clause, kComplete, sizeof(kComplete) / sizeof(kComplete[0]))) {
    return 1;
  }
  return 0;
}

bool is_pending_action_clause(const std::string& clause, const std::string& lower_clause) {
  if (!clause.empty() && clause.back() == '?') {
    if (clause.size() >= 12 && !is_trivial_question(lower_clause) &&
        extract_topic_tokens(clause).size() >= 2) {
      return true;
    }
    return false;
  }
  static const char* const kMarkers[] = {
      "need to", "needs to", "todo", "to-do", "pending", "next step",
      "follow up", "follow-up", "remind me", "still need", "haven't yet",
      "have not yet", "not yet", "must ", "will check", "unresolved",
      "open question", "investigate", "revisit", "remaining task",
      "we should", "i should", "action item",
  };
  return contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]));
}

bool is_progress_clause(const std::string& lower_clause) {
  static const char* const kMarkers[] = {
      "progress:", "milestone", "reached ", "chapter ", "act ", "phase ",
      "stage ", "halfway", "currently at", "upgraded ", "crafted ",
      "collected ", "implemented ", "configured ", "built ", "level ",
      "completed step", "step ", "checkpoint", "percent",
  };
  if (contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]))) {
    return true;
  }
  // Check explicit percentage token like "60%" or "100%".
  for (std::size_t i = 1; i < lower_clause.size(); ++i) {
    if (lower_clause[i] == '%' &&
        lower_clause[i - 1] >= '0' && lower_clause[i - 1] <= '9') {
      return true;
    }
  }
  return false;
}

bool is_event_clause(const std::string& lower_clause) {
  static const char* const kMarkers[] = {
      "happened", "occurred", "started ", "began ", "discovered", "found ",
      "met ", "encountered", "triggered", "arrived", "entered ",
      "picked up", "dropped ", "saved ", "loaded ", "unlocked ",
      "opened ", "acquired ", "received ", "spawned ",
  };
  return contains_any_phrase(lower_clause, kMarkers, sizeof(kMarkers) / sizeof(kMarkers[0]));
}

bool is_common_capitalized_word(const std::string& lower_w) {
  static const std::unordered_set<std::string> kCommon = {
      "the", "this", "that", "these", "those", "here", "there", "then", "when",
      "where", "what", "which", "while", "with", "from", "into", "about",
      "after", "before", "today", "tomorrow", "yesterday", "monday", "tuesday",
      "wednesday", "thursday", "friday", "saturday", "sunday", "january",
      "february", "march", "april", "may", "june", "july", "august",
      "september", "october", "november", "december", "yes", "yeah", "okay",
      "sure", "just", "also", "still", "very", "good", "great", "nice", "well",
      "actually", "instead", "decision", "preference", "progress", "pending",
      "todo", "note", "please", "thank", "thanks", "hello", "hey", "orbit",
  };
  return kCommon.find(lower_w) != kCommon.end();
}

std::string extract_named_entities(const std::string& clause) {
  std::vector<std::string> entities;
  std::unordered_set<std::string> seen_lower;
  auto push_entity = [&](const std::string& raw_ent) {
    const std::string ent = clean_clause_text(raw_ent);
    if (ent.size() < 2 || ent.size() > 48) return;
    const std::string lower = to_ascii_lower(ent);
    if (is_common_capitalized_word(lower)) return;
    if (seen_lower.insert(lower).second) {
      entities.push_back(ent);
    }
  };

  // 1. Explicit PS5 title IDs (e.g., PPSA01234, CUSA12345).
  for (std::size_t i = 0; i + 9 <= clause.size(); ++i) {
    const bool prefix =
        (clause.compare(i, 4, "PPSA") == 0 || clause.compare(i, 4, "CUSA") == 0);
    if (!prefix) continue;
    bool digits = true;
    for (std::size_t d = 0; d < 5; ++d) {
      if (clause[i + 4 + d] < '0' || clause[i + 4 + d] > '9') {
        digits = false;
        break;
      }
    }
    const bool left_ok = (i == 0 || !is_ascii_alnum(static_cast<unsigned char>(clause[i - 1])));
    const bool right_ok =
        (i + 9 >= clause.size() || !is_ascii_alnum(static_cast<unsigned char>(clause[i + 9])));
    if (digits && left_ok && right_ok) {
      push_entity(clause.substr(i, 9));
    }
  }

  // 2. Quoted names (e.g., "Stormveil Castle").
  std::size_t qpos = 0;
  while ((qpos = clause.find('"', qpos)) != std::string::npos) {
    const std::size_t qend = clause.find('"', qpos + 1);
    if (qend == std::string::npos) break;
    const std::string inside = clean_clause_text(clause.substr(qpos + 1, qend - qpos - 1));
    if (inside.size() >= 3 && inside.size() <= 40 &&
        is_ascii_upper(static_cast<unsigned char>(inside[0]))) {
      push_entity(inside);
    }
    qpos = qend + 1;
  }

  // 3. Explicit multi-word capitalized proper names appearing mid-sentence.
  std::size_t word_idx = 0;
  std::size_t i = 0;
  while (i < clause.size() && entities.size() < 4) {
    while (i < clause.size() && !is_ascii_alpha(static_cast<unsigned char>(clause[i]))) {
      ++i;
    }
    if (i >= clause.size()) break;
    const std::size_t wstart = i;
    while (i < clause.size() &&
           (is_ascii_alnum(static_cast<unsigned char>(clause[i])) ||
            clause[i] == '-' || clause[i] == '\'')) {
      ++i;
    }
    const std::string first_word = clause.substr(wstart, i - wstart);
    const std::string first_lower = to_ascii_lower(first_word);
    if (first_word.size() >= 2 && is_ascii_upper(static_cast<unsigned char>(first_word[0])) &&
        !is_common_capitalized_word(first_lower)) {
      // Check for following capitalized word(s) to form a strong proper noun phrase.
      std::string phrase = first_word;
      std::size_t j = i;
      int extra_words = 0;
      while (extra_words < 2 && j < clause.size() && clause[j] == ' ') {
        std::size_t nw = j + 1;
        if (nw >= clause.size() || !is_ascii_upper(static_cast<unsigned char>(clause[nw]))) {
          break;
        }
        std::size_t ne = nw;
        while (ne < clause.size() &&
               (is_ascii_alnum(static_cast<unsigned char>(clause[ne])) || clause[ne] == '-')) {
          ++ne;
        }
        const std::string next_w = clause.substr(nw, ne - nw);
        if (next_w.size() >= 2 && !is_common_capitalized_word(to_ascii_lower(next_w))) {
          phrase += " " + next_w;
          j = ne;
          ++extra_words;
        } else {
          break;
        }
      }
      if (extra_words > 0) {
        push_entity(phrase);
        i = j;
      } else if (word_idx > 0 && first_word.size() >= 4 &&
                 clause.find("boss") != std::string::npos) {
        push_entity(first_word);
      } else if (word_idx > 0 && first_word.size() >= 4) {
        // Require explicit entity context marker before accepting a single mid-sentence noun.
        const std::string lower_clause = to_ascii_lower(clause);
        static const char* const kCtx[] = {
            "boss", "npc", "weapon", "item", "quest", "location", "project",
            "character", "area", "zone", "build", "map", "dungeon", "relic",
        };
        if (contains_any_phrase(lower_clause, kCtx, sizeof(kCtx) / sizeof(kCtx[0]))) {
          push_entity(first_word);
        }
      }
    }
    ++word_idx;
  }

  if (entities.empty()) return {};
  std::ostringstream oss;
  for (std::size_t k = 0; k < entities.size() && k < 3; ++k) {
    if (k > 0) oss << ", ";
    oss << entities[k];
  }
  return oss.str();
}

const char* label_for_category(EpisodicSummaryCategory cat, int outcome_kind) {
  switch (cat) {
    case EpisodicSummaryCategory::PlanChange: return "Plan change: ";
    case EpisodicSummaryCategory::Decision: return "Decision: ";
    case EpisodicSummaryCategory::Preference: return "Preference: ";
    case EpisodicSummaryCategory::Outcome:
      return (outcome_kind == 2) ? "Outcome (failed): " : "Outcome (completed): ";
    case EpisodicSummaryCategory::PendingAction: return "Pending: ";
    case EpisodicSummaryCategory::Progress: return "Progress: ";
    case EpisodicSummaryCategory::Event: return "Event: ";
    case EpisodicSummaryCategory::Entity: return "Entity: ";
    case EpisodicSummaryCategory::General: return "";
  }
  return "";
}

std::string build_provenance_string(EpisodicSummaryCategory cat,
                                    const std::vector<std::string>& source_ids,
                                    const std::vector<std::int64_t>& source_ts,
                                    const std::string& supersedes_id) {
  std::ostringstream oss;
  oss << "ep_v" << kEpisodicConsolidationVersion << ":cat=" << to_string(cat)
      << ";n=" << source_ids.size();
  if (!source_ids.empty()) {
    oss << ";src=" << source_ids.front();
    if (source_ids.size() > 1) {
      oss << ".." << source_ids.back();
    }
  }
  if (!source_ts.empty()) {
    oss << ";ts=" << source_ts.front();
    if (source_ts.size() > 1 && source_ts.back() != source_ts.front()) {
      oss << ".." << source_ts.back();
    }
  }
  if (!supersedes_id.empty()) {
    oss << ";sup=" << supersedes_id;
  }
  return truncate_utf8_safe(oss.str(), kMaxMemoryProvenanceLength);
}

std::string make_deterministic_summary_id(const std::string& conv_id,
                                          const std::string& game_id,
                                          EpisodicSummaryCategory cat,
                                          const std::string& norm_text,
                                          const std::string& supersedes_id) {
  const std::string seed = conv_id + "|" + game_id + "|" + to_string(cat) + "|" +
                           supersedes_id + "|" + norm_text;
  return "csum-" + compute_sha256_hex(seed).substr(0, 20);
}

bool summaries_equal_strict(const EpisodicSummary& a, const EpisodicSummary& b) {
  return a.id == b.id &&
         a.conversation_id == b.conversation_id &&
         a.game_id == b.game_id &&
         a.text == b.text &&
         a.turn_range_start == b.turn_range_start &&
         a.turn_range_end == b.turn_range_end &&
         a.message_count == b.message_count &&
         a.created_at_ms == b.created_at_ms &&
         a.updated_at_ms == b.updated_at_ms &&
         a.importance == b.importance &&
         a.pinned == b.pinned &&
         a.content_hash == b.content_hash &&
         a.source == b.source &&
         a.provenance == b.provenance &&
         a.category == b.category &&
         a.source_message_ids == b.source_message_ids &&
         a.source_timestamps_ms == b.source_timestamps_ms &&
         a.consolidation_version == b.consolidation_version &&
         a.supersedes_id == b.supersedes_id;
}

struct BuiltCandidate {
  EpisodicSummary summary;
  std::string norm_key;
  std::vector<std::string> topic_tokens;
  int polarity = 0;
};

}  // namespace

float default_importance_for_summary_category(EpisodicSummaryCategory category) {
  switch (category) {
    case EpisodicSummaryCategory::PlanChange: return 0.58f;
    case EpisodicSummaryCategory::Decision: return 0.56f;
    case EpisodicSummaryCategory::Outcome: return 0.54f;
    case EpisodicSummaryCategory::Preference: return 0.52f;
    case EpisodicSummaryCategory::PendingAction: return 0.50f;
    case EpisodicSummaryCategory::Progress: return 0.48f;
    case EpisodicSummaryCategory::Event: return 0.46f;
    case EpisodicSummaryCategory::Entity: return 0.40f;
    case EpisodicSummaryCategory::General: return default_importance_for_source(
        MemorySource::EpisodicConsolidation);
  }
  return 0.45f;
}

EpisodicConsolidator::EpisodicConsolidator(IPersistentMemoryStore& store,
                                           ResourceManager* resource_manager)
    : store_(store), resources_(resource_manager) {}

EpisodicConsolidationResult EpisodicConsolidator::consolidate_conversation(
    const std::string& conversation_id,
    const EpisodicConsolidationConfig& cfg) {
  EpisodicConsolidationResult out;
  out.conversation_id = conversation_id;

  if (!is_valid_conversation_id(conversation_id)) {
    out.result = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                       "Invalid conversation_id for consolidation");
    out.reason = out.result.error;
    return out;
  }
  if (cfg.cancel_flag && cfg.cancel_flag->load()) {
    out.cancelled = true;
    out.reason = "Consolidation cancelled before start";
    return out;
  }

  // Enforce ResourceManager pressure rules without holding ResourceManager locks.
  std::size_t eff_batch = std::max<std::size_t>(
      1, std::min<std::size_t>(cfg.batch_size, kMaxConsolidationBatchSize));
  std::size_t eff_summary_cap = cfg.max_summaries_per_conversation;
  std::size_t eff_summary_bytes = std::min<std::size_t>(cfg.max_summary_bytes,
                                                        kMaxEpisodicSummaryBytes);
  if (resources_ != nullptr) {
    const PressureLevel pressure = resources_->pressure_level();
    if (pressure == PressureLevel::Critical) {
      out.aborted_memory_pressure = true;
      out.reason = "Aborted episodic consolidation under critical memory pressure";
      return out;
    }
    if (pressure == PressureLevel::Elevated) {
      eff_batch = std::max<std::size_t>(1, eff_batch / 2);
      eff_summary_cap = std::min(eff_summary_cap, kElevatedMaxSummariesPerConversation);
      eff_summary_bytes = std::min(eff_summary_bytes, kElevatedMaxSummaryBytes);
    }
  }
  out.effective_batch_size = eff_batch;
  out.effective_summary_cap = eff_summary_cap;

  const std::size_t eff_src_cap = std::max<std::size_t>(
      1, std::min<std::size_t>(cfg.max_source_ids_per_summary, kMaxSummarySourceMessageIds));
  const std::int64_t effective_now = (cfg.now_ms > 0) ? cfg.now_ms : wall_now_ms();

  // Inspect existing summaries for this conversation only.
  std::vector<EpisodicSummary> all_existing;
  auto ls = store_.list_episodic_summaries(all_existing);
  if (!ls.ok) {
    out.result = ls;
    out.reason = ls.error;
    return out;
  }
  std::vector<EpisodicSummary> existing_conv;
  std::vector<EpisodicSummary> legacy_untyped;
  std::unordered_map<std::string, EpisodicSummary> existing_by_id;
  for (const auto& s : all_existing) {
    if (s.conversation_id != conversation_id) continue;
    existing_conv.push_back(s);
    existing_by_id[s.id] = s;
    if (s.consolidation_version == 0 && s.source_message_ids.empty()) {
      legacy_untyped.push_back(s);
    }
  }
  out.summaries_before = static_cast<std::uint32_t>(existing_conv.size());

  // Bounded batch scan across archived + active episodic messages.
  std::vector<BuiltCandidate> built;
  std::unordered_map<std::string, std::size_t> dedup_to_index;
  std::unordered_set<std::string> live_message_ids;
  std::size_t entity_count = 0;

  auto record_candidate = [&](const EpisodicMessageRecord& msg,
                              std::uint64_t ordinal,
                              EpisodicSummaryCategory cat,
                              const std::string& raw_body,
                              int outcome_kind,
                              bool allow_contradiction_link) {
    const std::string clean_body = clean_clause_text(raw_body);
    if (clean_body.empty()) return;

    const std::string norm_body = normalize_key_text(clean_body);
    if (norm_body.empty()) return;

    const std::vector<std::string> topic_toks = extract_topic_tokens(clean_body);
    const std::string lower_body = to_ascii_lower(clean_body);
    const int polarity = detect_polarity(lower_body);

    // Check chronological contradiction / revision against earlier Decision,
    // Preference, or PlanChange entries within the SAME (conversation_id, game_id).
    std::string supersedes_id;
    EpisodicSummaryCategory final_cat = cat;
    if (allow_contradiction_link &&
        (cat == EpisodicSummaryCategory::PlanChange ||
         cat == EpisodicSummaryCategory::Decision ||
         cat == EpisodicSummaryCategory::Preference)) {
      for (auto it = built.rbegin(); it != built.rend(); ++it) {
        if (it->summary.game_id != msg.game_id) continue;
        if (it->summary.category != EpisodicSummaryCategory::Decision &&
            it->summary.category != EpisodicSummaryCategory::Preference &&
            it->summary.category != EpisodicSummaryCategory::PlanChange) {
          continue;
        }
        if (it->norm_key == norm_body) {
          // Exact same statement repeated; not a contradiction.
          supersedes_id.clear();
          break;
        }
        const std::size_t shared = count_shared_tokens(it->topic_tokens, topic_toks);
        const bool explicit_pivot = (cat == EpisodicSummaryCategory::PlanChange);
        const bool polarity_flip =
            (polarity != 0 && it->polarity != 0 && polarity != it->polarity);
        if ((explicit_pivot && shared >= 1) || (polarity_flip && shared >= 1)) {
          supersedes_id = it->summary.id;
          final_cat = EpisodicSummaryCategory::PlanChange;
          break;
        }
      }
    }

    const std::string dedup_key = msg.game_id + "|" + to_string(final_cat) + "|" +
                                  supersedes_id + "|" + norm_body;
    const auto existing_idx_it = dedup_to_index.find(dedup_key);
    if (existing_idx_it != dedup_to_index.end()) {
      // Exact duplicate fact within the same (conv, game, category):
      // record additional provenance WITHOUT duplicating or inflating importance!
      EpisodicSummary& target = built[existing_idx_it->second].summary;
      if (std::find(target.source_message_ids.begin(),
                    target.source_message_ids.end(),
                    msg.message.id) == target.source_message_ids.end()) {
        if (target.source_message_ids.size() < eff_src_cap) {
          target.source_message_ids.push_back(msg.message.id);
        }
        if (target.source_timestamps_ms.size() < eff_src_cap) {
          target.source_timestamps_ms.push_back(msg.message.timestamp_ms);
        }
        ++target.message_count;
        if (ordinal > target.turn_range_end) target.turn_range_end = ordinal;
        if (msg.message.timestamp_ms > target.updated_at_ms) {
          target.updated_at_ms = msg.message.timestamp_ms;
        }
        target.provenance = build_provenance_string(
            target.category, target.source_message_ids,
            target.source_timestamps_ms, target.supersedes_id);
      }
      return;
    }

    if (final_cat == EpisodicSummaryCategory::Entity &&
        entity_count >= cfg.max_entity_summaries) {
      return;
    }

    const std::string label = label_for_category(final_cat, outcome_kind);
    const std::string full_text =
        truncate_with_ellipsis_utf8(label + clean_body, eff_summary_bytes);
    if (full_text.empty()) return;

    EpisodicSummary s;
    s.id = make_deterministic_summary_id(
        conversation_id, msg.game_id, final_cat, norm_body, supersedes_id);
    s.conversation_id = conversation_id;
    s.game_id = msg.game_id;
    s.text = full_text;
    s.turn_range_start = ordinal;
    s.turn_range_end = ordinal;
    s.message_count = 1;
    s.created_at_ms = (msg.message.timestamp_ms > 0) ? msg.message.timestamp_ms : effective_now;
    s.updated_at_ms = s.created_at_ms;
    s.last_accessed_ms = 0;
    s.importance = default_importance_for_summary_category(final_cat);
    s.access_count = 0;
    s.pinned = false;
    s.content_hash = compute_sha256_hex(s.text);
    s.source = MemorySource::EpisodicConsolidation;
    s.category = final_cat;
    s.source_message_ids.push_back(msg.message.id);
    s.source_timestamps_ms.push_back(msg.message.timestamp_ms);
    s.consolidation_version = cfg.consolidation_version;
    s.supersedes_id = supersedes_id;
    s.provenance = build_provenance_string(
        final_cat, s.source_message_ids, s.source_timestamps_ms, s.supersedes_id);

    // Preserve access metadata & pinned flag if this exact deterministic ID already existed.
    const auto prev_it = existing_by_id.find(s.id);
    if (prev_it != existing_by_id.end()) {
      s.pinned = prev_it->second.pinned;
      s.access_count = prev_it->second.access_count;
      s.last_accessed_ms = prev_it->second.last_accessed_ms;
    }

    BuiltCandidate bc;
    bc.summary = std::move(s);
    bc.norm_key = norm_body;
    bc.topic_tokens = topic_toks;
    bc.polarity = polarity;
    dedup_to_index[dedup_key] = built.size();
    built.push_back(std::move(bc));
    if (final_cat == EpisodicSummaryCategory::Entity) {
      ++entity_count;
    }
  };

  std::size_t offset = 0;
  std::size_t total_count = 0;
  std::uint64_t ordinal = 0;
  for (;;) {
    if (cfg.cancel_flag && cfg.cancel_flag->load()) {
      out.cancelled = true;
      out.reason = "Consolidation cancelled mid-batch; previous summaries preserved";
      return out;
    }
    if (resources_ != nullptr && resources_->pressure_level() == PressureLevel::Critical) {
      out.aborted_memory_pressure = true;
      out.reason = "Aborted consolidation mid-batch under critical memory pressure";
      return out;
    }

    std::vector<EpisodicMessageRecord> batch;
    const MemoryResult rr = store_.list_episodic_messages_range(
        conversation_id, offset, eff_batch, cfg.include_archived, batch, &total_count);
    if (!rr.ok) {
      out.result = rr;
      out.reason = rr.error;
      return out;
    }
    if (batch.empty()) {
      break;
    }

    ++out.batches_processed;
    for (const auto& msg : batch) {
      ++ordinal;
      ++out.messages_scanned;
      live_message_ids.insert(msg.message.id);

      // Defensive isolation check.
      if (msg.conversation_id != conversation_id) continue;
      if (is_command_or_noise_message(msg)) {
        ++out.messages_skipped_noise;
        continue;
      }

      const std::vector<std::string> clauses = split_clauses(msg.message.content);
      for (const auto& clause : clauses) {
        const std::string lower = to_ascii_lower(clause);
        bool extracted_structured = false;

        if (is_plan_change_clause(lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::PlanChange, clause, 0, true);
          extracted_structured = true;
        } else if (is_preference_clause(lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Preference, clause, 0, true);
          extracted_structured = true;
        } else if (is_decision_clause(lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Decision, clause, 0, true);
          extracted_structured = true;
        }

        const int outcome_kind = classify_outcome_clause(lower);
        if (outcome_kind != 0 && !extracted_structured) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Outcome, clause, outcome_kind, false);
          extracted_structured = true;
        }

        if (!extracted_structured && is_pending_action_clause(clause, lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::PendingAction, clause, 0, false);
          extracted_structured = true;
        }

        if (!extracted_structured && is_progress_clause(lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Progress, clause, 0, false);
          extracted_structured = true;
        }

        if (!extracted_structured && is_event_clause(lower)) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Event, clause, 0, false);
          extracted_structured = true;
        }

        // Named entities are extracted sparingly only when concrete proper/title
        // evidence is present.
        const std::string ents = extract_named_entities(clause);
        if (!ents.empty()) {
          record_candidate(msg, ordinal, EpisodicSummaryCategory::Entity, ents, 0, false);
        }
      }
    }

    offset += batch.size();
    if (offset >= total_count) {
      break;
    }
  }

  // Enforce per-conversation summary cap deterministically while preserving
  // higher-signal categories (PlanChange, Decision, Outcome, Preference,
  // PendingAction, Progress, Event, Entity) and chronological ordering within ties.
  std::vector<EpisodicSummary> final_summaries;
  final_summaries.reserve(legacy_untyped.size() + built.size());

  // Preserve pre-2.6D.3 legacy untyped summaries unless explicitly force-rebuilt.
  if (!cfg.force_rebuild) {
    for (const auto& leg : legacy_untyped) {
      final_summaries.push_back(leg);
    }
  }

  std::vector<std::size_t> indices(built.size());
  for (std::size_t i = 0; i < built.size(); ++i) indices[i] = i;

  if (final_summaries.size() + indices.size() > eff_summary_cap) {
    const std::size_t keep_budget =
        (eff_summary_cap > final_summaries.size())
            ? (eff_summary_cap - final_summaries.size())
            : 0;
    std::stable_sort(indices.begin(), indices.end(), [&](std::size_t a, std::size_t b) {
      const auto& sa = built[a].summary;
      const auto& sb = built[b].summary;
      if (sa.importance != sb.importance) return sa.importance > sb.importance;
      return sa.turn_range_end > sb.turn_range_end;
    });
    if (indices.size() > keep_budget) {
      indices.resize(keep_budget);
    }
    // Restore chronological order after selecting top items.
    std::sort(indices.begin(), indices.end());
  }

  for (std::size_t idx : indices) {
    final_summaries.push_back(std::move(built[idx].summary));
  }

  // Detect interrupted/duplicate/orphaned existing summaries for recovery metrics.
  std::unordered_set<std::string> seen_existing_norm;
  for (const auto& ex : existing_conv) {
    if (ex.consolidation_version > 0 && !ex.source_message_ids.empty()) {
      const std::string ex_norm = ex.game_id + "|" + to_string(ex.category) + "|" +
                                  ex.supersedes_id + "|" + normalize_key_text(ex.text);
      if (!seen_existing_norm.insert(ex_norm).second) {
        out.recovered_interrupted = true;
      }
      for (const auto& sid : ex.source_message_ids) {
        if (live_message_ids.count(sid) == 0) {
          out.recovered_interrupted = true;
          ++out.summaries_invalidated;
          break;
        }
      }
    }
  }

  // Compute diff stats against existing summaries.
  std::unordered_set<std::string> final_ids;
  for (const auto& s : final_summaries) {
    final_ids.insert(s.id);
    const auto it = existing_by_id.find(s.id);
    if (it == existing_by_id.end()) {
      ++out.summaries_added;
    } else if (summaries_equal_strict(it->second, s)) {
      ++out.summaries_unchanged;
    } else {
      ++out.summaries_updated;
    }
  }
  for (const auto& ex : existing_conv) {
    if (final_ids.count(ex.id) == 0 && ex.consolidation_version > 0) {
      // Count removed stale/superseded/duplicate summaries accurately.
      if (out.summaries_invalidated == 0) {
        out.recovered_interrupted = true;
      }
    }
  }

  out.summaries_after = static_cast<std::uint32_t>(final_summaries.size());

  const bool exact_same =
      existing_conv.size() == final_summaries.size() &&
      out.summaries_added == 0 &&
      out.summaries_updated == 0;
  if (exact_same && !cfg.force_rebuild) {
    out.idempotent_noop = true;
    out.reason = "Consolidation already up to date (no changes written)";
    return out;
  }

  if (cfg.cancel_flag && cfg.cancel_flag->load()) {
    out.cancelled = true;
    out.reason = "Consolidation cancelled before commit; previous summaries preserved";
    return out;
  }

  const MemoryResult wr = store_.replace_conversation_summaries(conversation_id, final_summaries);
  if (!wr.ok) {
    out.result = wr;
    out.reason = wr.error;
    return out;
  }

  out.reason = out.recovered_interrupted
                   ? "Consolidated episodic history and reconciled prior partial/stale summaries"
                   : "Consolidated episodic history deterministically";
  return out;
}

EpisodicConsolidationResult EpisodicConsolidator::invalidate_for_deleted_message(
    const std::string& conversation_id,
    const std::string& deleted_message_id,
    const EpisodicConsolidationConfig& cfg,
    IMemoryRetriever* retriever) {
  EpisodicConsolidationResult out;
  out.conversation_id = conversation_id;
  if (!is_valid_conversation_id(conversation_id) || !is_valid_entry_id(deleted_message_id)) {
    out.result = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                       "Invalid conversation_id or message_id");
    out.reason = out.result.error;
    return out;
  }

  // Delete the raw source message if it still exists.
  const MemoryResult rm_res = store_.remove_episodic_message(conversation_id, deleted_message_id);
  if (!rm_res.ok && rm_res.status != MemoryStoreStatus::NotFound) {
    out.result = rm_res;
    out.reason = rm_res.error;
    return out;
  }

  // Count summaries citing the deleted message before rebuilding.
  std::vector<EpisodicSummary> existing;
  std::uint32_t impacted = 0;
  if (store_.list_episodic_summaries(existing).ok) {
    for (const auto& s : existing) {
      if (s.conversation_id != conversation_id) continue;
      if (std::find(s.source_message_ids.begin(), s.source_message_ids.end(),
                    deleted_message_id) != s.source_message_ids.end()) {
        ++impacted;
      }
    }
  }

  EpisodicConsolidationConfig rebuild_cfg = cfg;
  rebuild_cfg.force_rebuild = true;
  out = consolidate_conversation(conversation_id, rebuild_cfg);
  if (impacted > out.summaries_invalidated) {
    out.summaries_invalidated = impacted;
  }
  if (retriever != nullptr) {
    retriever->release_cache(PressureLevel::Normal, "episodic_message_deleted");
  }
  return out;
}

EpisodicConsolidationResult EpisodicConsolidator::reconcile_missing_sources(
    const std::string& conversation_id,
    const EpisodicConsolidationConfig& cfg,
    IMemoryRetriever* retriever) {
  EpisodicConsolidationResult out;
  out.conversation_id = conversation_id;
  if (!is_valid_conversation_id(conversation_id)) {
    out.result = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                       "Invalid conversation_id");
    out.reason = out.result.error;
    return out;
  }

  // Build live message ID set via bounded batch reads.
  std::unordered_set<std::string> live_ids;
  std::size_t offset = 0;
  std::size_t total = 0;
  const std::size_t bsz = std::max<std::size_t>(
      1, std::min<std::size_t>(cfg.batch_size, kMaxConsolidationBatchSize));
  for (;;) {
    std::vector<EpisodicMessageRecord> batch;
    const MemoryResult rr = store_.list_episodic_messages_range(
        conversation_id, offset, bsz, cfg.include_archived, batch, &total);
    if (!rr.ok) {
      out.result = rr;
      out.reason = rr.error;
      return out;
    }
    if (batch.empty()) break;
    for (const auto& m : batch) live_ids.insert(m.message.id);
    offset += batch.size();
    if (offset >= total) break;
  }

  std::vector<EpisodicSummary> existing;
  const MemoryResult ls = store_.list_episodic_summaries(existing);
  if (!ls.ok) {
    out.result = ls;
    out.reason = ls.error;
    return out;
  }

  std::uint32_t missing_refs = 0;
  for (const auto& s : existing) {
    if (s.conversation_id != conversation_id) continue;
    for (const auto& sid : s.source_message_ids) {
      if (live_ids.count(sid) == 0) {
        ++missing_refs;
        break;
      }
    }
  }

  if (missing_refs == 0) {
    out.idempotent_noop = true;
    out.reason = "All episodic summary source references are valid";
    return out;
  }

  EpisodicConsolidationConfig rebuild_cfg = cfg;
  rebuild_cfg.force_rebuild = true;
  out = consolidate_conversation(conversation_id, rebuild_cfg);
  out.recovered_interrupted = true;
  if (missing_refs > out.summaries_invalidated) {
    out.summaries_invalidated = missing_refs;
  }
  if (retriever != nullptr) {
    retriever->release_cache(PressureLevel::Normal, "episodic_sources_reconciled");
  }
  return out;
}

}  // namespace orbit
