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
  void update_config(const ProviderConfig& config) { config_ = config; }

  // Checks GET <path_prefix>/models, parses available model IDs, and returns honest state:
  // Connected, ModelUnavailable, AuthFailed, or Disconnected.
  EndpointStatus probe() override;

  // Sends POST <path_prefix>/chat/completions with retry/backoff, optional Bearer auth,
  // and optional SSE streaming delta callback.
  InferenceResponse complete(const InferenceRequest& request) override;

 private:
  IHttpTransport& transport_;
  ProviderConfig config_;

  std::string normalized_path(const char* suffix) const;
  std::vector<std::pair<std::string, std::string>> build_headers(bool accept_sse) const;
  static std::vector<std::string> parse_models_json(const std::string& body);
  static bool parse_sse_delta(const std::string& line, std::string& delta_out, bool& done_out);
};

}  // namespace orbit
