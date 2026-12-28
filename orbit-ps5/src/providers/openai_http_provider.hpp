#pragma once

#include <string>

#include "providers/http_transport.hpp"
#include "providers/inference_provider.hpp"

namespace orbit {

// OpenAI-compatible LAN HTTP provider (initially targeting PocketPal on OnePlus phone,
// without hardcoding any model ID — works with Qwen3-1.7B or any loaded model).
class OpenAiHttpProvider : public IInferenceProvider {
 public:
  OpenAiHttpProvider(IHttpTransport& transport, ProviderConfig config);

  const char* id() const override { return "openai-http"; }
  const char* display_name() const override { return "OpenAI-Compatible LAN HTTP"; }

  const ProviderConfig& config() const { return config_; }
  void update_config(const ProviderConfig& config);

  const std::string& discovered_model() const { return discovered_model_; }
  std::string active_model() const {
    return !config_.model.empty() ? config_.model : discovered_model_;
  }

  // Explicit capability gate: only true when runtime metadata confirms a
  // compatible multimodal projector (mmproj) is loaded on the server.
  void set_vision_supported(bool supported) { vision_supported_ = supported; }
  bool vision_supported() const { return vision_supported_; }

  // Checks GET <path_prefix>/models, parses available model IDs, and returns honest state:
  // Connected, ModelUnavailable, AuthFailed, or Disconnected.
  EndpointStatus probe() override;

  // Sends POST <path_prefix>/chat/completions with retry/backoff, optional Bearer auth,
  // optional multimodal image_url blocks (trailing user turn only), and optional SSE streaming.
  InferenceResponse complete(const InferenceRequest& request) override;

 private:
  IHttpTransport& transport_;
  ProviderConfig config_;
  std::string discovered_model_;
  bool vision_supported_ = false;

  std::string normalized_path(const char* suffix) const;
  std::vector<std::pair<std::string, std::string>> build_headers(bool accept_sse) const;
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
