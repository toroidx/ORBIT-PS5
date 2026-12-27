#pragma once

#include <functional>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

struct InferenceRequest {
  std::string system_prompt;
  std::vector<ChatMessage> messages;
  std::vector<MemoryEntry> memories;
  const GameProfile* active_game = nullptr;
  std::function<void(const std::string& delta)> on_delta;
};

struct InferenceResponse {
  bool ok = false;
  std::string text;
  std::string provider_id;
  std::string model_id;
  std::string error;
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
