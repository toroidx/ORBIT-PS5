#include "providers/openai_http_provider.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <map>
#include <thread>

#include "core/json_min.hpp"
#include "core/visual_input.hpp"

namespace orbit {

namespace {

std::string to_lower_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::string trim_left_ascii_space(std::string s) {
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
  if (i > 0) s.erase(0, i);
  return s;
}

bool extract_usage_tokens(const json::Value& root,
                          std::uint64_t* prompt_tokens_out,
                          std::uint64_t* completion_tokens_out,
                          std::uint64_t* total_tokens_out,
                          bool* usage_reported_out) {
  const auto* usage = root.get("usage");
  if (!usage || !usage->is_object()) return false;
  bool any = false;
  if (const auto* pt = usage->get("prompt_tokens"); pt && pt->is_number() && pt->num_val >= 0.0) {
    if (prompt_tokens_out) *prompt_tokens_out = static_cast<std::uint64_t>(pt->num_val);
    any = true;
  }
  if (const auto* ct = usage->get("completion_tokens"); ct && ct->is_number() && ct->num_val >= 0.0) {
    if (completion_tokens_out) *completion_tokens_out = static_cast<std::uint64_t>(ct->num_val);
    any = true;
  }
  if (const auto* tt = usage->get("total_tokens"); tt && tt->is_number() && tt->num_val >= 0.0) {
    if (total_tokens_out) *total_tokens_out = static_cast<std::uint64_t>(tt->num_val);
    any = true;
  }
  if (any && usage_reported_out) *usage_reported_out = true;
  return any;
}

bool parse_error_envelope(const json::Value& root,
                          std::string& message_out,
                          std::string& type_out,
                          std::string& code_out) {
  const auto* err = root.get("error");
  if (!err || !err->is_object()) return false;
  message_out = err->get_string("message");
  type_out = err->get_string("type");
  code_out = err->get_string("code");
  return true;
}

bool parse_error_body(const std::string& body,
                      std::string& message_out,
                      std::string& type_out,
                      std::string& code_out) {
  message_out.clear();
  type_out.clear();
  code_out.clear();
  const auto parsed = json::parse(body);
  if (!parsed.ok || !parsed.value.is_object()) return false;
  return parse_error_envelope(parsed.value, message_out, type_out, code_out);
}

EndpointState map_error_state(int status_code,
                              const std::string& code_lower,
                              const std::string& body_lower,
                              bool is_remote) {
  if (status_code == 401 || status_code == 403 || code_lower == "invalid_api_key") {
    return EndpointState::AuthFailed;
  }
  if (status_code == 429 || code_lower == "slot_busy") {
    return EndpointState::Busy;
  }
  if (status_code == 404 || code_lower == "model_not_found" ||
      status_code == 503 || code_lower == "model_not_loaded") {
    return EndpointState::ModelUnavailable;
  }
  if (code_lower == "vision_unavailable") {
    return EndpointState::ClientError;
  }
  if (code_lower == "inference_error" || status_code == 500) {
    return is_remote ? EndpointState::ServerError : EndpointState::Disconnected;
  }
  if (is_remote) {
    if (status_code >= 500) return EndpointState::ServerError;
    if (status_code >= 400) return EndpointState::ClientError;
    return EndpointState::Disconnected;
  }
  const bool model_err = (body_lower.find("model") != std::string::npos &&
                          (body_lower.find("not found") != std::string::npos ||
                           body_lower.find("not loaded") != std::string::npos ||
                           body_lower.find("unavailable") != std::string::npos));
  return model_err ? EndpointState::ModelUnavailable : EndpointState::Disconnected;
}

std::string build_http_error_message(int status_code,
                                     const std::string& code_lower,
                                     const std::string& server_msg,
                                     const std::string& api_key,
                                     bool is_remote) {
  const std::string safe_msg = OpenAiHttpProvider::redact_secret(server_msg, api_key);
  if (status_code == 401 || status_code == 403 || code_lower == "invalid_api_key") {
    return api_key.empty()
               ? "Authentication failed (HTTP " + std::to_string(status_code) +
                     "): missing Bearer token"
               : "Authentication failed (HTTP " + std::to_string(status_code) + ")";
  }
  if (status_code == 429 || code_lower == "slot_busy") {
    return safe_msg.empty() ? "Inference slot busy (HTTP 429)"
                            : "Inference slot busy (HTTP 429): " + safe_msg;
  }
  if (status_code == 503 || code_lower == "model_not_loaded") {
    return safe_msg.empty() ? "Model not loaded (HTTP 503)"
                            : "Model not loaded (HTTP 503): " + safe_msg;
  }
  if (status_code == 404 || code_lower == "model_not_found") {
    return safe_msg.empty() ? "Model unavailable (HTTP " + std::to_string(status_code) + ")"
                            : "Model unavailable (HTTP " + std::to_string(status_code) +
                                  "): " + safe_msg;
  }
  if (status_code == 400 && code_lower == "vision_unavailable") {
    return safe_msg.empty()
               ? "Multimodal image input unavailable on remote host (vision_unavailable)"
               : "Multimodal image input unavailable on remote host (vision_unavailable): " +
                     safe_msg;
  }
  if (status_code >= 500 || code_lower == "inference_error") {
    return safe_msg.empty() ? "Server error (HTTP " + std::to_string(status_code) + ")"
                            : "Server error (HTTP " + std::to_string(status_code) +
                                  "): " + safe_msg;
  }
  if (!is_remote && code_lower.empty() && safe_msg.empty()) {
    return "HTTP error " + std::to_string(status_code);
  }
  return safe_msg.empty() ? "HTTP error " + std::to_string(status_code)
                          : "HTTP error " + std::to_string(status_code) + ": " + safe_msg;
}

// Streaming filter that suppresses unexpected <think>...</think> blocks on RemoteLanHost
// responses, including tags fragmented across TCP/SSE chunks and unterminated opening tags.
class ThinkBlockFilter {
 public:
  void feed(const std::string& input, std::string& output) {
    for (char c : input) {
      if (!in_think_) {
        if (match_pos_ == 0) {
          if (c == kOpenTag[0]) {
            match_pos_ = 1;
          } else {
            output.push_back(c);
          }
        } else if (c == kOpenTag[match_pos_]) {
          ++match_pos_;
          if (match_pos_ == kOpenLen) {
            in_think_ = true;
            match_pos_ = 0;
          }
        } else {
          output.append(kOpenTag, match_pos_);
          match_pos_ = 0;
          if (c == kOpenTag[0]) {
            match_pos_ = 1;
          } else {
            output.push_back(c);
          }
        }
      } else {
        if (c == kCloseTag[match_pos_]) {
          ++match_pos_;
          if (match_pos_ == kCloseLen) {
            in_think_ = false;
            match_pos_ = 0;
          }
        } else if (c == kCloseTag[0]) {
          match_pos_ = 1;
        } else {
          match_pos_ = 0;
        }
      }
    }
  }

