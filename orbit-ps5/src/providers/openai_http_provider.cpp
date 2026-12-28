#include "providers/openai_http_provider.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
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

}  // namespace

OpenAiHttpProvider::OpenAiHttpProvider(IHttpTransport& transport, ProviderConfig config)
    : transport_(transport), config_(std::move(config)) {}

void OpenAiHttpProvider::update_config(const ProviderConfig& config) {
  const bool endpoint_changed = config.host != config_.host ||
                                config.port != config_.port ||
                                config.path_prefix != config_.path_prefix;
  if (endpoint_changed || !config.model.empty()) {
    discovered_model_.clear();
  }
  config_ = config;
}

std::string OpenAiHttpProvider::normalized_path(const char* suffix) const {
  std::string prefix = config_.path_prefix.empty() ? "/v1" : config_.path_prefix;
  if (prefix.front() != '/') prefix.insert(prefix.begin(), '/');
  while (prefix.size() > 1 && prefix.back() == '/') prefix.pop_back();
  return prefix + suffix;
}

std::vector<std::pair<std::string, std::string>> OpenAiHttpProvider::build_headers(
    bool accept_sse) const {
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/json"},
      {"Accept", accept_sse ? "text/event-stream, application/json" : "application/json"},
  };
  if (!config_.api_key.empty()) {
    headers.emplace_back("Authorization", "Bearer " + config_.api_key);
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

bool extract_usage_tokens(const json::Value& root,
                          std::uint64_t* prompt_tokens_out,
                          std::uint64_t* completion_tokens_out,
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
  if (any && usage_reported_out) *usage_reported_out = true;
  return any;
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
  std::string payload = line.substr(5);
  while (!payload.empty() && payload.front() == ' ') payload.erase(payload.begin());
  if (payload == "[DONE]") {
    done_out = true;
    return true;
  }
  const auto parsed = json::parse(payload);
  if (!parsed.ok || !parsed.value.is_object()) return false;
  if (model_out) {
    *model_out = parsed.value.get_string("model");
  }
  (void)extract_usage_tokens(parsed.value, prompt_tokens_out, completion_tokens_out,
                             usage_reported_out);
  const auto* choices = parsed.value.get("choices");
  if (!choices || !choices->is_array() || choices->arr_val.empty()) return false;
  const auto& first = choices->arr_val.front();
  if (!first.is_object()) return false;
  if (const auto* delta = first.get("delta"); delta && delta->is_object()) {
    delta_out = delta->get_string("content");
    return !delta_out.empty();
  }
  delta_out = first.get_string("text");
  return !delta_out.empty();
}

EndpointStatus OpenAiHttpProvider::probe() {
  EndpointStatus status;
  if (config_.host.empty() || config_.port == 0) {
    status.state = EndpointState::Disconnected;
    status.message = "Invalid LAN host or port configuration";
    return status;
  }

  HttpRequest req;
  req.method = "GET";
  req.host = config_.host;
  req.port = config_.port;
  req.path = normalized_path("/models");
  req.headers = build_headers(false);
  req.connect_timeout_ms = config_.connect_timeout_ms;
  req.read_timeout_ms = config_.connect_timeout_ms;

  const HttpResponse resp = transport_.execute(req);
  status.http_status = resp.status_code;
  status.latency_ms = resp.latency_ms;

  if (!resp.transport_ok) {
    if (config_.model.empty()) discovered_model_.clear();
    status.state = EndpointState::Disconnected;
    status.message = resp.error.empty() ? "Server unreachable" : resp.error;
    return status;
  }

  if (resp.status_code == 401 || resp.status_code == 403) {
    if (config_.model.empty()) discovered_model_.clear();
    status.state = EndpointState::AuthFailed;
    status.message = config_.api_key.empty()
                         ? "Server requires API-key authentication"
                         : "API key rejected by server";
    return status;
  }

  if (resp.status_code < 200 || resp.status_code >= 300) {
    if (config_.model.empty()) discovered_model_.clear();
    status.state = EndpointState::Disconnected;
    status.message = "Unexpected HTTP status on /models: " + std::to_string(resp.status_code);
    return status;
  }

  status.available_models = parse_models_json(resp.body);
  if (status.available_models.empty()) {
    if (config_.model.empty()) discovered_model_.clear();
    status.state = EndpointState::ModelUnavailable;
    status.message = "Server responded, but no loaded model IDs were returned";
    return status;
  }

  if (!config_.model.empty()) {
    if (std::find(status.available_models.begin(), status.available_models.end(), config_.model) ==
        status.available_models.end()) {
      status.state = EndpointState::ModelUnavailable;
      status.message = "Configured model '" + config_.model + "' is not loaded on server";
      return status;
    }
    discovered_model_.clear();
    status.active_model = config_.model;
  } else {
    discovered_model_ = status.available_models.front();
    status.active_model = discovered_model_;
  }

  status.state = EndpointState::Connected;
  status.message = "Connected to " + config_.host + ":" + std::to_string(config_.port);
  return status;
}

InferenceResponse OpenAiHttpProvider::complete(const InferenceRequest& request) {
  InferenceResponse out;
  out.provider_id = id();

  if (config_.host.empty() || config_.port == 0) {
    out.status.state = EndpointState::Disconnected;
    out.error = "Invalid LAN host or port configuration";
    return out;
  }

  const bool has_images = !request.images.empty();
  if (has_images && !vision_supported_) {
    out.status.state = EndpointState::ModelUnavailable;
    out.error =
        "Multimodal input unavailable: no compatible vision model/projector (mmproj) is loaded";
    return out;
  }
  if (request.cancel_flag && request.cancel_flag->load()) {
    out.status.state = EndpointState::Disconnected;
    out.error = "Request cancelled";
    return out;
  }

  const std::string chosen_model = active_model();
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

  std::map<std::string, json::Value> body_obj = {
      {"messages", json::Value::make_array(std::move(msg_arr))},
      {"temperature", json::Value::make_number(config_.temperature)},
      {"max_tokens", json::Value::make_number(static_cast<double>(config_.max_tokens))},
      {"stream", json::Value::make_bool(config_.stream)},
  };
  if (!chosen_model.empty()) {
    body_obj["model"] = json::Value::make_string(chosen_model);
  }
  const std::string request_body = json::stringify(json::Value::make_object(std::move(body_obj)));

  const int attempts = std::max(1, config_.max_retries + 1);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (request.cancel_flag && request.cancel_flag->load()) {
      out.status.state = EndpointState::Disconnected;
      out.error = "Request cancelled";
      return out;
    }
    std::string streamed_text;
    std::string streamed_model;
    bool stream_done = false;
    std::uint64_t streamed_prompt_tokens = 0;
    std::uint64_t streamed_completion_tokens = 0;
    bool streamed_usage_reported = false;

    HttpRequest req;
    req.method = "POST";
    req.host = config_.host;
    req.port = config_.port;
    req.path = normalized_path("/chat/completions");
    req.headers = build_headers(config_.stream);
    req.body = request_body;
    req.connect_timeout_ms = config_.connect_timeout_ms;
    req.read_timeout_ms = config_.read_timeout_ms;
    req.cancel_flag = request.cancel_flag;

    if (config_.stream) {
      req.on_line = [&](const std::string& line) {
        std::string delta;
        std::string chunk_model;
        bool done = false;
        const bool parsed_ok =
            parse_sse_delta(line, delta, done, &chunk_model, &streamed_prompt_tokens,
                            &streamed_completion_tokens, &streamed_usage_reported);
        if (streamed_model.empty() && !chunk_model.empty()) {
          streamed_model = chunk_model;
        }
        if (parsed_ok) {
          if (done) {
            stream_done = true;
          } else if (!delta.empty()) {
            streamed_text += delta;
            if (request.on_delta) request.on_delta(delta);
          }
        }
      };
    }

    const HttpResponse resp = transport_.execute(req);
    out.status.http_status = resp.status_code;
    out.status.latency_ms = resp.latency_ms;

    if (!resp.transport_ok) {
      out.status.state = EndpointState::Disconnected;
      out.error = resp.error.empty() ? "Connection failed" : resp.error;
      if (request.cancel_flag && request.cancel_flag->load()) {
        return out;  // Never retry a cancelled background request.
      }
      if (attempt + 1 < attempts) {
        if (config_.retry_backoff_ms > 0) {
          std::this_thread::sleep_for(
              std::chrono::milliseconds(config_.retry_backoff_ms * (attempt + 1)));
        }
        continue;
      }
      return out;
    }

    if (resp.status_code == 401 || resp.status_code == 403) {
      out.status.state = EndpointState::AuthFailed;
      out.error = "Authentication failed (HTTP " + std::to_string(resp.status_code) + ")";
      return out;  // Do not retry auth failures.
    }

    if (resp.status_code >= 500 && attempt + 1 < attempts) {
      out.status.state = EndpointState::Disconnected;
      out.error = "Server error (HTTP " + std::to_string(resp.status_code) + ")";
      if (config_.retry_backoff_ms > 0) {
        std::this_thread::sleep_for(
            std::chrono::milliseconds(config_.retry_backoff_ms * (attempt + 1)));
      }
      continue;
    }

    if (resp.status_code < 200 || resp.status_code >= 300) {
      const std::string lower = to_lower_copy(resp.body);
      const bool model_err = resp.status_code == 404 ||
                             (lower.find("model") != std::string::npos &&
                              (lower.find("not found") != std::string::npos ||
                               lower.find("not loaded") != std::string::npos ||
                               lower.find("unavailable") != std::string::npos));
      out.status.state =
          model_err ? EndpointState::ModelUnavailable : EndpointState::Disconnected;
      out.error = model_err
                      ? "Model unavailable (HTTP " + std::to_string(resp.status_code) + ")"
                      : "HTTP error " + std::to_string(resp.status_code);
      return out;
    }

    const std::string content_type = to_lower_copy(resp.get_header("content-type"));
    const bool is_sse_response =
        content_type.find("text/event-stream") != std::string::npos;

    // Streaming SSE response succeeded.
    if (config_.stream && !streamed_text.empty()) {
      const std::string resolved_model =
          !config_.model.empty()
              ? config_.model
              : (!discovered_model_.empty()
                     ? discovered_model_
                     : (!streamed_model.empty() ? streamed_model : "server-default"));
      out.ok = true;
      out.text = streamed_text;
      out.model_id = resolved_model;
      out.prompt_tokens = streamed_prompt_tokens;
      out.completion_tokens = streamed_completion_tokens;
      out.usage_reported = streamed_usage_reported;
      out.status.state = EndpointState::Connected;
      out.status.active_model = out.model_id;
      out.status.message = stream_done ? "Stream completed" : "Stream ended";
      return out;
    }

    if (config_.stream && is_sse_response && streamed_text.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "SSE stream ended without any content tokens";
      return out;
    }

    // Standard JSON completion fallback (also handles servers that ignore stream:true).
    const auto parsed = json::parse(resp.body);
    if (!parsed.ok || !parsed.value.is_object()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = is_sse_response ? "Malformed SSE response from inference server"
                                  : "Malformed JSON response from inference server";
      return out;
    }

    const auto* choices = parsed.value.get("choices");
    if (!choices || !choices->is_array() || choices->arr_val.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "Server returned no completion choices";
      return out;
    }

    const auto& first = choices->arr_val.front();
    std::string text;
    if (const auto* msg = first.get("message"); msg && msg->is_object()) {
      text = msg->get_string("content");
    }
    if (text.empty()) text = first.get_string("text");

    if (text.empty()) {
      out.status.state = EndpointState::ModelUnavailable;
      out.error = "Server returned empty completion text";
      return out;
    }

    const std::string json_model = parsed.value.get_string("model");
    const std::string resolved_model =
        !config_.model.empty()
            ? config_.model
            : (!discovered_model_.empty()
                   ? discovered_model_
                   : (!json_model.empty() ? json_model : "server-default"));
    (void)extract_usage_tokens(parsed.value, &out.prompt_tokens, &out.completion_tokens,
                               &out.usage_reported);
    if (request.on_delta) request.on_delta(text);
    out.ok = true;
    out.text = text;
    out.model_id = resolved_model;
    out.status.state = EndpointState::Connected;
    out.status.active_model = out.model_id;
    out.status.message = "Response received";
    return out;
  }

  return out;
}

}  // namespace orbit
