#pragma once

#include <string>

#include "providers/inference_provider.hpp"

namespace orbit {

// Reserved modular contract for a future on-console PS5 llama.cpp backend.
// Intentionally returns ModelUnavailable until a verified PS5 llama.cpp build,
// RAM budget, and GGUF model path are validated on firmware 14.42 hardware.
class LlamaCppFutureProvider : public IInferenceProvider {
 public:
  explicit LlamaCppFutureProvider(std::string gguf_model_path = "")
      : gguf_model_path_(std::move(gguf_model_path)) {}

  const char* id() const override { return "ps5-llamacpp-future"; }
  const char* display_name() const override { return "Local PS5 llama.cpp (Future)"; }

  EndpointStatus probe() override {
    EndpointStatus s;
    s.state = EndpointState::ModelUnavailable;
    s.message = "Not yet implemented: requires verified PS5 llama.cpp cross-build on firmware 14.42";
    return s;
  }

  InferenceResponse complete(const InferenceRequest&) override {
    InferenceResponse r;
    r.provider_id = id();
    r.status = probe();
    r.error = r.status.message;
    return r;
  }

 private:
  std::string gguf_model_path_;
};

}  // namespace orbit