  void finish(std::string& output) {
    if (!in_think_ && match_pos_ > 0) {
      output.append(kOpenTag, match_pos_);
    }
    match_pos_ = 0;
  }

 private:
  static constexpr const char* kOpenTag = "<think>";
  static constexpr std::size_t kOpenLen = 7;
  static constexpr const char* kCloseTag = "</think>";
  static constexpr std::size_t kCloseLen = 8;

  bool in_think_ = false;
  std::size_t match_pos_ = 0;
};

// Accumulates SSE `data:` lines up to a blank-line event boundary (or EOF flush).
// Android emits `data: <json>\n\n` with no `event:`, `id:`, `retry:`, or keepalive comments.
class SseEventAccumulator {
 public:
  explicit SseEventAccumulator(std::function<void(const std::string&)> on_event)
      : on_event_(std::move(on_event)) {}

  void feed_line(const std::string& line) {
    if (line.empty()) {
      flush();
      return;
    }
    if (line.front() == ':') {
      return;  // SSE comment/keepalive line.
    }
    if (line.compare(0, 5, "data:") == 0) {
      const std::string chunk = trim_left_ascii_space(line.substr(5));
      if (has_data_) {
        if (data_buf_ == "[DONE]" || chunk == "[DONE]" ||
            json::parse(data_buf_).ok) {
          flush();
        } else {
          data_buf_.push_back('\n');
        }
      }
      data_buf_.append(chunk);
      has_data_ = true;
      return;
    }
    // event:, id:, retry: and unknown fields are ignored cleanly.
  }

  void flush() {
    if (!has_data_) return;
    std::string payload = std::move(data_buf_);
    data_buf_.clear();
    has_data_ = false;
    if (on_event_) on_event_(payload);
  }

 private:
  std::function<void(const std::string&)> on_event_;
  std::string data_buf_;
  bool has_data_ = false;
};

struct SseEventInfo {
  bool done = false;
  bool has_error = false;
  bool has_delta = false;
  std::string delta;
  std::string model;
  std::string finish_reason;
  std::string error_message;
  std::string error_type;
  std::string error_code;
  std::uint64_t prompt_tokens = 0;
  std::uint64_t completion_tokens = 0;
  std::uint64_t total_tokens = 0;
  bool usage_reported = false;
};

bool parse_sse_event_payload(const std::string& payload, SseEventInfo& info) {
  info = SseEventInfo{};
  if (payload == "[DONE]") {
    info.done = true;
    return true;
  }
  const auto parsed = json::parse(payload);
  if (!parsed.ok || !parsed.value.is_object()) return false;

  if (parse_error_envelope(parsed.value, info.error_message, info.error_type, info.error_code)) {
    info.has_error = true;
    return true;
  }

  info.model = parsed.value.get_string("model");
  (void)extract_usage_tokens(parsed.value, &info.prompt_tokens, &info.completion_tokens,
                             &info.total_tokens, &info.usage_reported);

  const auto* choices = parsed.value.get("choices");
  if (!choices || !choices->is_array() || choices->arr_val.empty()) {
    return info.usage_reported;
  }
  const auto& first = choices->arr_val.front();
  if (!first.is_object()) return false;

  info.finish_reason = first.get_string("finish_reason");
  if (const auto* delta = first.get("delta"); delta && delta->is_object()) {
    info.delta = delta->get_string("content");
    info.has_delta = !info.delta.empty();
  } else {
    info.delta = first.get_string("text");
    info.has_delta = !info.delta.empty();
  }
  return info.has_delta || !info.finish_reason.empty() || info.usage_reported;
}

class InFlightGuard {
 public:
  explicit InFlightGuard(std::atomic<bool>& flag) : flag_(flag) {
    bool expected = false;
    acquired_ = flag_.compare_exchange_strong(expected, true, std::memory_order_acq_rel);
  }
  ~InFlightGuard() {
    if (acquired_) {
      flag_.store(false, std::memory_order_release);
    }
  }
  bool acquired() const { return acquired_; }

 private:
  std::atomic<bool>& flag_;
  bool acquired_ = false;
};

struct EffectiveTimeouts {
  int connect_ms = 4000;
  int write_ms = 4000;
  int header_ms = 30000;
  int stream_idle_ms = 30000;
  int read_ms = 30000;
};

EffectiveTimeouts resolve_timeouts(const ProviderConfig& cfg) {
  EffectiveTimeouts t;
  if (cfg.target_mode == ProviderTargetMode::RemoteLanHost) {
    t.connect_ms = cfg.connect_timeout_ms > 0 ? std::clamp(cfg.connect_timeout_ms, 500, 60000)
                                                : 8000;
    t.write_ms = cfg.write_timeout_ms > 0 ? std::clamp(cfg.write_timeout_ms, 500, 60000)
                                          : 8000;
    t.header_ms = cfg.header_timeout_ms > 0 ? std::clamp(cfg.header_timeout_ms, 500, 300000)
                                            : 90000;
    t.stream_idle_ms =
        cfg.stream_idle_timeout_ms > 0 ? std::clamp(cfg.stream_idle_timeout_ms, 500, 300000)
                                       : 40000;
    t.read_ms = t.stream_idle_ms;
  } else {
    t.connect_ms = cfg.connect_timeout_ms;
    t.write_ms = cfg.write_timeout_ms > 0 ? cfg.write_timeout_ms : cfg.connect_timeout_ms;
    t.header_ms = cfg.header_timeout_ms > 0 ? cfg.header_timeout_ms : cfg.read_timeout_ms;
    t.stream_idle_ms =
        cfg.stream_idle_timeout_ms > 0 ? cfg.stream_idle_timeout_ms : cfg.read_timeout_ms;
    t.read_ms = cfg.read_timeout_ms;
  }
  return t;
}

}  // namespace

OpenAiHttpProvider::OpenAiHttpProvider(IHttpTransport& transport, ProviderConfig config)
    : transport_(transport), config_(std::move(config)) {}

bool OpenAiHttpProvider::same_endpoint(const ProviderConfig& a, const ProviderConfig& b) {
  return a.host == b.host && a.port == b.port && a.path_prefix == b.path_prefix &&
         a.target_mode == b.target_mode;
}

ProviderConfig OpenAiHttpProvider::config_snapshot() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return config_;
}

