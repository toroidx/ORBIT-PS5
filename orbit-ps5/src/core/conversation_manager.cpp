#include "core/conversation_manager.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>

#include "core/knowledge_context.hpp"
#include "providers/inference_provider.hpp"

namespace orbit {

namespace {

std::string trim_ascii(const std::string& s) {
  std::size_t start = 0;
  while (start < s.size() && (s[start] == ' ' || s[start] == '\t' ||
                              s[start] == '\r' || s[start] == '\n')) {
    ++start;
  }
  std::size_t end = s.size();
  while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' ||
                         s[end - 1] == '\r' || s[end - 1] == '\n')) {
    --end;
  }
  return s.substr(start, end - start);
}

std::vector<std::string> split_ws_tokens(const std::string& s) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
      ++i;
    }
    if (i >= s.size()) break;
    std::size_t j = i;
    while (j < s.size() && s[j] != ' ' && s[j] != '\t' && s[j] != '\r' && s[j] != '\n') {
      ++j;
    }
    out.push_back(s.substr(i, j - i));
    i = j;
  }
  return out;
}

bool take_leading_token(std::string& rest, std::string& tok_out) {
  rest = trim_ascii(rest);
  if (rest.empty()) {
    tok_out.clear();
    return false;
  }
  std::size_t sp = 0;
  while (sp < rest.size() && rest[sp] != ' ' && rest[sp] != '\t' &&
         rest[sp] != '\r' && rest[sp] != '\n') {
    ++sp;
  }
  tok_out = rest.substr(0, sp);
  rest = trim_ascii(rest.substr(sp));
  return true;
}

}  // namespace

ConversationManager::ConversationManager(IPersistentMemoryStore& v2_store,
                                         GameNotesManager& game_notes,
                                         std::string conversation_id,
                                         MemoryContextBuilder* memory_ctx_builder)
    : memory_store_(nullptr),
      v2_store_(&v2_store),
      memory_ctx_builder_(memory_ctx_builder),
      game_notes_(game_notes),
      conversation_id_(std::move(conversation_id)) {}

ConversationManager::ConversationManager(IMemoryStore& memory_store,
                                         GameNotesManager& game_notes,
                                         std::string conversation_id)
    : memory_store_(&memory_store),
      v2_store_(nullptr),
      memory_ctx_builder_(nullptr),
      game_notes_(game_notes),
      conversation_id_(std::move(conversation_id)) {}

std::int64_t ConversationManager::now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string ConversationManager::next_id(const char* prefix) {
  std::ostringstream oss;
  oss << prefix << "-" << now_ms() << "-" << (++id_counter_);
  return oss.str();
}

const char* ConversationManager::memory_backend_name() const {
  if (v2_store_ != nullptr) {
    return v2_store_->is_memory_only_mode() ? "persistent-v2-memory-only" : "persistent-v2";
  }
  if (memory_store_ != nullptr) {
    return memory_store_->backend_name();
  }
  return "none";
}

MemoryEntry ConversationManager::to_memory_entry(const MemoryRecord& rec) {
  MemoryEntry entry;
  entry.id = rec.id;
  entry.category = rec.category;
  entry.text = rec.text;
  entry.created_at_ms = rec.created_at_ms;
  entry.pinned = rec.pinned;
  return entry;
}

MemoryResult ConversationManager::refresh_v2_memory_projection() {
  if (v2_store_ == nullptr) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "V2 store not attached");
  }
  std::vector<MemoryEntry> projected;
  std::vector<MemoryRecord> general_recs;
  MemoryResult gres = v2_store_->list_records(MemoryScope::General, {}, general_recs);
  if (!gres.ok) {
    last_storage_result_ = gres;
    return gres;
  }
  projected.reserve(general_recs.size());
  for (const auto& r : general_recs) {
    projected.push_back(to_memory_entry(r));
  }

  // Strict game isolation: only load Game records for an exact valid active_game_id_.
  if (!active_game_id_.empty() && is_valid_game_id(active_game_id_)) {
    std::vector<MemoryRecord> game_recs;
    MemoryResult gr = v2_store_->list_records(MemoryScope::Game, active_game_id_, game_recs);
    if (!gr.ok) {
      last_storage_result_ = gr;
      return gr;
    }
    projected.reserve(projected.size() + game_recs.size());
    for (const auto& r : game_recs) {
      projected.push_back(to_memory_entry(r));
    }
  }

  memories_ = std::move(projected);
  last_storage_result_ = MemoryResult::success();
  return MemoryResult::success();
}

void ConversationManager::set_active_game_id(const std::string& canonical_game_id) {
  if (!canonical_game_id.empty() && !is_valid_game_id(canonical_game_id)) {
    active_game_id_.clear();
  } else {
    active_game_id_ = canonical_game_id;
  }
  if (v2_store_ != nullptr) {
    (void)refresh_v2_memory_projection();
  }
}

