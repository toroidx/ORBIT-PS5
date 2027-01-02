#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

struct ImageAttachment {
  std::string mime_type;  // "image/jpeg" or "image/png"
  std::string label;
  std::shared_ptr<const std::vector<std::uint8_t>> encoded_bytes;
};

struct KnowledgeReferenceExcerpt {
  std::string id;
  std::string title;
  std::string source;
  std::string category;
  std::string spoiler_level;
  std::string excerpt;
};

struct MemoryReferenceExcerpt {
  std::string id;
  std::string scope;  // "general" | "game" | "episodic"
  std::string game_id;
  std::string conversation_id;
  std::string category;
  bool pinned = false;
  std::string text;
};

struct InferenceRequest {
  std::string system_prompt;
  std::vector<ChatMessage> messages;
  std::vector<MemoryEntry> memories;
  const GameProfile* active_game = nullptr;
  // Attached strictly to the trailing user turn to preserve system/history KV prefix caching.
  std::vector<ImageAttachment> images;
  // Optional bounded persistent memory context for the current turn only.
  // Never persisted inside ConversationManager history or injected into system_prompt.
  std::string memory_context_block;
  std::vector<MemoryReferenceExcerpt> memory_references;
  std::string memory_status_note;
  // Optional read-only bounded game knowledge reference context for the current turn only.
  // Never persisted inside ConversationManager history or injected into system_prompt.
  std::string knowledge_context_block;
  std::vector<KnowledgeReferenceExcerpt> knowledge_references;
  std::string knowledge_status_note;
  // Optional cooperative cancellation flag (used to preempt background visual jobs).
  std::shared_ptr<std::atomic<bool>> cancel_flag;
  std::function<void(const std::string& delta)> on_delta;
};

struct InferenceResponse {
  bool ok = false;
  std::string text;
  std::string provider_id;
  std::string model_id;
  std::string error;
  std::string error_code;
  std::string error_type;
  std::string finish_reason;
  TransportErrorKind transport_error = TransportErrorKind::None;
  std::uint64_t prompt_tokens = 0;
  std::uint64_t completion_tokens = 0;
  std::uint64_t total_tokens = 0;
  bool usage_reported = false;
  bool stream_completed = false;
  bool partial = false;
  EndpointStatus status;
};

// Provider-independent model interface.
// Implemented by OpenAiHttpProvider (PocketPal / LAN), OfflineFallbackProvider,
// and reserved for a future local PS5 llama.cpp backend.
class IInferenceProvider {
 public:
  virtual ~IInferenceProvider() = default;

  virtual const char* id() const = 0;
  virtual const char* display_name() const = 0;

  virtual EndpointStatus probe() = 0;
  virtual InferenceResponse complete(const InferenceRequest& request) = 0;
};

}  // namespace orbit