void OpenAiHttpProvider::update_config(const ProviderConfig& config) {
  std::lock_guard<std::mutex> lock(state_mu_);
  const bool endpoint_changed = !same_endpoint(config, config_);
  if (endpoint_changed || !config.model.empty()) {
    discovered_model_.clear();
  }
  config_ = config;
}

bool OpenAiHttpProvider::update_config_if_idle(const ProviderConfig& config) {
  if (request_in_flight_.load(std::memory_order_acquire)) {
    return false;
  }
  std::lock_guard<std::mutex> lock(state_mu_);
  if (request_in_flight_.load(std::memory_order_acquire)) {
    return false;
  }
  const bool endpoint_changed = !same_endpoint(config, config_);
  if (endpoint_changed || !config.model.empty()) {
    discovered_model_.clear();
  }
  config_ = config;
  return true;
}

std::string OpenAiHttpProvider::discovered_model() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return discovered_model_;
}

std::string OpenAiHttpProvider::active_model() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return !config_.model.empty() ? config_.model : discovered_model_;
}

void OpenAiHttpProvider::set_vision_supported(bool supported) {
  std::lock_guard<std::mutex> lock(state_mu_);
  vision_supported_ = supported;
}

bool OpenAiHttpProvider::vision_supported() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  return vision_supported_;
}

ProviderDiagnostics OpenAiHttpProvider::diagnostics() const {
  std::lock_guard<std::mutex> lock(state_mu_);
  ProviderDiagnostics snap = last_diag_;
  snap.request_in_flight = request_in_flight_.load(std::memory_order_acquire);
  return snap;
}

std::string OpenAiHttpProvider::classify_error_category(EndpointState state,
                                                        TransportErrorKind transport_err,
                                                        int http_status) {
  if (state == EndpointState::Connected) return "none";
  if (state == EndpointState::AuthFailed || http_status == 401 || http_status == 403) {
    return "auth_failed";
  }
  if (state == EndpointState::Busy || http_status == 429 ||
      transport_err == TransportErrorKind::Busy) {
    return "busy";
  }
  if (state == EndpointState::ModelUnavailable) return "model_unavailable";
  if (transport_err == TransportErrorKind::InvalidRequest) return "invalid_config";
  if (transport_err == TransportErrorKind::ConnectTimeout ||
      transport_err == TransportErrorKind::WriteTimeout ||
      transport_err == TransportErrorKind::HeaderTimeout ||
      transport_err == TransportErrorKind::ReadTimeout) {
    return "timeout";
  }
  if (transport_err == TransportErrorKind::Cancelled) return "cancelled";
  if (transport_err == TransportErrorKind::ProtocolError) return "protocol_error";
  if (transport_err == TransportErrorKind::NetworkError) return "unreachable";
  if (state == EndpointState::ServerError || http_status >= 500) return "server_error";
  if (state == EndpointState::ClientError || http_status >= 400) return "client_error";
  return "disconnected";
}

void OpenAiHttpProvider::record_diag(const EndpointStatus& status,
                                     TransportErrorKind transport_err,
                                     const std::string& safe_error,
                                     std::uint64_t prompt_tokens,
                                     std::uint64_t completion_tokens,
                                     std::uint64_t total_tokens,
                                     bool usage_reported,
                                     const std::string& finish_reason) {
  std::lock_guard<std::mutex> lock(state_mu_);
  last_diag_.last_error_category =
      classify_error_category(status.state, transport_err, status.http_status);
  last_diag_.last_error_message = redact_secret(safe_error, config_.api_key);
  last_diag_.last_latency_ms = status.latency_ms;
  last_diag_.last_http_status = status.http_status;
  if (usage_reported || prompt_tokens > 0 || completion_tokens > 0 || total_tokens > 0) {
    last_diag_.last_prompt_tokens = prompt_tokens;
    last_diag_.last_completion_tokens = completion_tokens;
    last_diag_.last_total_tokens = total_tokens;
    last_diag_.last_usage_reported = usage_reported;
  }
  if (!finish_reason.empty()) {
    last_diag_.last_finish_reason = finish_reason;
  }
}

std::string OpenAiHttpProvider::redact_secret(const std::string& text, const std::string& secret) {
  if (text.empty()) return text;
  std::string out = text;
  if (!secret.empty()) {
    std::size_t pos = 0;
    while ((pos = out.find(secret, pos)) != std::string::npos) {
      out.replace(pos, secret.size(), "[REDACTED]");
      pos += 10;
    }
  }
  // Also redact case-insensitive "Bearer <token>" substrings.
  std::string lower = to_lower_copy(out);
  std::size_t search = 0;
  while ((search = lower.find("bearer ", search)) != std::string::npos) {
    std::size_t tok_start = search + 7;
    while (tok_start < out.size() && out[tok_start] == ' ') ++tok_start;
    std::size_t tok_end = tok_start;
    while (tok_end < out.size() && out[tok_end] != ' ' && out[tok_end] != '\t' &&
           out[tok_end] != '\r' && out[tok_end] != '\n' && out[tok_end] != '"' &&
           out[tok_end] != '\'' && out[tok_end] != ',' && out[tok_end] != ';') {
      ++tok_end;
    }
    if (tok_end > tok_start) {
      const std::string token = out.substr(tok_start, tok_end - tok_start);
      if (token != "[REDACTED]") {
        out.replace(tok_start, tok_end - tok_start, "[REDACTED]");
        lower = to_lower_copy(out);
        search = tok_start + 10;
        continue;
      }
    }
    search = tok_end + 1;
  }
  return out;
}

std::string OpenAiHttpProvider::normalized_path_for(const ProviderConfig& cfg, const char* suffix) {
  std::string prefix = cfg.path_prefix.empty() ? "/v1" : cfg.path_prefix;
  if (prefix.front() != '/') prefix.insert(prefix.begin(), '/');
  while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
  return prefix + suffix;
}

std::vector<std::pair<std::string, std::string>> OpenAiHttpProvider::build_headers_for(
    const ProviderConfig& cfg, bool accept_sse) {
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/json"},
      {"Accept", accept_sse ? "text/event-stream, application/json" : "application/json"},
  };
  if (!cfg.api_key.empty()) {
    headers.emplace_back("Authorization", "Bearer " + cfg.api_key);
  }
  return headers;
}