MemoryResult ConversationManager::persist_message(const ChatMessage& msg, std::string& error_out) {
  if (v2_store_ != nullptr) {
    EpisodicMessageRecord rec;
    rec.conversation_id = conversation_id_;
    if (!active_game_id_.empty() && is_valid_game_id(active_game_id_)) {
      rec.game_id = active_game_id_;
    }
    rec.message = msg;
    rec.source = MemorySource::UserExplicit;
    rec.provenance = "conversation:" + conversation_id_;
    MemoryResult res = v2_store_->append_episodic_message(rec);
    last_storage_result_ = res;
    if (!res.ok) {
      error_out = res.error;
    }
    return res;
  }
  if (memory_store_ != nullptr) {
    if (!memory_store_->append_message(conversation_id_, msg, error_out)) {
      last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::IoError, error_out);
      return last_storage_result_;
    }
    last_storage_result_ = MemoryResult::success();
    return last_storage_result_;
  }
  error_out = "No memory store configured";
  last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::NotInitialized, error_out);
  return last_storage_result_;
}

bool ConversationManager::load(std::string& error_out) {
  error_out.clear();
  if (v2_store_ != nullptr) {
    MemoryResult mres = refresh_v2_memory_projection();
    if (!mres.ok) {
      error_out = mres.error;
      return false;
    }
    std::vector<EpisodicMessageRecord> msgs;
    MemoryResult hres = v2_store_->list_episodic_messages(conversation_id_, msgs);
    if (!hres.ok) {
      last_storage_result_ = hres;
      error_out = hres.error;
      return false;
    }
    history_.clear();
    history_.reserve(msgs.size());
    for (const auto& m : msgs) {
      history_.push_back(m.message);
    }
    last_storage_result_ = MemoryResult::success();
    return true;
  }
  if (memory_store_ == nullptr) {
    error_out = "No memory store configured";
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::NotInitialized, error_out);
    return false;
  }
  memories_ = memory_store_->list_memories(error_out);
  if (!error_out.empty()) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::IoError, error_out);
    return false;
  }
  history_ = memory_store_->load_conversation(conversation_id_, error_out);
  if (!error_out.empty()) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::IoError, error_out);
    return false;
  }
  last_storage_result_ = MemoryResult::success();
  return true;
}

MemoryResult ConversationManager::add_memory_v2(const std::string& text,
                                                const std::string& category,
                                                bool pinned,
                                                MemoryScope scope,
                                                const std::string& canonical_game_id,
                                                MemorySource source,
                                                std::string* created_id_out) {
  if (v2_store_ == nullptr) {
    last_storage_result_ = MemoryResult::failure(
        MemoryStoreStatus::NotInitialized, "V2 memory store is not authoritative on this instance");
    return last_storage_result_;
  }
  if (text.empty()) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                                 "Memory text cannot be empty");
    return last_storage_result_;
  }
  if (scope == MemoryScope::Episodic) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                                 "Cannot save episodic records via add_memory_v2");
    return last_storage_result_;
  }

  MemoryRecord rec;
  rec.id = next_id("mem");
  rec.scope = scope;
  if (scope == MemoryScope::Game) {
    if (canonical_game_id.empty() || !is_valid_game_id(canonical_game_id)) {
      last_storage_result_ = MemoryResult::failure(
          MemoryStoreStatus::InvalidGameId,
          "Game-scoped memory requires a valid canonical active_game_id");
      return last_storage_result_;
    }
    rec.game_id = canonical_game_id;
  } else {
    rec.game_id.clear();
  }
  rec.conversation_id = conversation_id_;
  rec.category = is_valid_memory_category(category) ? category
                 : (scope == MemoryScope::Game ? "game" : "general");
  rec.text = text;
  const std::int64_t ts = now_ms();
  rec.created_at_ms = ts;
  rec.updated_at_ms = ts;
  rec.last_accessed_ms = ts;
  rec.importance = default_importance_for_source(source);
  rec.pinned = pinned;
  rec.source = source;
  rec.provenance = (source == MemorySource::SlashRemember) ? "slash_remember" : "user_explicit";

  MemoryResult res = v2_store_->upsert_record(rec);
  last_storage_result_ = res;
  if (!res.ok) {
    // Surface failure directly; NEVER silently fall back to legacy storage.
    return res;
  }
  if (created_id_out != nullptr) {
    *created_id_out = rec.id;
  }
  // Keep UI projection synchronized with the authoritative V2 store.
  if (scope == MemoryScope::General || rec.game_id == active_game_id_) {
    memories_.push_back(to_memory_entry(rec));
  }
  return res;
}

