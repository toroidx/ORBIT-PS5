#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "core/game_notes.hpp"
#include "core/memory_context.hpp"
#include "core/memory_store.hpp"
#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/personality.hpp"
#include "core/types.hpp"

namespace orbit {

class IInferenceProvider;
struct KnowledgeContextResult;

struct SendTurnResult {
  bool ok = false;
  ChatMessage assistant_message;
  std::string error;
  EndpointStatus provider_status;
  std::size_t memory_entries_included = 0;
  bool memory_skipped = false;
  std::string memory_reason;
  std::size_t knowledge_refs_included = 0;
  bool knowledge_skipped = false;
  std::string knowledge_reason;
  // Phase 2.6D.1: structured non-fatal storage status (e.g., V2 transcript append failure).
  bool storage_warning = false;
  MemoryStoreStatus storage_status = MemoryStoreStatus::Ok;
  std::string storage_error;
};

// Orchestrates ORBIT state transitions, sliding context window, persistent memory,
// /remember command handling, active game notes, and provider-independent inference.
//
// Phase 2.6D.1: supports authoritative V2 persistent memory (IPersistentMemoryStore +
// MemoryContextBuilder). When constructed with a V2 store, ALL memory reads/writes,
// /remember commands, and episodic transcript persistence flow strictly through V2
// with zero silent fallback to legacy storage. The legacy IMemoryStore constructor
// remains solely for standalone CLI / legacy host compatibility.
class ConversationManager {
 public:
  // Authoritative Phase 2.6D.1 V2 constructor.
  ConversationManager(IPersistentMemoryStore& v2_store,
                      GameNotesManager& game_notes,
                      std::string conversation_id = "default",
                      MemoryContextBuilder* memory_ctx_builder = nullptr);

  // Legacy compatibility constructor (standalone CLI / legacy tests only).
  ConversationManager(IMemoryStore& memory_store,
                      GameNotesManager& game_notes,
                      std::string conversation_id = "default");

  bool load(std::string& error_out);

  bool is_v2_authoritative() const { return v2_store_ != nullptr; }
  const char* memory_backend_name() const;
  MemoryResult last_storage_result() const { return last_storage_result_; }
  const std::string& conversation_id() const { return conversation_id_; }

  // Canonical game scope controlled exclusively by OrbitApp::active_game_id_.
  // Changing it reloads the scoped UI projection in V2 mode without mixing games.
  void set_active_game_id(const std::string& canonical_game_id);
  const std::string& active_game_id() const { return active_game_id_; }

  void set_memory_context_builder(MemoryContextBuilder* builder) {
    memory_ctx_builder_ = builder;
  }
  void set_memory_context_config(const MemoryContextConfig& cfg) { memory_ctx_cfg_ = cfg; }
  const MemoryContextConfig& memory_context_config() const { return memory_ctx_cfg_; }

  void set_personality(const PersonalityConfig& config) { personality_ = config; }
  const PersonalityConfig& personality() const { return personality_; }

  void set_max_context_messages(std::size_t max_msgs) { max_context_messages_ = max_msgs; }
  void set_max_context_chars(std::size_t max_chars) { max_context_chars_ = max_chars; }

  CoreState core_state() const { return core_state_; }
  void set_core_state(CoreState state) { core_state_ = state; }

  const std::vector<ChatMessage>& history() const { return history_; }
  const std::vector<MemoryEntry>& memories() const { return memories_; }

  // Legacy-compatible wrapper; in V2 mode routes strictly to add_memory_v2().
  // When category == "game", a valid canonical active_game_id_ is REQUIRED
  // (never silently downgrades to General or guesses from game_notes_).
  bool add_memory(const std::string& text,
                  const std::string& category,
                  bool pinned,
                  std::string& error_out);
  bool delete_memory(const std::string& id, std::string& error_out);

  // Explicit structured V2 CRUD API (never falls back to legacy storage).
  MemoryResult add_memory_v2(const std::string& text,
                             const std::string& category,
                             bool pinned,
                             MemoryScope scope,
                             const std::string& canonical_game_id,
                             MemorySource source = MemorySource::UserExplicit,
                             std::string* created_id_out = nullptr);
  MemoryResult delete_memory_v2(const std::string& id, const std::string& game_id_hint = {});
  MemoryResult delete_memory_v2_scoped(MemoryScope scope,
                                       const std::string& canonical_game_id,
                                       const std::string& id);

  // Builds the bounded context slice sent to any inference provider.
  std::vector<ChatMessage> build_context_window() const;

  // Sends a user turn using the active provider; optionally falls back to offline_fallback
  // with explicit fallback labeling so failures are never silently masked.
  // Optional memory_ctx and knowledge_ctx are appended strictly to the outbound
  // trailing user turn copy and are NEVER stored in history_ or injected into
  // build_system_prompt().
  // In V2 mode, if memory_ctx is nullptr and memory_ctx_builder_ is configured,
  // personal memories are retrieved automatically through V2 using active_game_id_.
  SendTurnResult send_user_message(const std::string& user_text,
                                   IInferenceProvider& primary_provider,
                                   IInferenceProvider* offline_fallback,
                                   bool auto_fallback_offline,
                                   std::function<void(const std::string&)> on_delta = nullptr,
                                   const KnowledgeContextResult* knowledge_ctx = nullptr,
                                   const MemoryContextResult* memory_ctx = nullptr);

  static std::int64_t now_ms();

 private:
  IMemoryStore* memory_store_ = nullptr;
  IPersistentMemoryStore* v2_store_ = nullptr;
  MemoryContextBuilder* memory_ctx_builder_ = nullptr;
  MemoryContextConfig memory_ctx_cfg_;
  GameNotesManager& game_notes_;
  std::string conversation_id_;
  std::string active_game_id_;
  PersonalityConfig personality_;
  CoreState core_state_ = CoreState::Idle;
  std::vector<ChatMessage> history_;
  std::vector<MemoryEntry> memories_;
  MemoryResult last_storage_result_ = MemoryResult::success();
  std::size_t max_context_messages_ = 20;
  std::size_t max_context_chars_ = 12000;
  std::size_t id_counter_ = 0;

  std::string next_id(const char* prefix);
  MemoryResult refresh_v2_memory_projection();
  MemoryResult persist_message(const ChatMessage& msg, std::string& error_out);
  static MemoryEntry to_memory_entry(const MemoryRecord& rec);
};

}  // namespace orbit