std::vector<std::string> OpenAiHttpProvider::parse_models_json(const std::string& body) {
  std::vector<std::string> out;
  const auto parsed = json::parse(body);
  if (!parsed.ok || !parsed.value.is_object()) return out;

  auto push_unique = [&](const std::string& id) {
    if (id.empty()) return;
    if (std::find(out.begin(), out.end(), id) == out.end()) {
      out.push_back(id);
    }
  };

  if (const auto* data = parsed.value.get("data"); data && data->is_array()) {
    for (const auto& entry : data->arr_val) {
      if (!entry.is_object()) continue;
      std::string id = entry.get_string("id");
      if (id.empty()) id = entry.get_string("name");
      push_unique(id);
    }
  }
  if (const auto* models = parsed.value.get("models"); models && models->is_array()) {
    for (const auto& entry : models->arr_val) {
      if (!entry.is_object()) continue;
      std::string id = entry.get_string("id");
      if (id.empty()) id = entry.get_string("model");
      if (id.empty()) id = entry.get_string("name");
      push_unique(id);
    }
  }

  return out;
}

bool OpenAiHttpProvider::parse_sse_delta(const std::string& line,
                                         std::string& delta_out,
                                         bool& done_out,
                                         std::string* model_out,
                                         std::uint64_t* prompt_tokens_out,
                                         std::uint64_t* completion_tokens_out,
                                         bool* usage_reported_out) {
  delta_out.clear();
  done_out = false;
  if (model_out) model_out->clear();
  if (line.compare(0, 5, "data:") != 0) return false;
  const std::string payload = trim_left_ascii_space(line.substr(5));
  SseEventInfo info;
  if (!parse_sse_event_payload(payload, info)) return false;
  if (info.has_error) return false;
  if (model_out) *model_out = info.model;
  if (info.usage_reported) {
    if (prompt_tokens_out) *prompt_tokens_out = info.prompt_tokens;
    if (completion_tokens_out) *completion_tokens_out = info.completion_tokens;
    if (usage_reported_out) *usage_reported_out = true;
  }
  if (info.done) {
    done_out = true;
    return true;
  }
  if (info.has_delta) {
    delta_out = info.delta;
    return true;
  }
  return false;
}

HealthCheckResult OpenAiHttpProvider::check_health() {
  HealthCheckResult result;
  const ProviderConfig cfg = config_snapshot();
  if (cfg.host.empty() || cfg.port == 0) {
    result.error = "Invalid LAN host or port configuration";
    result.transport_error = TransportErrorKind::InvalidRequest;
    return result;
  }

  const EffectiveTimeouts timeouts = resolve_timeouts(cfg);
  HttpRequest req;
  req.method = "GET";
  req.host = cfg.host;
  req.port = cfg.port;
  req.path = "/health";
  req.headers = {{"Accept", "application/json"}};  // /health requires no Authorization header.
  req.connect_timeout_ms = timeouts.connect_ms;
  req.write_timeout_ms = timeouts.write_ms;
  req.header_timeout_ms = timeouts.connect_ms;
  req.read_timeout_ms = timeouts.connect_ms;
  req.stream_idle_timeout_ms = timeouts.connect_ms;

  const HttpResponse resp = transport_.execute(req);
  result.http_status = resp.status_code;
  result.latency_ms = resp.latency_ms;
  result.transport_error = resp.error_kind;

  if (!resp.transport_ok) {
    result.error = redact_secret(
        resp.error.empty() ? "Health check failed: host unreachable" : resp.error, cfg.api_key);
    return result;
  }

  if (resp.status_code == 401 || resp.status_code == 403) {
    result.error = "Health check rejected (HTTP " + std::to_string(resp.status_code) + ")";
    return result;
  }

  if (resp.status_code < 200 || resp.status_code >= 300) {
    result.error = "Health check failed (HTTP " + std::to_string(resp.status_code) + ")";
    return result;
  }

  const auto parsed = json::parse(resp.body);
  if (parsed.ok && parsed.value.is_object()) {
    const std::string status = parsed.value.get_string("status");
    result.server_status = status.empty() ? "ok" : status;
    const std::string lower_status = to_lower_copy(result.server_status);
    if (lower_status == "ok" || lower_status == "ready" || lower_status == "healthy") {
      result.ok = true;
      return result;
    }
    if (lower_status == "error" || lower_status == "unhealthy") {
      result.error = "Server reported unhealthy status: " + result.server_status;
      return result;
    }
    // Accept valid JSON 200 status (e.g., {"status":"loading"} or {"ok":true}).
    if (const auto* ok_val = parsed.value.get("ok"); ok_val && ok_val->is_bool()) {
      result.ok = ok_val->bool_val;
      if (!result.ok) result.error = "Server reported ok=false on /health";
      return result;
    }
    result.ok = true;
    return result;
  }

  const std::string lower_body = to_lower_copy(resp.body);
  if (lower_body.find("ok") != std::string::npos && resp.body.size() <= 32) {
    result.ok = true;
    result.server_status = "ok";
    return result;
  }

  result.transport_error = TransportErrorKind::ProtocolError;
  result.error = "Malformed response from /health";
  return result;
}