MemoryResult ConversationManager::delete_memory_v2(const std::string& id,
                                                   const std::string& game_id_hint) {
  if (v2_store_ == nullptr) {
    last_storage_result_ = MemoryResult::failure(
        MemoryStoreStatus::NotInitialized, "V2 memory store is not authoritative on this instance");
    return last_storage_result_;
  }
  if (id.empty()) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                                 "Memory ID cannot be empty");
    return last_storage_result_;
  }

  MemoryResult res = v2_store_->remove_record(MemoryScope::General, {}, id);
  if (!res.ok && res.status == MemoryStoreStatus::NotFound) {
    if (!game_id_hint.empty() && is_valid_game_id(game_id_hint)) {
      res = v2_store_->remove_record(MemoryScope::Game, game_id_hint, id);
    }
  }
  if (!res.ok && res.status == MemoryStoreStatus::NotFound) {
    std::vector<std::string> game_ids;
    const MemoryResult lres = v2_store_->list_game_ids(game_ids);
    if (!lres.ok) {
      last_storage_result_ = lres;
      return lres;
    }
    for (const auto& gid : game_ids) {
      if (gid == game_id_hint) continue;
      const MemoryResult rm = v2_store_->remove_record(MemoryScope::Game, gid, id);
      if (rm.ok) {
        res = rm;
        break;
      }
      if (rm.status != MemoryStoreStatus::NotFound) {
        last_storage_result_ = rm;
        return rm;
      }
    }
  }

  last_storage_result_ = res;
  if (res.ok) {
    memories_.erase(std::remove_if(memories_.begin(), memories_.end(),
                                   [&](const MemoryEntry& m) { return m.id == id; }),
                    memories_.end());
  }
  return res;
}

MemoryResult ConversationManager::delete_memory_v2_scoped(MemoryScope scope,
                                                           const std::string& canonical_game_id,
                                                           const std::string& id) {
  if (v2_store_ == nullptr) {
    last_storage_result_ = MemoryResult::failure(
        MemoryStoreStatus::NotInitialized, "V2 memory store is not authoritative on this instance");
    return last_storage_result_;
  }
  if (id.empty()) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                                 "Memory ID cannot be empty");
    return last_storage_result_;
  }
  if (scope == MemoryScope::Episodic) {
    last_storage_result_ = MemoryResult::failure(
        MemoryStoreStatus::InvalidArgument,
        "Cannot delete episodic records via delete_memory_v2_scoped");
    return last_storage_result_;
  }
  if (scope == MemoryScope::Game &&
      (canonical_game_id.empty() || !is_valid_game_id(canonical_game_id))) {
    last_storage_result_ = MemoryResult::failure(
        MemoryStoreStatus::InvalidGameId,
        "Game-scoped deletion requires a valid canonical active_game_id");
    return last_storage_result_;
  }
  const std::string gid = (scope == MemoryScope::Game) ? canonical_game_id : std::string();
  const MemoryResult res = v2_store_->remove_record(scope, gid, id);
  last_storage_result_ = res;
  if (res.ok) {
    if (scope == MemoryScope::General || gid == active_game_id_) {
      memories_.erase(std::remove_if(memories_.begin(), memories_.end(),
                                     [&](const MemoryEntry& m) { return m.id == id; }),
                      memories_.end());
    }
  }
  return res;
}

bool ConversationManager::add_memory(const std::string& text,
                                     const std::string& category,
                                     bool pinned,
                                     std::string& error_out) {
  error_out.clear();
  if (v2_store_ != nullptr) {
    const bool wants_game = (category == "game");
    if (wants_game && (active_game_id_.empty() || !is_valid_game_id(active_game_id_))) {
      last_storage_result_ = MemoryResult::failure(
          MemoryStoreStatus::InvalidGameId,
          "Cannot save game-scoped memory: no active game selected");
      error_out = last_storage_result_.error;
      return false;
    }
    const MemoryScope scope = wants_game ? MemoryScope::Game : MemoryScope::General;
    const MemoryResult res = add_memory_v2(text, category, pinned, scope,
                                           wants_game ? active_game_id_ : std::string(),
                                           MemorySource::UserExplicit, nullptr);
    if (!res.ok) {
      error_out = res.error;
      return false;
    }
    return true;
  }

  if (memory_store_ == nullptr) {
    error_out = "No memory store configured";
    return false;
  }
  if (text.empty()) {
    error_out = "Memory text cannot be empty";
    return false;
  }
  MemoryEntry entry;
  entry.id = next_id("mem");
  entry.category = category.empty() ? "general" : category;
  entry.text = text;
  entry.created_at_ms = now_ms();
  entry.pinned = pinned;

  if (!memory_store_->upsert_memory(entry, error_out)) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::IoError, error_out);
    return false;
  }
  memories_.push_back(std::move(entry));
  last_storage_result_ = MemoryResult::success();
  return true;
}

