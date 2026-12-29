#include "core/conversation_manager.hpp"

#include <algorithm>
#include <chrono>
#include <sstream>

#include "core/knowledge_context.hpp"
#include "providers/inference_provider.hpp"

namespace orbit {

ConversationManager::ConversationManager(IMemoryStore& memory_store,
                                         GameNotesManager& game_notes,
                                         std::string conversation_id)
    : memory_store_(memory_store),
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

bool ConversationManager::load(std::string& error_out) {
  memories_ = memory_store_.list_memories(error_out);
  if (!error_out.empty()) return false;
  history_ = memory_store_.load_conversation(conversation_id_, error_out);
  return error_out.empty();
}

bool ConversationManager::add_memory(const std::string& text,
                                     const std::string& category,
                                     bool pinned,
                                     std::string& error_out) {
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

  if (!memory_store_.upsert_memory(entry, error_out)) {
    return false;
  }
  memories_.push_back(std::move(entry));
  return true;
}

bool ConversationManager::delete_memory(const std::string& id, std::string& error_out) {
  if (!memory_store_.remove_memory(id, error_out)) return false;
  memories_.erase(std::remove_if(memories_.begin(), memories_.end(),
                                 [&](const MemoryEntry& m) { return m.id == id; }),
                  memories_.end());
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
    const KnowledgeContextResult* knowledge_ctx) {
  SendTurnResult result;

  if (user_text.empty()) {
    result.error = "User message is empty";
    return result;
  }

  // Built-in local memory shortcut: "/remember <fact>"
  const std::string remember_prefix = "/remember ";
  if (user_text.compare(0, remember_prefix.size(), remember_prefix) == 0) {
    const std::string fact = user_text.substr(remember_prefix.size());
    std::string store_err;
    const std::string cat = game_notes_.active_game() ? "game" : "general";
    if (!add_memory(fact, cat, false, store_err)) {
      result.error = store_err;
      return result;
    }

    ChatMessage user_msg;
    user_msg.id = next_id("u");
    user_msg.role = MessageRole::User;
    user_msg.content = user_text;
    user_msg.timestamp_ms = now_ms();
    history_.push_back(user_msg);
    memory_store_.append_message(conversation_id_, user_msg, store_err);

    ChatMessage reply;
    reply.id = next_id("a");
    reply.role = MessageRole::Assistant;
    reply.content = "Stored in persistent memory: \"" + fact + "\"";
    reply.timestamp_ms = now_ms();
    reply.provider_id = "local-memory";
    reply.model_id = memory_store_.backend_name();
    history_.push_back(reply);
    memory_store_.append_message(conversation_id_, reply, store_err);

    result.ok = true;
    result.assistant_message = reply;
    result.provider_status.state = EndpointState::Connected;
    result.provider_status.message = "Stored locally";
    return result;
  }

  ChatMessage user_msg;
  user_msg.id = next_id("u");
  user_msg.role = MessageRole::User;
  user_msg.content = user_text;
  user_msg.timestamp_ms = now_ms();
  history_.push_back(user_msg);

  std::string persist_err;
  memory_store_.append_message(conversation_id_, user_msg, persist_err);

  const std::string system_prompt =
      build_system_prompt(personality_, memories_, game_notes_.active_game(), true, true);
  std::vector<ChatMessage> context = build_context_window();

  InferenceRequest req;
  req.system_prompt = system_prompt;
  req.memories = memories_;
  req.active_game = game_notes_.active_game();
  req.on_delta = on_delta;

  if (knowledge_ctx != nullptr) {
    result.knowledge_skipped = knowledge_ctx->skipped;
    result.knowledge_reason = knowledge_ctx->reason;
    if (knowledge_ctx->has_context()) {
      result.knowledge_refs_included = knowledge_ctx->entries_included;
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
      // Append strictly to the outbound trailing user turn copy; history_ remains clean.
      if (!context.empty() && context.back().role == MessageRole::User) {
        context.back().content =
            compose_user_turn_with_knowledge(context.back().content, knowledge_ctx->formatted_block);
      }
    } else if (!knowledge_ctx->reason.empty()) {
      req.knowledge_status_note = knowledge_ctx->reason;
    }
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
      memory_store_.append_message(conversation_id_, reply, persist_err);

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
  memory_store_.append_message(conversation_id_, reply, persist_err);

  result.ok = true;
  result.assistant_message = reply;
  return result;
}

}  // namespace orbit