ModelDiscoveryResult OpenAiHttpProvider::discover_models() {
  ModelDiscoveryResult result;
  const ProviderConfig cfg = config_snapshot();
  const bool is_remote = (cfg.target_mode == ProviderTargetMode::RemoteLanHost);
  if (cfg.host.empty() || cfg.port == 0) {
    result.status.state = EndpointState::Disconnected;
    result.status.message = "Invalid LAN host or port configuration";
    result.error = result.status.message;
    result.transport_error = TransportErrorKind::InvalidRequest;
    record_diag(result.status, result.transport_error, result.error);
    return result;
  }

  const EffectiveTimeouts timeouts = resolve_timeouts(cfg);
  HttpRequest req;
  req.method = "GET";
  req.host = cfg.host;
  req.port = cfg.port;
  req.path = normalized_path_for(cfg, "/models");
  req.headers = build_headers_for(cfg, false);
  req.connect_timeout_ms = timeouts.connect_ms;
  req.write_timeout_ms = timeouts.write_ms;
  req.header_timeout_ms = timeouts.connect_ms;
  req.read_timeout_ms = timeouts.connect_ms;
  req.stream_idle_timeout_ms = timeouts.connect_ms;

  const HttpResponse resp = transport_.execute(req);
  result.status.http_status = resp.status_code;
  result.status.latency_ms = resp.latency_ms;
  result.transport_error = resp.error_kind;

  auto clear_discovered_if_same = [&]() {
    std::lock_guard<std::mutex> lock(state_mu_);
    if (same_endpoint(config_, cfg) && config_.model.empty()) {
      discovered_model_.clear();
    }
  };

  if (!resp.transport_ok) {
    clear_discovered_if_same();
    result.status.state = EndpointState::Disconnected;
    result.error = redact_secret(
        resp.error.empty() ? "Server unreachable" : resp.error, cfg.api_key);
    result.status.message = result.error;
    record_diag(result.status, result.transport_error, result.error);
    return result;
  }

  if (resp.status_code == 401 || resp.status_code == 403) {
    clear_discovered_if_same();
    std::string srv_msg, srv_type, srv_code;
    (void)parse_error_body(resp.body, srv_msg, srv_type, srv_code);
    result.status.state = EndpointState::AuthFailed;
    result.error_code = srv_code.empty() ? "invalid_api_key" : srv_code;
    result.error_type = srv_type.empty() ? "authentication_error" : srv_type;
    result.error = cfg.api_key.empty()
                       ? "Server requires API-key authentication"
                       : "API key rejected by server";
    result.status.message = result.error;
    record_diag(result.status, result.transport_error, result.error);
    return result;
  }

  if (resp.status_code < 200 || resp.status_code >= 300) {
    clear_discovered_if_same();
    std::string srv_msg, srv_type, srv_code;
    (void)parse_error_body(resp.body, srv_msg, srv_type, srv_code);
    const std::string code_lower = to_lower_copy(srv_code);
    const std::string body_lower = to_lower_copy(resp.body);
    result.status.state = map_error_state(resp.status_code, code_lower, body_lower, is_remote);
    result.error_code = srv_code;
    result.error_type = srv_type;
    result.error = build_http_error_message(
        resp.status_code, code_lower,
        srv_msg.empty() ? "Unexpected HTTP status on /models" : srv_msg,
        cfg.api_key, is_remote);
    result.status.message = result.error;
    record_diag(result.status, result.transport_error, result.error);
    return result;
  }

  const auto parsed = json::parse(resp.body);
  if (!parsed.ok || !parsed.value.is_object()) {
    clear_discovered_if_same();
    result.transport_error = TransportErrorKind::ProtocolError;
    result.status.state = EndpointState::ModelUnavailable;
    result.error = "Invalid JSON response from /models";
    result.status.message = result.error;
    record_diag(result.status, result.transport_error, result.error);
    return result;
  }

  result.ok = true;
  result.models = parse_models_json(resp.body);
  result.status.available_models = result.models;

  if (result.models.empty()) {
    clear_discovered_if_same();
    result.status.state = EndpointState::ModelUnavailable;
    result.status.message = "Server responded, but no loaded model IDs were returned";
    record_diag(result.status, result.transport_error, result.status.message);
    return result;
  }

  if (!cfg.model.empty()) {
    if (std::find(result.models.begin(), result.models.end(), cfg.model) ==
        result.models.end()) {
      result.status.state = EndpointState::ModelUnavailable;
      result.status.message = "Configured model '" + cfg.model + "' is not loaded on server";
      record_diag(result.status, result.transport_error, result.status.message);
      return result;
    }
    {
      std::lock_guard<std::mutex> lock(state_mu_);
      if (same_endpoint(config_, cfg)) discovered_model_.clear();
    }
    result.selected_model = cfg.model;
    result.status.active_model = cfg.model;
  } else {
    {
      std::lock_guard<std::mutex> lock(state_mu_);
      if (same_endpoint(config_, cfg)) discovered_model_ = result.models.front();
    }
    result.selected_model = result.models.front();
    result.status.active_model = result.models.front();
  }

  result.status.state = EndpointState::Connected;
  result.status.message = "Connected to " + cfg.host + ":" + std::to_string(cfg.port);
  record_diag(result.status, result.transport_error, "");
  return result;
}

ConnectionTestResult OpenAiHttpProvider::test_connection() {
  ConnectionTestResult out;
  const auto start = std::chrono::steady_clock::now();
  out.health = check_health();
  if (!out.health.ok) {
    const auto end = std::chrono::steady_clock::now();
    out.total_latency_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    out.status.http_status = out.health.http_status;
    out.status.latency_ms = out.total_latency_ms;
    if (out.health.http_status == 401 || out.health.http_status == 403) {
      out.status.state = EndpointState::AuthFailed;
    } else if (out.health.http_status == 429) {
      out.status.state = EndpointState::Busy;
    } else if (out.health.http_status >= 500) {
      out.status.state = EndpointState::ServerError;
    } else if (out.health.http_status >= 400) {
      out.status.state = EndpointState::ClientError;
    } else {
      out.status.state = EndpointState::Disconnected;
    }
    out.error_category =
        classify_error_category(out.status.state, out.health.transport_error, out.health.http_status);
    out.message = out.health.error.empty() ? "Health check failed" : out.health.error;
    out.status.message = out.message;
    record_diag(out.status, out.health.transport_error, out.message);
    return out;
  }

  // Reuse Stage 3 authenticated discover_models() flow strictly.
  out.discovery = discover_models();
  const auto end = std::chrono::steady_clock::now();
  out.total_latency_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
  out.status = out.discovery.status;
  out.status.latency_ms = out.total_latency_ms;
  out.selected_model = out.discovery.selected_model;
  out.ok = out.discovery.ok && (out.discovery.status.state == EndpointState::Connected);
  if (out.ok) {
    out.error_category = "none";
    out.message = out.status.message;
  } else {
    out.error_category = classify_error_category(
        out.status.state, out.discovery.transport_error, out.status.http_status);
    out.message = !out.discovery.error.empty() ? out.discovery.error : out.status.message;
  }
  return out;
}

EndpointStatus OpenAiHttpProvider::probe() {
  return discover_models().status;
}