bool ConversationManager::delete_memory(const std::string& id, std::string& error_out) {
  error_out.clear();
  if (v2_store_ != nullptr) {
    const MemoryResult res = delete_memory_v2(id, active_game_id_);
    if (!res.ok) {
      error_out = res.error;
      return false;
    }
    return true;
  }

  if (memory_store_ == nullptr) {
    error_out = "No memory store configured";
    return false;
  }
  if (!memory_store_->remove_memory(id, error_out)) {
    last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::IoError, error_out);
    return false;
  }
  memories_.erase(std::remove_if(memories_.begin(), memories_.end(),
                                 [&](const MemoryEntry& m) { return m.id == id; }),
                  memories_.end());
  last_storage_result_ = MemoryResult::success();
  return true;
}

std::vector<ChatMessage> ConversationManager::build_context_window() const {
  std::vector<ChatMessage> selected;
  std::size_t total_chars = 0;

  for (auto it = history_.rbegin(); it != history_.rend(); ++it) {
    if (selected.size() >= max_context_messages_) break;
    const std::size_t msg_len = it->content.size();
    if (!selected.empty() && total_chars + msg_len > max_context_chars_) break;
    selected.push_back(*it);
    total_chars += msg_len;
  }

  std::reverse(selected.begin(), selected.end());
  return selected;
}

