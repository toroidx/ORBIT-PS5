#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "core/game_notes.hpp"
#include "core/memory_store.hpp"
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
  std::size_t knowledge_refs_included = 0;
  bool knowledge_skipped = false;
  std::string knowledge_reason;
};

// Orchestrates ORBIT state transitions, sliding context window, persistent memory,
// /remember command handling, active game notes, and provider-independent inference.
class ConversationManager {
 public:
  ConversationManager(IMemoryStore& memory_store,
                      GameNotesManager& game_notes,
                      std::string conversation_id = "default");

  bool load(std::string& error_out);

  void set_personality(const PersonalityConfig& config) { personality_ = config; }
  const PersonalityConfig& personality() const { return personality_; }

  void set_max_context_messages(std::size_t max_msgs) { max_context_messages_ = max_msgs; }
  void set_max_context_chars(std::size_t max_chars) { max_context_chars_ = max_chars; }

  CoreState core_state() const { return core_state_; }
  void set_core_state(CoreState state) { core_state_ = state; }

  const std::vector<ChatMessage>& history() const { return history_; }
  const std::vector<MemoryEntry>& memories() const { return memories_; }

  bool add_memory(const std::string& text,
                  const std::string& category,
                  bool pinned,
                  std::string& error_out);
  bool delete_memory(const std::string& id, std::string& error_out);

  // Builds the bounded context slice sent to any inference provider.
  std::vector<ChatMessage> build_context_window() const;

  // Sends a user turn using the active provider; optionally falls back to offline_fallback
  // with explicit fallback labeling so failures are never silently masked.
  // Optional knowledge_ctx is appended strictly to the outbound trailing user turn
  // and is NEVER stored in history_ or injected into build_system_prompt().
  SendTurnResult send_user_message(const std::string& user_text,
                                   IInferenceProvider& primary_provider,
                                   IInferenceProvider* offline_fallback,
                                   bool auto_fallback_offline,
                                   std::function<void(const std::string&)> on_delta = nullptr,
                                   const KnowledgeContextResult* knowledge_ctx = nullptr);

  static std::int64_t now_ms();

 private:
  IMemoryStore& memory_store_;
  GameNotesManager& game_notes_;
  std::string conversation_id_;
  PersonalityConfig personality_;
  CoreState core_state_ = CoreState::Idle;
  std::vector<ChatMessage> history_;
  std::vector<MemoryEntry> memories_;
  std::size_t max_context_messages_ = 20;
  std::size_t max_context_chars_ = 12000;
  std::size_t id_counter_ = 0;

  std::string next_id(const char* prefix);
};

}  // namespace orbit
