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

enum class ProviderTargetMode {
  LocalPs5,
  RemoteLanHost,
};

inline const char* to_string(ProviderTargetMode mode) {
  switch (mode) {
    case ProviderTargetMode::LocalPs5:
      return "local_ps5";
    case ProviderTargetMode::RemoteLanHost:
      return "remote_lan_host";
  }
  return "local_ps5";
}

inline bool parse_provider_target_mode(const std::string& s, ProviderTargetMode& out) {
  if (s == "local_ps5" || s == "local") {
    out = ProviderTargetMode::LocalPs5;
    return true;
  }
  if (s == "remote_lan_host" || s == "remote") {
    out = ProviderTargetMode::RemoteLanHost;
    return true;
  }
  return false;
}

enum class TransportErrorKind {
  None,
  InvalidRequest,
  Cancelled,
  ConnectTimeout,
  WriteTimeout,
  HeaderTimeout,
  ReadTimeout,
  NetworkError,
  ProtocolError,
  Busy,
};

inline const char* to_string(TransportErrorKind kind) {
  switch (kind) {
    case TransportErrorKind::None:
      return "none";
    case TransportErrorKind::InvalidRequest:
      return "invalid_request";
    case TransportErrorKind::Cancelled:
      return "cancelled";
    case TransportErrorKind::ConnectTimeout:
      return "connect_timeout";
    case TransportErrorKind::WriteTimeout:
      return "write_timeout";
    case TransportErrorKind::HeaderTimeout:
      return "header_timeout";
    case TransportErrorKind::ReadTimeout:
      return "read_timeout";
    case TransportErrorKind::NetworkError:
      return "network_error";
    case TransportErrorKind::ProtocolError:
      return "protocol_error";
    case TransportErrorKind::Busy:
      return "busy";
  }
  return "none";
}

enum class EndpointState {
  Disconnected,
  Connecting,
  Connected,
  ModelUnavailable,
  AuthFailed,
  Busy,
  ServerError,
  ClientError,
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
    case EndpointState::Busy:
      return "busy";
    case EndpointState::ServerError:
      return "server_error";
    case EndpointState::ClientError:
      return "client_error";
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
  // Separate Stage 2/3 timeouts (0 = derive safe defaults per target_mode).
  int write_timeout_ms = 0;
  int header_timeout_ms = 0;
  int stream_idle_timeout_ms = 0;
  int max_retries = 2;
  int retry_backoff_ms = 400;
  bool auto_fallback_offline = true;
  // Stage 3 Android-host API compatibility options (defaults preserve LocalPs5 behavior).
  ProviderTargetMode target_mode = ProviderTargetMode::LocalPs5;
  bool has_top_p = false;
  double top_p = 0.95;
  bool has_repeat_penalty = false;
  double repeat_penalty = 1.0;
  std::vector<std::string> stop_sequences;
  // Explicitly emit "enable_thinking": false on RemoteLanHost requests.
  bool send_enable_thinking_false = true;
  // Remote cancellation remains unverified/disabled until Android exposes prefill request IDs.
  bool remote_cancel_verified = false;
};

}  // namespace orbit