SendTurnResult ConversationManager::send_user_message(
    const std::string& user_text,
    IInferenceProvider& primary_provider,
    IInferenceProvider* offline_fallback,
    bool auto_fallback_offline,
    std::function<void(const std::string&)> on_delta,
    const KnowledgeContextResult* knowledge_ctx,
    const MemoryContextResult* memory_ctx) {
  SendTurnResult result;

  if (user_text.empty()) {
    result.error = "User message is empty";
    return result;
  }

  auto record_storage_issue = [&](const MemoryResult& r) {
    if (!r.ok) {
      result.storage_warning = true;
      result.storage_status = r.status;
      result.storage_error = r.error;
    }
  };

  auto emit_local_command_reply = [&](const std::string& reply_text) {
    std::string store_err;
    ChatMessage user_msg;
    user_msg.id = next_id("u");
    user_msg.role = MessageRole::User;
    user_msg.content = user_text;
    user_msg.timestamp_ms = now_ms();
    history_.push_back(user_msg);
    record_storage_issue(persist_message(user_msg, store_err));

    ChatMessage reply;
    reply.id = next_id("a");
    reply.role = MessageRole::Assistant;
    reply.content = reply_text;
    reply.timestamp_ms = now_ms();
    reply.provider_id = "local-memory";
    reply.model_id = memory_backend_name();
    history_.push_back(reply);
    record_storage_issue(persist_message(reply, store_err));

    result.ok = true;
    result.assistant_message = reply;
    result.provider_status.state = EndpointState::Connected;
    result.provider_status.message = "Handled locally";
  };

  const std::string trimmed_cmd = trim_ascii(user_text);

  // Built-in explicit memory command: "/remember [general:|game:|--general|--game|scope=...] [--pin] <fact>"
  if (trimmed_cmd == "/remember" || trimmed_cmd.compare(0, 10, "/remember ") == 0) {
    std::string rest = (trimmed_cmd.size() > 10) ? trim_ascii(trimmed_cmd.substr(10)) : std::string();
    bool explicit_scope = false;
    MemoryScope req_scope = MemoryScope::General;
    bool pinned = false;

    while (!rest.empty()) {
      std::string peek_rest = rest;
      std::string tok;
      if (!take_leading_token(peek_rest, tok)) break;
      if (tok == "--pin") {
        pinned = true;
        rest = peek_rest;
      } else if (tok == "--general" || tok == "general:" || tok == "scope=general") {
        if (explicit_scope) {
          result.storage_status = MemoryStoreStatus::InvalidArgument;
          result.error = "Duplicate scope specifier in /remember; use one of general or game";
          return result;
        }
        explicit_scope = true;
        req_scope = MemoryScope::General;
        rest = peek_rest;
      } else if (tok == "--game" || tok == "game:" || tok == "scope=game") {
        if (explicit_scope) {
          result.storage_status = MemoryStoreStatus::InvalidArgument;
          result.error = "Duplicate scope specifier in /remember; use one of general or game";
          return result;
        }
        explicit_scope = true;
        req_scope = MemoryScope::Game;
        rest = peek_rest;
      } else if (tok.compare(0, 6, "scope=") == 0 || tok.compare(0, 2, "--") == 0) {
        result.storage_status = MemoryStoreStatus::InvalidArgument;
        result.error = "Invalid /remember option or scope \"" + tok +
                       "\". Usage: /remember [general:|game:|--general|--game] [--pin] <fact>";
        return result;
      } else {
        break;
      }
    }

    const std::string fact = trim_ascii(rest);
    if (fact.empty()) {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      result.error = "Usage: /remember [general:|game:|--general|--game] [--pin] <fact>";
      return result;
    }

    std::string store_err;
    if (v2_store_ != nullptr) {
      // Strictly use canonical active_game_id_; never guess from game_notes_.
      const bool has_game = !active_game_id_.empty() && is_valid_game_id(active_game_id_);
      MemoryScope scope = MemoryScope::General;
      if (explicit_scope) {
        scope = req_scope;
        if (scope == MemoryScope::Game && !has_game) {
          result.storage_status = MemoryStoreStatus::InvalidGameId;
          result.error = "Cannot save game-scoped memory: no active game selected";
          last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidGameId, result.error);
          return result;
        }
      } else {
        scope = has_game ? MemoryScope::Game : MemoryScope::General;
      }
      const std::string target_game = (scope == MemoryScope::Game) ? active_game_id_ : std::string();
      const std::string cat = (scope == MemoryScope::Game) ? "game" : "general";

      // Check for exact/near duplicates before saving (NEVER silently merges).
      std::string dup_note;
      if (memory_ctx_builder_ != nullptr && memory_ctx_builder_->retriever() != nullptr) {
        MemoryRecord cand;
        cand.scope = scope;
        cand.game_id = target_game;
        cand.text = fact;
        cand.category = cat;
        cand.pinned = pinned;
        const MemoryDuplicateCheckResult dchk =
            memory_ctx_builder_->retriever()->check_duplicate(cand);
        if (dchk.is_exact()) {
          dup_note = "\nNote: identical memory already exists (id=" + dchk.existing_id + ").";
        } else if (dchk.is_near_duplicate()) {
          dup_note = "\nNote: similar memory exists (id=" + dchk.existing_id +
                     "); existing record was NOT merged.";
        }
      }

      std::string created_id;
      const MemoryResult mres = add_memory_v2(
          fact, cat, pinned, scope, target_game, MemorySource::SlashRemember, &created_id);
      if (!mres.ok) {
        result.storage_warning = true;
        result.storage_status = mres.status;
        result.storage_error = mres.error;
        result.error = mres.error;
        return result;
      }

      std::ostringstream conf;
      conf << "Stored in persistent memory [id=" << created_id
           << ", scope=" << to_string(scope);
      if (!target_game.empty()) {
        conf << ", game=" << target_game;
      }
      if (pinned) {
        conf << ", pinned";
      }
      conf << "]: \"" << fact << "\"" << dup_note;
      emit_local_command_reply(conf.str());
      return result;
    } else {
      if (explicit_scope && req_scope == MemoryScope::Game && game_notes_.active_game() == nullptr) {
        result.storage_status = MemoryStoreStatus::InvalidGameId;
        result.error = "Cannot save game-scoped memory: no active game selected";
        return result;
      }
      const std::string cat = explicit_scope
                                  ? (req_scope == MemoryScope::Game ? "game" : "general")
                                  : (game_notes_.active_game() ? "game" : "general");
      if (!add_memory(fact, cat, pinned, store_err)) {
        result.error = store_err;
        return result;
      }
      emit_local_command_reply("Stored in persistent memory: \"" + fact + "\"");
      return result;
    }
  }

  // Built-in explicit memory listing command: "/memories [list|general|game|pinned]"
  if (trimmed_cmd == "/memories" || trimmed_cmd.compare(0, 10, "/memories ") == 0) {
    if (v2_store_ == nullptr) {
      result.storage_status = MemoryStoreStatus::NotInitialized;
      result.error = "V2 persistent memory is not active on this instance";
      return result;
    }
    const std::string arg = (trimmed_cmd.size() > 10) ? trim_ascii(trimmed_cmd.substr(10)) : std::string();
    const bool has_game = !active_game_id_.empty() && is_valid_game_id(active_game_id_);

    bool want_general = false;
    bool want_game = false;
    bool pinned_only = false;
    if (arg.empty() || arg == "list") {
      want_general = true;
      want_game = has_game;
    } else if (arg == "general") {
      want_general = true;
    } else if (arg == "game") {
      if (!has_game) {
        result.storage_status = MemoryStoreStatus::InvalidGameId;
        result.error = "Cannot list game memories: no active game selected";
        last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidGameId, result.error);
        return result;
      }
      want_game = true;
    } else if (arg == "pinned") {
      want_general = true;
      want_game = has_game;
      pinned_only = true;
    } else {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      result.error = "Usage: /memories [list|general|game|pinned]";
      return result;
    }

    std::vector<MemoryRecord> listed;
    if (want_general) {
      std::vector<MemoryRecord> g;
      const MemoryResult gr = v2_store_->list_records(MemoryScope::General, {}, g);
      if (!gr.ok) {
        last_storage_result_ = gr;
        result.storage_warning = true;
        result.storage_status = gr.status;
        result.storage_error = gr.error;
        result.error = gr.error;
        return result;
      }
      for (auto& r : g) {
        if (!pinned_only || r.pinned) listed.push_back(std::move(r));
      }
    }
    if (want_game) {
      std::vector<MemoryRecord> gm;
      const MemoryResult gr = v2_store_->list_records(MemoryScope::Game, active_game_id_, gm);
      if (!gr.ok) {
        last_storage_result_ = gr;
        result.storage_warning = true;
        result.storage_status = gr.status;
        result.storage_error = gr.error;
        result.error = gr.error;
        return result;
      }
      for (auto& r : gm) {
        if (!pinned_only || r.pinned) listed.push_back(std::move(r));
      }
    }

    if (listed.empty()) {
      emit_local_command_reply("No saved persistent memories match this scope.");
      return result;
    }
    std::ostringstream oss;
    oss << "Saved persistent memories (" << listed.size() << "):";
    for (const auto& r : listed) {
      oss << "\n- [id=" << r.id << " | scope=" << to_string(r.scope);
      if (!r.game_id.empty()) oss << " | game=" << r.game_id;
      if (r.pinned) oss << " | pinned";
      oss << "] " << r.text;
    }
    emit_local_command_reply(oss.str());
    return result;
  }

  // Built-in explicit memory deletion command: "/forget [general|game] <memory-id> [--force]"
  if (trimmed_cmd == "/forget" || trimmed_cmd.compare(0, 8, "/forget ") == 0) {
    if (v2_store_ == nullptr) {
      result.storage_status = MemoryStoreStatus::NotInitialized;
      result.error = "V2 persistent memory is not active on this instance";
      return result;
    }
    const std::string arg = (trimmed_cmd.size() > 8) ? trim_ascii(trimmed_cmd.substr(8)) : std::string();
    const std::vector<std::string> raw_toks = split_ws_tokens(arg);
    bool force = false;
    std::vector<std::string> toks;
    toks.reserve(raw_toks.size());
    for (const auto& t : raw_toks) {
      if (t == "--force") {
        force = true;
      } else {
        toks.push_back(t);
      }
    }
    if (toks.empty()) {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      result.error = "Usage: /forget [general|game] <memory-id> [--force]";
      return result;
    }
    if (toks.size() == 1 && (toks[0] == "all" || toks[0] == "*" || toks[0] == "general" ||
                             toks[0] == "game" || toks[0] == "episodic")) {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      result.error = "Refusing to delete an entire category; specify a single memory ID.";
      return result;
    }
    if (toks.size() > 2) {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      result.error = "Usage: /forget [general|game] <memory-id> [--force]";
      return result;
    }

    const bool has_game = !active_game_id_.empty() && is_valid_game_id(active_game_id_);
    MemoryScope target_scope = MemoryScope::General;
    std::string target_game;
    std::string target_id;
    MemoryRecord target_record;
    bool have_target_record = false;

    if (toks.size() == 2) {
      if (toks[0] == "general") {
        target_scope = MemoryScope::General;
        target_id = toks[1];
      } else if (toks[0] == "game") {
        if (!has_game) {
          result.storage_status = MemoryStoreStatus::InvalidGameId;
          result.error = "Cannot forget game-scoped memory: no active game selected";
          last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidGameId, result.error);
          return result;
        }
        target_scope = MemoryScope::Game;
        target_game = active_game_id_;
        target_id = toks[1];
      } else {
        result.storage_status = MemoryStoreStatus::InvalidArgument;
        result.error =
            "Invalid scope \"" + toks[0] + "\". Usage: /forget [general|game] <memory-id> [--force]";
        return result;
      }
      if (target_id == "all" || target_id == "*") {
        result.storage_status = MemoryStoreStatus::InvalidArgument;
        result.error = "Refusing to delete an entire category; specify a single memory ID.";
        return result;
      }
      const MemoryResult lr = v2_store_->get_record(target_scope, target_game, target_id, target_record);
      if (!lr.ok) {
        last_storage_result_ = lr;
        result.storage_warning = (lr.status != MemoryStoreStatus::NotFound);
        result.storage_status = lr.status;
        result.storage_error = lr.error;
        result.error = (lr.status == MemoryStoreStatus::NotFound)
                           ? ("Memory not found: " + target_id)
                           : lr.error;
        return result;
      }
      have_target_record = true;
    } else {
      // Unscoped "/forget <id>": check General and current active_game_id_ ONLY.
      // Never delete ambiguously across scopes or silently touch an inactive game.
      target_id = toks[0];
      MemoryRecord gen_rec;
      const MemoryResult gr = v2_store_->get_record(MemoryScope::General, {}, target_id, gen_rec);
      const bool in_general = gr.ok;
      if (!gr.ok && gr.status != MemoryStoreStatus::NotFound) {
        last_storage_result_ = gr;
        result.storage_warning = true;
        result.storage_status = gr.status;
        result.storage_error = gr.error;
        result.error = gr.error;
        return result;
      }

      bool in_active_game = false;
      MemoryRecord game_rec;
      if (has_game) {
        const MemoryResult gmr =
            v2_store_->get_record(MemoryScope::Game, active_game_id_, target_id, game_rec);
        in_active_game = gmr.ok;
        if (!gmr.ok && gmr.status != MemoryStoreStatus::NotFound) {
          last_storage_result_ = gmr;
          result.storage_warning = true;
          result.storage_status = gmr.status;
          result.storage_error = gmr.error;
          result.error = gmr.error;
          return result;
        }
      }

      if (in_general && in_active_game) {
        result.storage_status = MemoryStoreStatus::InvalidArgument;
        result.error = "Ambiguous memory ID \"" + target_id +
                       "\" exists in both general and game (" + active_game_id_ +
                       "). Specify /forget general " + target_id +
                       " or /forget game " + target_id + ".";
        return result;
      }
      if (in_general) {
        target_scope = MemoryScope::General;
        target_record = std::move(gen_rec);
        have_target_record = true;
      } else if (in_active_game) {
        target_scope = MemoryScope::Game;
        target_game = active_game_id_;
        target_record = std::move(game_rec);
        have_target_record = true;
      } else {
        result.storage_status = MemoryStoreStatus::NotFound;
        result.error = "Memory not found: " + target_id;
        last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::NotFound, result.error);
        return result;
      }
    }

    if (have_target_record && target_record.pinned && !force) {
      result.storage_status = MemoryStoreStatus::InvalidArgument;
      std::ostringstream pmsg;
      pmsg << "Refusing to delete pinned memory \"" << target_id
           << "\" (scope=" << to_string(target_scope);
      if (!target_game.empty()) pmsg << ", game=" << target_game;
      pmsg << "). Pass --force to delete explicitly: /forget " << to_string(target_scope)
           << " " << target_id << " --force";
      result.error = pmsg.str();
      last_storage_result_ = MemoryResult::failure(MemoryStoreStatus::InvalidArgument, result.error);
      return result;
    }

    const MemoryResult dres = delete_memory_v2_scoped(target_scope, target_game, target_id);
    if (!dres.ok) {
      result.storage_warning = (dres.status != MemoryStoreStatus::NotFound);
      result.storage_status = dres.status;
      result.storage_error = dres.error;
      result.error = dres.error;
      return result;
    }

    std::ostringstream conf;
    conf << "Forgot memory entry [id=" << target_id << ", scope=" << to_string(target_scope);
    if (!target_game.empty()) conf << ", game=" << target_game;
    if (have_target_record && target_record.pinned) conf << ", forced-unpin-delete";
    conf << "].";
    emit_local_command_reply(conf.str());
    return result;
  }

  ChatMessage user_msg;
  user_msg.id = next_id("u");
  user_msg.role = MessageRole::User;
  user_msg.content = user_text;
  user_msg.timestamp_ms = now_ms();
  history_.push_back(user_msg);

  std::string persist_err;
  record_storage_issue(persist_message(user_msg, persist_err));

  // Strictly static system prompt (preserves 0104-sys-cache-mtmd KV prefix cache).
  const std::string system_prompt =
      build_system_prompt(personality_, {}, nullptr, false, false);
  std::vector<ChatMessage> context = build_context_window();

  // In V2 mode, retrieve automatically via MemoryContextBuilder if caller did not supply one.
  // Exclude the just-appended user_msg.id so active episodic retrieval never echoes the current turn.
  MemoryContextResult owned_mem_ctx;
  const MemoryContextResult* effective_mem_ctx = memory_ctx;
  if (effective_mem_ctx == nullptr && v2_store_ != nullptr && memory_ctx_builder_ != nullptr) {
    MemoryContextConfig turn_mem_cfg = memory_ctx_cfg_;
    turn_mem_cfg.exclude_message_id = user_msg.id;
    owned_mem_ctx = memory_ctx_builder_->build_for_query(
        active_game_id_, conversation_id_, user_text, turn_mem_cfg);
    effective_mem_ctx = &owned_mem_ctx;
  }

  InferenceRequest req;
  req.system_prompt = system_prompt;
  // Never leak personal memories to OfflineFallbackProvider when retrieval was
  // explicitly skipped (e.g., Critical memory pressure or disabled).
  if (effective_mem_ctx == nullptr || !effective_mem_ctx->skipped) {
    req.memories = memories_;
  }
  req.active_game = game_notes_.active_game();
  req.on_delta = on_delta;

  std::string memory_block;
  if (effective_mem_ctx != nullptr) {
    result.memory_skipped = effective_mem_ctx->skipped;
    result.memory_reason = effective_mem_ctx->reason;
    if (effective_mem_ctx->has_context()) {
      result.memory_entries_included = effective_mem_ctx->entries_included;
      memory_block = effective_mem_ctx->formatted_block;
      req.memory_context_block = effective_mem_ctx->formatted_block;
      req.memory_references.reserve(effective_mem_ctx->items.size());
      for (const auto& item : effective_mem_ctx->items) {
        MemoryReferenceExcerpt ex;
        ex.id = item.id;
        ex.scope = to_string(item.scope);
        ex.game_id = item.game_id;
        ex.conversation_id = item.conversation_id;
        ex.category = item.category;
        ex.pinned = item.pinned;
        ex.text = item.text;
        req.memory_references.push_back(std::move(ex));
      }
    } else if (!effective_mem_ctx->reason.empty()) {
      req.memory_status_note = effective_mem_ctx->reason;
    }
  }

  std::string knowledge_block;
  if (knowledge_ctx != nullptr) {
    result.knowledge_skipped = knowledge_ctx->skipped;
    result.knowledge_reason = knowledge_ctx->reason;
    if (knowledge_ctx->has_context()) {
      result.knowledge_refs_included = knowledge_ctx->entries_included;
      knowledge_block = knowledge_ctx->formatted_block;
      req.knowledge_context_block = knowledge_ctx->formatted_block;
      req.knowledge_references.reserve(knowledge_ctx->sources.size());
      for (const auto& s : knowledge_ctx->sources) {
        KnowledgeReferenceExcerpt ex;
        ex.id = s.id;
        ex.title = s.title;
        ex.source = s.source;
        ex.category = to_string(s.category);
        ex.spoiler_level = to_string(s.spoiler_level);
        ex.excerpt = s.excerpt;
        req.knowledge_references.push_back(std::move(ex));
      }
    } else if (!knowledge_ctx->reason.empty()) {
      req.knowledge_status_note = knowledge_ctx->reason;
    }
  }

  // Append strictly to the outbound trailing user turn copy; history_ remains clean.
  if ((!memory_block.empty() || !knowledge_block.empty()) &&
      !context.empty() && context.back().role == MessageRole::User) {
    context.back().content =
        compose_user_turn_with_contexts(context.back().content, memory_block, knowledge_block);
  }

  req.messages = std::move(context);

  core_state_ = CoreState::Thinking;
  InferenceResponse resp = primary_provider.complete(req);
  result.provider_status = resp.status;

  if (!resp.ok && auto_fallback_offline && offline_fallback != nullptr) {
    InferenceResponse fb_resp = offline_fallback->complete(req);
    if (fb_resp.ok) {
      ChatMessage reply;
      reply.id = next_id("a");
      reply.role = MessageRole::Assistant;
      reply.content = fb_resp.text;
      reply.timestamp_ms = now_ms();
      reply.provider_id = fb_resp.provider_id;
      reply.model_id = fb_resp.model_id;
      reply.is_fallback = true;
      reply.fallback_reason = resp.error.empty() ? to_string(resp.status.state) : resp.error;
      history_.push_back(reply);
      record_storage_issue(persist_message(reply, persist_err));

      core_state_ = CoreState::Idle;
      result.ok = true;
      result.assistant_message = reply;
      return result;
    }
  }

  core_state_ = CoreState::Idle;

  if (!resp.ok) {
    result.ok = false;
    result.error = resp.error.empty() ? "Inference request failed" : resp.error;
    return result;
  }

  ChatMessage reply;
  reply.id = next_id("a");
  reply.role = MessageRole::Assistant;
  reply.content = resp.text;
  reply.timestamp_ms = now_ms();
  reply.provider_id = resp.provider_id;
  reply.model_id = resp.model_id;
  history_.push_back(reply);
  record_storage_issue(persist_message(reply, persist_err));

  result.ok = true;
  result.assistant_message = reply;
  return result;
}

}  // namespace orbit
