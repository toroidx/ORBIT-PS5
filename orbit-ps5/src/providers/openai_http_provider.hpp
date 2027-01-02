#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "providers/http_transport.hpp"
#include "providers/inference_provider.hpp"

namespace orbit {

struct ModelDiscoveryResult {
  bool ok = false;  // True when HTTP 200 returned valid JSON (including empty data: []).
  EndpointStatus status;
  std::vector<std::string> models;
  std::string selected_model;
  std::string error_code;
  std::string error_type;
  std::string error;
  TransportErrorKind transport_error = TransportErrorKind::None;
};

struct HealthCheckResult {
  bool ok = false;
  int http_status = 0;
  std::int64_t latency_ms = -1;
  std::string server_status;
  std::string error;
  TransportErrorKind transport_error = TransportErrorKind::None;
};

struct ConnectionTestResult {
  bool ok = false;  // True only when GET /health succeeded AND GET /v1/models returned Connected.
  HealthCheckResult health;
  ModelDiscoveryResult discovery;
  EndpointStatus status;
  std::string selected_model;
  std::int64_t total_latency_ms = -1;
  std::string error_category = "none";
  std::string message;
};

// Safe diagnostics snapshot (never contains API keys, Authorization headers, or prompt content).
struct ProviderDiagnostics {
  std::string last_error_category = "none";
  std::string last_error_message;
  std::int64_t last_latency_ms = -1;
  int last_http_status = 0;
  std::uint64_t last_prompt_tokens = 0;
  std::uint64_t last_completion_tokens = 0;
  std::uint64_t last_total_tokens = 0;
  bool last_usage_reported = false;
  std::string last_finish_reason;
  bool request_in_flight = false;
};

// OpenAI-compatible LAN HTTP provider (supports both LocalPs5 loopback llama-server
// and RemoteLanHost Android Host API v0.3.0-m3 without hardcoding any model ID).
class OpenAiHttpProvider : public IInferenceProvider {
 public:
  OpenAiHttpProvider(IHttpTransport& transport, ProviderConfig config);

  const char* id() const override { return "openai-http"; }
  const char* display_name() const override { return "OpenAI-Compatible LAN HTTP"; }

  const ProviderConfig& config() const { return config_; }
  ProviderConfig config_snapshot() const;
  void update_config(const ProviderConfig& config);
  // Returns false without mutating configuration if a request is currently in flight.
  bool update_config_if_idle(const ProviderConfig& config);
  bool is_request_in_flight() const { return request_in_flight_.load(std::memory_order_acquire); }

  std::string discovered_model() const;
  std::string active_model() const;

  // Explicit capability gate: only true when runtime metadata confirms a
  // compatible multimodal projector (mmproj) is loaded on the server.
  void set_vision_supported(bool supported);
  bool vision_supported() const;

  // Checks GET /health (root endpoint, no Authorization header required).
  HealthCheckResult check_health();

  // Small optional model discovery helper using existing transport & Bearer auth.
  // Empty data: [] returns ok=true with status.state=ModelUnavailable (not a transport failure).
  ModelDiscoveryResult discover_models();

  // Full connectivity verification: checks GET /health first, then calls discover_models().
  // Never reports TCP connectivity alone as full API success.
  ConnectionTestResult test_connection();

  // Checks GET <path_prefix>/models, parses available model IDs, and returns honest state:
  // Connected, ModelUnavailable, AuthFailed, Busy, ServerError, ClientError, or Disconnected.
  EndpointStatus probe() override;

  // Sends POST <path_prefix>/chat/completions with Stage 2/3 reliability, optional Bearer auth,
  // Android-host compatibility fields for RemoteLanHost, <think> suppression for unexpected
  // remote reasoning blocks, optional multimodal image_url blocks, and SSE streaming.
  // NOTE: Remote cancellation (POST /v1/completions/cancel) is intentionally disabled while
  // remote_cancel_verified == false; only local cooperative cancel_flag is used.
  InferenceResponse complete(const InferenceRequest& request) override;

  ProviderDiagnostics diagnostics() const;

  // Utility helpers exposed for focused unit tests.
  static std::string redact_secret(const std::string& text, const std::string& secret);

 private:
  IHttpTransport& transport_;
  mutable std::mutex state_mu_;  // Protects config_, discovered_model_, vision_supported_, last_diag_.
  ProviderConfig config_;
  std::string discovered_model_;
  bool vision_supported_ = false;
  ProviderDiagnostics last_diag_;
  std::atomic<bool> request_in_flight_{false};

  static bool same_endpoint(const ProviderConfig& a, const ProviderConfig& b);
  static std::string normalized_path_for(const ProviderConfig& cfg, const char* suffix);
  static std::vector<std::pair<std::string, std::string>> build_headers_for(
      const ProviderConfig& cfg, bool accept_sse);
  static std::string classify_error_category(EndpointState state,
                                             TransportErrorKind transport_err,
                                             int http_status);
  void record_diag(const EndpointStatus& status,
                   TransportErrorKind transport_err,
                   const std::string& safe_error,
                   std::uint64_t prompt_tokens = 0,
                   std::uint64_t completion_tokens = 0,
                   std::uint64_t total_tokens = 0,
                   bool usage_reported = false,
                   const std::string& finish_reason = {});
  static std::vector<std::string> parse_models_json(const std::string& body);
  static bool parse_sse_delta(const std::string& line,
                              std::string& delta_out,
                              bool& done_out,
                              std::string* model_out = nullptr,
                              std::uint64_t* prompt_tokens_out = nullptr,
                              std::uint64_t* completion_tokens_out = nullptr,
                              bool* usage_reported_out = nullptr);
};

}  // namespace orbit