InferenceResponse OpenAiHttpProvider::complete(const InferenceRequest& request) {
  InferenceResponse out;
  out.provider_id = id();

  ProviderConfig cfg;
  std::string discovered_snap;
  bool vision_snap = false;
  {
    std::lock_guard<std::mutex> lock(state_mu_);
    cfg = config_;
    discovered_snap = discovered_model_;
    vision_snap = vision_supported_;
  }

  if (cfg.host.empty() || cfg.port == 0) {
    out.status.state = EndpointState::Disconnected;
    out.transport_error = TransportErrorKind::InvalidRequest;
    out.error = "Invalid LAN host or port configuration";
    record_diag(out.status, out.transport_error, out.error);
    return out;
  }

  const bool is_remote = (cfg.target_mode == ProviderTargetMode::RemoteLanHost);
  const bool use_stream = is_remote ? true : cfg.stream;

  InFlightGuard guard(request_in_flight_);
  if (is_remote && !guard.acquired()) {
    out.status.state = EndpointState::Busy;
    out.error_code = "slot_busy";
    out.error_type = "rate_limit_error";
    out.transport_error = TransportErrorKind::Busy;
    out.error = "Inference slot busy: another remote request is already active";
    return out;
  }

  const bool has_images = !request.images.empty();
  if (has_images && !vision_snap) {
    out.status.state = EndpointState::ModelUnavailable;
    out.error =
        "Multimodal input unavailable: no compatible vision model/projector (mmproj) is loaded";
    record_diag(out.status, out.transport_error, out.error);
    return out;
  }
  if (request.cancel_flag && request.cancel_flag->load()) {
    out.status.state = EndpointState::Disconnected;
    out.transport_error = TransportErrorKind::Cancelled;
    out.error = "Request cancelled";
    record_diag(out.status, out.transport_error, out.error);
    return out;
  }

  const std::string chosen_model = !cfg.model.empty() ? cfg.model : discovered_snap;
  std::vector<json::Value> msg_arr;
  // Prompt ordering invariant (matches llama.cpp patch 0104-sys-cache-mtmd):
  // 1) Static text-only system prompt first.
  // 2) Historical text-only conversation messages next.
  // 3) Multimodal image_url blocks ONLY inside the trailing user message.
  if (!request.system_prompt.empty()) {
    msg_arr.push_back(json::Value::make_object({
        {"role", json::Value::make_string("system")},
        {"content", json::Value::make_string(request.system_prompt)},
    }));
  }

  std::size_t valid_image_count = 0;
  for (const auto& img : request.images) {
    if (!img.encoded_bytes || img.encoded_bytes->empty()) continue;
    if (img.mime_type != "image/jpeg" && img.mime_type != "image/png") continue;
    ++valid_image_count;
  }
  if (has_images && valid_image_count == 0) {
    out.status.state = EndpointState::ModelUnavailable;
    out.error = "Multimodal input rejected: no valid JPEG/PNG image attachments supplied";
    return out;
  }

  auto build_multimodal_content = [&](const std::string& text) -> json::Value {
    std::vector<json::Value> parts;
    if (!text.empty()) {
      parts.push_back(json::Value::make_object({
          {"type", json::Value::make_string("text")},
          {"text", json::Value::make_string(text)},
      }));
    }
    for (const auto& img : request.images) {
      if (!img.encoded_bytes || img.encoded_bytes->empty()) continue;
      if (img.mime_type != "image/jpeg" && img.mime_type != "image/png") continue;
      std::string data_url = "data:" + img.mime_type + ";base64," + base64_encode(*img.encoded_bytes);
      parts.push_back(json::Value::make_object({
          {"type", json::Value::make_string("image_url")},
          {"image_url", json::Value::make_object({
                            {"url", json::Value::make_string(std::move(data_url))},
                        })},
      }));
    }
    return json::Value::make_array(std::move(parts));
  };

  bool attached_images = false;
  for (std::size_t i = 0; i < request.messages.size(); ++i) {
    const auto& msg = request.messages[i];
    const bool is_last_user = (i + 1 == request.messages.size()) && (msg.role == MessageRole::User);
    if (has_images && is_last_user) {
      msg_arr.push_back(json::Value::make_object({
          {"role", json::Value::make_string(to_string(msg.role))},
          {"content", build_multimodal_content(msg.content)},
      }));
      attached_images = true;
    } else {
      msg_arr.push_back(json::Value::make_object({
          {"role", json::Value::make_string(to_string(msg.role))},
          {"content", json::Value::make_string(msg.content)},
      }));
    }
  }
  if (has_images && !attached_images) {
    msg_arr.push_back(json::Value::make_object({
        {"role", json::Value::make_string("user")},
        {"content", build_multimodal_content("")},
    }));
  }

  const int effective_max_tokens =
      is_remote ? std::clamp(cfg.max_tokens, 1, 4096) : cfg.max_tokens;
  std::map<std::string, json::Value> body_obj = {
      {"messages", json::Value::make_array(std::move(msg_arr))},
      {"temperature", json::Value::make_number(cfg.temperature)},
      {"max_tokens", json::Value::make_number(static_cast<double>(effective_max_tokens))},
      {"stream", json::Value::make_bool(use_stream)},
  };
  if (!chosen_model.empty()) {
    body_obj["model"] = json::Value::make_string(chosen_model);
  }
  if (cfg.has_top_p) {
    body_obj["top_p"] = json::Value::make_number(std::clamp(cfg.top_p, 0.0, 1.0));
  }
  if (cfg.has_repeat_penalty) {
    body_obj["repeat_penalty"] =
        json::Value::make_number(std::clamp(cfg.repeat_penalty, 0.5, 2.0));
  }
  if (!cfg.stop_sequences.empty()) {
    std::vector<json::Value> stop_arr;
    stop_arr.reserve(cfg.stop_sequences.size());
    for (const auto& s : cfg.stop_sequences) {
      stop_arr.push_back(json::Value::make_string(s));
    }
    body_obj["stop"] = json::Value::make_array(std::move(stop_arr));
  }
  if (is_remote && cfg.send_enable_thinking_false) {
    body_obj["enable_thinking"] = json::Value::make_bool(false);
  }
  const std::string request_body = json::stringify(json::Value::make_object(std::move(body_obj)));

  const EffectiveTimeouts timeouts = resolve_timeouts(cfg);
  const int attempts = std::max(1, cfg.max_retries + 1);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (request.cancel_flag && request.cancel_flag->load()) {
      out.status.state = EndpointState::Disconnected;
      out.transport_error = TransportErrorKind::Cancelled;
      out.error = "Request cancelled";
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }
    std::string streamed_text;
    std::string streamed_model;
    std::string streamed_finish_reason;
    bool stream_done = false;
    bool stream_error_seen = false;
    std::string stream_error_message;
    std::string stream_error_type;
    std::string stream_error_code;
    std::uint64_t streamed_prompt_tokens = 0;
    std::uint64_t streamed_completion_tokens = 0;
    std::uint64_t streamed_total_tokens = 0;
    bool streamed_usage_reported = false;

    ThinkBlockFilter think_filter;
    auto emit_visible_delta = [&](const std::string& raw_delta) {
      if (raw_delta.empty()) return;
      if (is_remote) {
        std::string filtered;
        think_filter.feed(raw_delta, filtered);
        if (!filtered.empty()) {
          streamed_text += filtered;
          if (request.on_delta) request.on_delta(filtered);
        }
      } else {
        streamed_text += raw_delta;
        if (request.on_delta) request.on_delta(raw_delta);
      }
    };

    SseEventAccumulator sse_acc([&](const std::string& payload) {
      SseEventInfo info;
      if (!parse_sse_event_payload(payload, info)) return;
      if (streamed_model.empty() && !info.model.empty()) {
        streamed_model = info.model;
      }
      if (!info.finish_reason.empty()) {
        streamed_finish_reason = info.finish_reason;
      }
      if (info.usage_reported) {
        streamed_prompt_tokens = info.prompt_tokens;
        streamed_completion_tokens = info.completion_tokens;
        streamed_total_tokens = info.total_tokens;
        streamed_usage_reported = true;
      }
      if (info.has_error) {
        stream_error_seen = true;
        stream_error_message = info.error_message;
        stream_error_type = info.error_type;
        stream_error_code = info.error_code;
        return;  // Never append error payloads to assistant text.
      }
      if (info.done) {
        stream_done = true;
        return;
      }
      if (info.has_delta) {
        emit_visible_delta(info.delta);
      }
    });

    HttpRequest req;
    req.method = "POST";
    req.host = cfg.host;
    req.port = cfg.port;
    req.path = normalized_path_for(cfg, "/chat/completions");
    req.headers = build_headers_for(cfg, use_stream);
    req.body = request_body;
    req.connect_timeout_ms = timeouts.connect_ms;
    req.write_timeout_ms = timeouts.write_ms;
    req.header_timeout_ms = timeouts.header_ms;
    req.stream_idle_timeout_ms = timeouts.stream_idle_ms;
    req.read_timeout_ms = timeouts.read_ms;
    req.cancel_flag = request.cancel_flag;

    if (use_stream) {
      req.on_line = [&](const std::string& line) { sse_acc.feed_line(line); };
    }

    const HttpResponse resp = transport_.execute(req);
    if (use_stream) {
      sse_acc.flush();
      if (is_remote) {
        std::string tail;
        think_filter.finish(tail);
        if (!tail.empty()) {
          streamed_text += tail;
          if (request.on_delta) request.on_delta(tail);
        }
      }
    }

    out.status.http_status = resp.status_code;
    out.status.latency_ms = resp.latency_ms;
    out.transport_error = resp.error_kind;

    if (!resp.transport_ok) {
      out.status.state = EndpointState::Disconnected;
      out.error = redact_secret(
          resp.error.empty() ? "Connection failed" : resp.error, cfg.api_key);
      if (use_stream && !streamed_text.empty()) {
        out.text = streamed_text;
        out.partial = true;
        out.stream_completed = false;
        out.model_id = !cfg.model.empty()
                           ? cfg.model
                           : (!discovered_snap.empty() ? discovered_snap : streamed_model);
        out.prompt_tokens = streamed_prompt_tokens;
        out.completion_tokens = streamed_completion_tokens;
        out.total_tokens = streamed_total_tokens;
        out.usage_reported = streamed_usage_reported;
        out.finish_reason = streamed_finish_reason;
        record_diag(out.status, out.transport_error, out.error,
                    out.prompt_tokens, out.completion_tokens, out.total_tokens,
                    out.usage_reported, out.finish_reason);
        return out;  // Preserve partial response and never retry after streaming bytes arrived.
      }
      if ((request.cancel_flag && request.cancel_flag->load()) ||
          resp.error_kind == TransportErrorKind::Cancelled) {
        out.transport_error = TransportErrorKind::Cancelled;
        record_diag(out.status, out.transport_error, out.error);
        return out;  // Never retry a cancelled request.
      }
      if (is_remote && resp.error_kind != TransportErrorKind::ConnectTimeout &&
          resp.error_kind != TransportErrorKind::NetworkError) {
        record_diag(out.status, out.transport_error, out.error);
        return out;
      }
      if (attempt + 1 < attempts) {
        if (cfg.retry_backoff_ms > 0) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(cfg.retry_backoff_ms * (attempt + 1)));
        }
        continue;
      }
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    if (resp.status_code == 401 || resp.status_code == 403) {
      std::string srv_msg, srv_type, srv_code;
      (void)parse_error_body(resp.body, srv_msg, srv_type, srv_code);
      out.status.state = EndpointState::AuthFailed;
      out.error_code = srv_code.empty() ? "invalid_api_key" : srv_code;
      out.error_type = srv_type.empty() ? "authentication_error" : srv_type;
      out.error = build_http_error_message(
          resp.status_code, to_lower_copy(out.error_code), srv_msg, cfg.api_key, is_remote);
      record_diag(out.status, out.transport_error, out.error);
      return out;  // Do not retry auth failures.
    }

    if (!is_remote && resp.status_code >= 500 && attempt + 1 < attempts) {
      out.status.state = EndpointState::Disconnected;
      out.error = "Server error (HTTP " + std::to_string(resp.status_code) + ")";
      if (cfg.retry_backoff_ms > 0) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(cfg.retry_backoff_ms * (attempt + 1)));
      }
      continue;
    }

    if (resp.status_code < 200 || resp.status_code >= 300) {
      std::string srv_msg, srv_type, srv_code;
      (void)parse_error_body(resp.body, srv_msg, srv_type, srv_code);
      const std::string code_lower = to_lower_copy(srv_code);
      const std::string body_lower = to_lower_copy(resp.body);
      out.status.state = map_error_state(resp.status_code, code_lower, body_lower, is_remote);
      out.error_code = srv_code;
      out.error_type = srv_type;
      out.error = build_http_error_message(
          resp.status_code, code_lower, srv_msg, cfg.api_key, is_remote);
      record_diag(out.status, out.transport_error, out.error);
      // Never auto-retry 429, 503, 404, 400, or 5xx on RemoteLanHost.
      return out;
    }

    const std::string content_type = to_lower_copy(resp.get_header("content-type"));
    const bool is_sse_response =
        content_type.find("text/event-stream") != std::string::npos;

    // Mid-stream SSE error event (Android emits data: {"error":{...}} without [DONE]).
    if (use_stream && stream_error_seen) {
      const std::string code_lower = to_lower_copy(stream_error_code);
      out.ok = false;
      out.stream_completed = false;
      out.partial = !streamed_text.empty();
      out.text = streamed_text;
      out.model_id = !cfg.model.empty()
                         ? cfg.model
                         : (!discovered_snap.empty() ? discovered_snap : streamed_model);
      out.prompt_tokens = streamed_prompt_tokens;
      out.completion_tokens = streamed_completion_tokens;
      out.total_tokens = streamed_total_tokens;
      out.usage_reported = streamed_usage_reported;
      out.finish_reason = streamed_finish_reason;
      out.error_code = stream_error_code;
      out.error_type = stream_error_type;
      out.status.state = map_error_state(500, code_lower, to_lower_copy(stream_error_message), true);
      const std::string safe_msg = redact_secret(stream_error_message, cfg.api_key);
      out.error = safe_msg.empty() ? "Mid-stream inference error" : safe_msg;
      out.status.message = out.error;
      record_diag(out.status, out.transport_error, out.error,
                  out.prompt_tokens, out.completion_tokens, out.total_tokens,
                  out.usage_reported, out.finish_reason);
      return out;
    }

    // Strict RemoteLanHost policy: SSE stream MUST terminate with data: [DONE].
    if (is_remote && use_stream && is_sse_response && !stream_done) {
      out.ok = false;
      out.stream_completed = false;
      out.partial = !streamed_text.empty();
      out.text = streamed_text;
      out.model_id = !cfg.model.empty()
                         ? cfg.model
                         : (!discovered_snap.empty() ? discovered_snap : streamed_model);
      out.prompt_tokens = streamed_prompt_tokens;
      out.completion_tokens = streamed_completion_tokens;
      out.total_tokens = streamed_total_tokens;
      out.usage_reported = streamed_usage_reported;
      out.finish_reason = streamed_finish_reason;
      out.transport_error = TransportErrorKind::ProtocolError;
      out.status.state = EndpointState::ServerError;
      out.error = "Incomplete SSE stream: missing [DONE] terminator";
      out.status.message = out.error;
      record_diag(out.status, out.transport_error, out.error,
                  out.prompt_tokens, out.completion_tokens, out.total_tokens,
                  out.usage_reported, out.finish_reason);
      return out;
    }

    // Streaming SSE response succeeded.
    if (use_stream && (!streamed_text.empty() || (is_remote && stream_done))) {
      const std::string resolved_model =
          !cfg.model.empty()
              ? cfg.model
              : (!discovered_snap.empty()
                     ? discovered_snap
                     : (!streamed_model.empty() ? streamed_model : "server-default"));
      out.ok = !streamed_text.empty();
      out.text = streamed_text;
      out.model_id = resolved_model;
      out.prompt_tokens = streamed_prompt_tokens;
      out.completion_tokens = streamed_completion_tokens;
      out.total_tokens = streamed_total_tokens;
      out.usage_reported = streamed_usage_reported;
      out.finish_reason = streamed_finish_reason;
      out.stream_completed = stream_done;
      out.partial = !stream_done && !streamed_text.empty();
      if (out.ok) {
        out.status.state = EndpointState::Connected;
        out.status.active_model = out.model_id;
        out.status.message = stream_done ? "Stream completed" : "Stream ended";
      } else {
        out.status.state = EndpointState::ModelUnavailable;
        out.error = "SSE stream ended without any content tokens";
        out.status.message = out.error;
      }
      record_diag(out.status, out.transport_error, out.error,
                  out.prompt_tokens, out.completion_tokens, out.total_tokens,
                  out.usage_reported, out.finish_reason);
      return out;
    }

    if (use_stream && is_sse_response && streamed_text.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "SSE stream ended without any content tokens";
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    // Standard JSON completion fallback (also handles servers that ignore stream:true).
    const auto parsed = json::parse(resp.body);
    if (!parsed.ok || !parsed.value.is_object()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.transport_error = TransportErrorKind::ProtocolError;
      out.error = is_sse_response ? "Malformed SSE response from inference server"
                                  : "Malformed JSON response from inference server";
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    std::string srv_msg, srv_type, srv_code;
    if (parse_error_envelope(parsed.value, srv_msg, srv_type, srv_code)) {
      const std::string code_lower = to_lower_copy(srv_code);
      out.status.state = map_error_state(500, code_lower, to_lower_copy(srv_msg), is_remote);
      out.error_code = srv_code;
      out.error_type = srv_type;
      out.error = redact_secret(
          srv_msg.empty() ? "Server returned error object" : srv_msg, cfg.api_key);
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    const auto* choices = parsed.value.get("choices");
    if (!choices || !choices->is_array() || choices->arr_val.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "Server returned no completion choices";
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    const auto& first = choices->arr_val.front();
    std::string text;
    if (const auto* msg = first.get("message"); msg && msg->is_object()) {
      text = msg->get_string("content");
    }
    if (text.empty()) text = first.get_string("text");
    if (is_remote && !text.empty()) {
      ThinkBlockFilter f;
      std::string filtered;
      f.feed(text, filtered);
      f.finish(filtered);
      text = std::move(filtered);
    }

    if (text.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "Server returned empty completion text";
      record_diag(out.status, out.transport_error, out.error);
      return out;
    }

    const std::string json_model = parsed.value.get_string("model");
    const std::string resolved_model =
        !cfg.model.empty()
            ? cfg.model
            : (!discovered_snap.empty()
                   ? discovered_snap
                   : (!json_model.empty() ? json_model : "server-default"));
    (void)extract_usage_tokens(parsed.value, &out.prompt_tokens, &out.completion_tokens,
                               &out.total_tokens, &out.usage_reported);
    out.finish_reason = first.get_string("finish_reason");
    if (request.on_delta) request.on_delta(text);
    out.ok = true;
    out.stream_completed = true;
    out.text = text;
    out.model_id = resolved_model;
    out.status.state = EndpointState::Connected;
    out.status.active_model = out.model_id;
    out.status.message = "Response received";
    record_diag(out.status, out.transport_error, "",
                out.prompt_tokens, out.completion_tokens, out.total_tokens,
                out.usage_reported, out.finish_reason);
    return out;
  }

  return out;
}

}  // namespace orbit
