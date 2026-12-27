#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace orbit {

// Visual / behavioral states shared by the animated ORBIT core and audio layer.
enum class CoreState {
  Idle,
  Listening,
  Thinking,
  Speaking,
};

inline const char* to_string(CoreState state) {
  switch (state) {
    case CoreState::Idle:
      return "idle";
    case CoreState::Listening:
      return "listening";
    case CoreState::Thinking:
      return "thinking";
    case CoreState::Speaking:
      return "speaking";
  }
  return "idle";
}

enum class MessageRole {
  System,
  User,
  Assistant,
};

inline const char* to_string(MessageRole role) {
  switch (role) {
    case MessageRole::System:
      return "system";
    case MessageRole::User:
      return "user";
    case MessageRole::Assistant:
      return "assistant";
  }
  return "user";
}

struct ChatMessage {
  std::string id;
  MessageRole role = MessageRole::User;
  std::string content;
  std::int64_t timestamp_ms = 0;
  std::string provider_id;
  std::string model_id;
  bool is_fallback = false;
  std::string fallback_reason;
};

struct MemoryEntry {
  std::string id;
  std::string category;  // preference | game | hardware | general
  std::string text;
  std::int64_t created_at_ms = 0;
  bool pinned = false;
};

struct GameChecklistItem {
  std::string id;
  std::string label;
  std::string group;
  bool done = false;
};

struct GameGuide {
  std::string title;
  std::string category;
  std::string content;
};

struct GameProfile {
  std::string id;
  std::string title;
  std::string platform;
  std::string status;  // Playing | Backlog | Completed
  std::string current_goal;
  std::string loadout;
  std::string notes;
  std::vector<GameChecklistItem> checklist;
  std::vector<GameGuide> guides;
};

enum class EndpointState {
  Disconnected,
  Connecting,
  Connected,
  ModelUnavailable,
  AuthFailed,
};

inline const char* to_string(EndpointState state) {
  switch (state) {
    case EndpointState::Disconnected:
      return "disconnected";
    case EndpointState::Connecting:
      return "connecting";
    case EndpointState::Connected:
      return "connected";
    case EndpointState::ModelUnavailable:
      return "model_unavailable";
    case EndpointState::AuthFailed:
      return "auth_failed";
  }
  return "disconnected";
}

struct EndpointStatus {
  EndpointState state = EndpointState::Disconnected;
  int http_status = 0;
  std::int64_t latency_ms = -1;
  std::vector<std::string> available_models;
  std::string active_model;
  std::string message;
};

struct ProviderConfig {
  std::string host = "192.168.1.50";
  std::uint16_t port = 8080;
  std::string path_prefix = "/v1";
  std::string model;  // Intentionally empty by default; never hardcode a model ID.
  std::string api_key;  // Optional Bearer token; loaded from runtime config/env, never hardcoded.
  double temperature = 0.5;
  int max_tokens = 512;
  int context_size = 4096;
  bool stream = true;
  int connect_timeout_ms = 4000;
  int read_timeout_ms = 30000;
  int max_retries = 2;
  int retry_backoff_ms = 400;
  bool auto_fallback_offline = true;
};

}  // namespace orbit
