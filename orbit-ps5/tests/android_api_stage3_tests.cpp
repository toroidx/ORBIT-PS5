#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/json_min.hpp"
#include "providers/http_transport.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace {

using namespace orbit;

struct FakeHttpTransport : IHttpTransport {
  std::function<HttpResponse(const HttpRequest&)> handler;
  int call_count = 0;
  std::vector<HttpRequest> requests;
  std::mutex mu;

  HttpResponse execute(const HttpRequest& req) override {
    {
      std::lock_guard<std::mutex> lock(mu);
      ++call_count;
      requests.push_back(req);
    }
    return handler(req);
  }
};

void emit_sse_lines(const HttpRequest& req, const std::vector<std::string>& lines) {
  if (!req.on_line) return;
  for (const auto& line : lines) {
    req.on_line(line);
  }
}

ProviderConfig make_remote_config(const std::string& api_key = "test-secret-key-99") {
  ProviderConfig cfg;
  cfg.host = "192.168.1.42";
  cfg.port = 8080;
  cfg.path_prefix = "/v1";
  cfg.api_key = api_key;
  cfg.target_mode = ProviderTargetMode::RemoteLanHost;
  cfg.stream = false;  // Should still force stream=true for RemoteLanHost.
  cfg.max_tokens = 8192;  // Should be clamped to 4096 for RemoteLanHost.
  cfg.max_retries = 2;
  cfg.retry_backoff_ms = 0;
  return cfg;
}

InferenceRequest make_simple_request(const std::string& user_text = "Hello") {
  InferenceRequest req;
  req.system_prompt = "You are ORBIT.";
  ChatMessage msg;
  msg.role = MessageRole::User;
  msg.content = user_text;
  req.messages.push_back(msg);
  return req;
}

// ============================================================
// A. REQUEST COMPATIBILITY
// ============================================================

void test_remote_request_fields_and_clamping() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"ok"}}]})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  ProviderConfig cfg = make_remote_config();
  cfg.model = "qwen3-4b-instruct";
  cfg.has_top_p = true;
  cfg.top_p = 0.85;
  cfg.has_repeat_penalty = true;
  cfg.repeat_penalty = 1.12;
  cfg.stop_sequences = {"<|end|>", "USER:"};
  cfg.send_enable_thinking_false = true;

  OpenAiHttpProvider provider(transport, cfg);
  InferenceRequest req;
  req.system_prompt = "System first";
  req.messages.push_back(ChatMessage{"1", MessageRole::User, "First", 0, "", "", false, ""});
  req.messages.push_back(ChatMessage{"2", MessageRole::Assistant, "Reply", 0, "", "", false, ""});
  req.messages.push_back(ChatMessage{"3", MessageRole::User, "Second", 0, "", "", false, ""});

  const InferenceResponse resp = provider.complete(req);
  assert(resp.ok);
  assert(transport.call_count == 1);

  const auto& http = transport.requests.front();
  assert(http.method == "POST");
  assert(http.path == "/v1/chat/completions");

  const auto parsed = json::parse(http.body);
  assert(parsed.ok && parsed.value.is_object());
  const auto& root = parsed.value;

  // Must force stream=true and emit enable_thinking=false.
  const auto* stream_v = root.get("stream");
  assert(stream_v && stream_v->is_bool() && stream_v->bool_val == true);
  const auto* think_v = root.get("enable_thinking");
  assert(think_v && think_v->is_bool() && think_v->bool_val == false);

  // max_tokens clamped to 4096; never emit max_completion_tokens.
  const auto* max_tok_v = root.get("max_tokens");
  assert(max_tok_v && max_tok_v->is_number() && static_cast<int>(max_tok_v->num_val) == 4096);
  assert(root.get("max_completion_tokens") == nullptr);

  // Optional fields forwarded cleanly.
  assert(root.get_string("model") == "qwen3-4b-instruct");
  const auto* top_p_v = root.get("top_p");
  assert(top_p_v && top_p_v->is_number() && top_p_v->num_val > 0.84 && top_p_v->num_val < 0.86);
  const auto* rp_v = root.get("repeat_penalty");
  assert(rp_v && rp_v->is_number() && rp_v->num_val > 1.11 && rp_v->num_val < 1.13);

  // stop must be a JSON array of strings, never a bare string.
  const auto* stop_v = root.get("stop");
  assert(stop_v && stop_v->is_array() && stop_v->arr_val.size() == 2);
  assert(stop_v->arr_val[0].is_string() && stop_v->arr_val[0].str_val == "<|end|>");
  assert(stop_v->arr_val[1].is_string() && stop_v->arr_val[1].str_val == "USER:");

  // Preserve message ordering: system -> user -> assistant -> user.
  const auto* msgs = root.get("messages");
  assert(msgs && msgs->is_array() && msgs->arr_val.size() == 4);
  assert(msgs->arr_val[0].get_string("role") == "system");
  assert(msgs->arr_val[0].get_string("content") == "System first");
  assert(msgs->arr_val[1].get_string("role") == "user");
  assert(msgs->arr_val[1].get_string("content") == "First");
  assert(msgs->arr_val[2].get_string("role") == "assistant");
  assert(msgs->arr_val[2].get_string("content") == "Reply");
  assert(msgs->arr_val[3].get_string("role") == "user");
  assert(msgs->arr_val[3].get_string("content") == "Second");

  // Confirm Authorization Bearer header present.
  bool saw_auth = false;
  for (const auto& h : http.headers) {
    if (h.first == "Authorization" && h.second == "Bearer test-secret-key-99") saw_auth = true;
  }
  assert(saw_auth);
}

void test_local_ps5_request_preserved() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest&) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "application/json");
    resp.body = R"({"model":"local-model","choices":[{"index":0,"message":{"role":"assistant","content":"<think>keep</think>Local ok"}}]})";
    return resp;
  };

  ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8080;
  cfg.target_mode = ProviderTargetMode::LocalPs5;
  cfg.stream = false;
  cfg.max_tokens = 6000;
  cfg.connect_timeout_ms = 3500;
  cfg.read_timeout_ms = 25000;

  OpenAiHttpProvider provider(transport, cfg);
  const InferenceResponse resp = provider.complete(make_simple_request());
  assert(resp.ok);
  // LocalPs5 must NOT strip <think> blocks.
  assert(resp.text == "<think>keep</think>Local ok");

  const auto& http = transport.requests.front();
  const auto parsed = json::parse(http.body);
  assert(parsed.ok && parsed.value.is_object());
  const auto& root = parsed.value;
  // LocalPs5 keeps stream=false, omits enable_thinking, keeps max_tokens=6000.
  assert(root.get("stream")->bool_val == false);
  assert(root.get("enable_thinking") == nullptr);
  assert(static_cast<int>(root.get("max_tokens")->num_val) == 6000);
  // LocalPs5 preserves configured timeouts.
  assert(http.connect_timeout_ms == 3500);
  assert(http.read_timeout_ms == 25000);
}

// ============================================================
// B. SSE RESPONSE COMPATIBILITY
// ============================================================

void test_sse_immediate_content_no_role_and_usage() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream; charset=utf-8");
    emit_sse_lines(req, {
        ": ignore keepalive comment",
        R"(data: {"id":"c1","model":"android-cpu","choices":[{"index":0,"delta":{"content":"Hel"}}]})",
        "",
        R"(data: {"id":"c1","model":"android-cpu","choices":[{"index":0,"delta":{"content":"lo "}}]})",
        "",
        R"(data: {"id":"c1","model":"android-cpu","choices":[{"index":0,"text":"world!"}]})",
        "",
        R"(data: {"id":"c1","model":"android-cpu","choices":[{"index":0,"delta":{},"finish_reason":"stop"}],"usage":{"prompt_tokens":14,"completion_tokens":3,"total_tokens":17}})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  std::string streamed;
  InferenceRequest req = make_simple_request();
  req.on_delta = [&](const std::string& d) { streamed += d; };

  const InferenceResponse resp = provider.complete(req);
  assert(resp.ok);
  assert(resp.stream_completed);
  assert(!resp.partial);
  assert(resp.text == "Hello world!");
  assert(streamed == "Hello world!");
  assert(resp.model_id == "android-cpu");
  assert(resp.finish_reason == "stop");
  assert(resp.usage_reported);
  assert(resp.prompt_tokens == 14);
  assert(resp.completion_tokens == 3);
  assert(resp.total_tokens == 17);
}

void test_sse_mid_stream_error_preserves_partial_and_never_appends_error() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"Part one "}}]})",
        "",
        R"(data: {"choices":[{"index":0,"delta":{"content":"part two"}}]})",
        "",
        R"(data: {"error":{"message":"engine crashed with Bearer test-secret-key-99","type":"server_error","code":"inference_error"}})",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  std::string streamed;
  InferenceRequest req = make_simple_request();
  req.on_delta = [&](const std::string& d) { streamed += d; };

  const InferenceResponse resp = provider.complete(req);
  assert(!resp.ok);
  assert(!resp.stream_completed);
  assert(resp.partial);
  assert(resp.text == "Part one part two");
  assert(streamed == "Part one part two");
  assert(resp.text.find("engine crashed") == std::string::npos);
  assert(resp.error_code == "inference_error");
  assert(resp.error_type == "server_error");
  assert(resp.status.state == EndpointState::ServerError);
  assert(resp.error.find("test-secret-key-99") == std::string::npos);
  assert(resp.error.find("[REDACTED]") != std::string::npos);
  assert(transport.call_count == 1);  // Never auto-retry mid-stream error.
}

void test_sse_missing_done_is_incomplete_for_remote() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"Truncated reply"}}]})",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  const InferenceResponse resp = provider.complete(make_simple_request());
  assert(!resp.ok);
  assert(!resp.stream_completed);
  assert(resp.partial);
  assert(resp.text == "Truncated reply");
  assert(resp.transport_error == TransportErrorKind::ProtocolError);
  assert(resp.status.state == EndpointState::ServerError);
}

// ============================================================
// C. THINKING BLOCK SUPPRESSION
// ============================================================

void test_remote_think_block_suppression_fragmented_and_unterminated() {
  // 1) Normal + fragmented tags across byte-by-byte deltas.
  {
    FakeHttpTransport transport;
    const std::string raw = "Alpha <think>hidden reasoning</think> Beta <th<think>secret</think>!";
    transport.handler = [&](const HttpRequest& req) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.headers.emplace_back("content-type", "text/event-stream");
      for (char ch : raw) {
        std::string s(1, ch);
        emit_sse_lines(req, {
            R"(data: {"choices":[{"index":0,"delta":{"content":")" + s + R"("}}]})",
            "",
        });
      }
      emit_sse_lines(req, {"data: [DONE]", ""});
      return resp;
    };

    OpenAiHttpProvider provider(transport, make_remote_config());
    std::string streamed;
    InferenceRequest req = make_simple_request();
    req.on_delta = [&](const std::string& d) { streamed += d; };
    const InferenceResponse resp = provider.complete(req);
    assert(resp.ok);
    assert(resp.text == "Alpha  Beta <th!");
    assert(streamed == "Alpha  Beta <th!");
  }

  // 2) Unterminated <think> drops everything from <think> to EOF.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest& req) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.headers.emplace_back("content-type", "text/event-stream");
      emit_sse_lines(req, {
          R"(data: {"choices":[{"index":0,"delta":{"content":"Visible "}}]})",
          "",
          R"(data: {"choices":[{"index":0,"delta":{"content":"<thi"}}]})",
          "",
          R"(data: {"choices":[{"index":0,"delta":{"content":"nk>never closed"}}]})",
          "",
          "data: [DONE]",
          "",
      });
      return resp;
    };

    OpenAiHttpProvider provider(transport, make_remote_config());
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(resp.ok);
    assert(resp.text == "Visible ");
  }

  // 3) Ordinary text with angle brackets and trailing partial "<th" is preserved verbatim.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest& req) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.headers.emplace_back("content-type", "text/event-stream");
      emit_sse_lines(req, {
          R"(data: {"choices":[{"index":0,"delta":{"content":"<text>ok</text> and <th"}}]})",
          "",
          "data: [DONE]",
          "",
      });
      return resp;
    };

    OpenAiHttpProvider provider(transport, make_remote_config());
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(resp.ok);
    assert(resp.text == "<text>ok</text> and <th");
  }
}

// ============================================================
// D. HTTP ERROR MAPPING, NO AUTO-RETRY, REDACTION, SINGLE-FLIGHT
// ============================================================

void test_remote_http_error_mapping_and_no_retry() {
  struct Case {
    int status;
    std::string code;
    std::string type;
    std::string message;
    EndpointState expected_state;
    const char* must_contain;
  };

  const std::vector<Case> cases = {
      {400, "vision_unavailable", "invalid_request_error", "no mmproj loaded",
       EndpointState::ClientError, "vision_unavailable"},
      {401, "invalid_api_key", "authentication_error", "bad key test-secret-key-99",
       EndpointState::AuthFailed, "Authentication failed"},
      {404, "model_not_found", "invalid_request_error", "missing model foo",
       EndpointState::ModelUnavailable, "missing model foo"},
      {429, "slot_busy", "rate_limit_error", "single slot occupied",
       EndpointState::Busy, "slot busy"},
      {503, "model_not_loaded", "service_unavailable", "load a GGUF first",
       EndpointState::ModelUnavailable, "not loaded"},
      {500, "inference_error", "server_error", "llama decode failed: Bearer leak-tok-123",
       EndpointState::ServerError, "Server error"},
  };

  for (const auto& tc : cases) {
    FakeHttpTransport transport;
    transport.handler = [&](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = tc.status;
      resp.headers.emplace_back("content-type", "application/json");
      resp.body = R"({"error":{"message":")" + tc.message + R"(","type":")" + tc.type +
                  R"(","code":")" + tc.code + R"("}})";
      return resp;
    };

    OpenAiHttpProvider provider(transport, make_remote_config());
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(!resp.ok);
    assert(resp.status.state == tc.expected_state);
    assert(resp.error_code == tc.code);
    assert(resp.error.find(tc.must_contain) != std::string::npos);
    assert(resp.error.find("test-secret-key-99") == std::string::npos);
    assert(resp.error.find("leak-tok-123") == std::string::npos);
    assert(transport.call_count == 1);  // Never auto-retry any of 400/401/404/429/503/500.
  }

  // Direct redact_secret verification.
  assert(OpenAiHttpProvider::redact_secret("Authorization: Bearer abc123, key=abc123", "abc123") ==
         "Authorization: Bearer [REDACTED], key=[REDACTED]");
  assert(OpenAiHttpProvider::redact_secret("bearer OTHER_TOK;", "") ==
         "bearer [REDACTED];");
}

void test_remote_single_request_guard() {
  FakeHttpTransport transport;
  std::mutex mu;
  std::condition_variable cv;
  bool entered = false;
  bool release = false;

  transport.handler = [&](const HttpRequest& req) {
    {
      std::lock_guard<std::mutex> lock(mu);
      entered = true;
    }
    cv.notify_all();
    {
      std::unique_lock<std::mutex> lock(mu);
      cv.wait(lock, [&]() { return release; });
    }
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"done"}}]})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  InferenceResponse first_resp;
  std::thread t([&]() { first_resp = provider.complete(make_simple_request("one")); });

  {
    std::unique_lock<std::mutex> lock(mu);
    cv.wait(lock, [&]() { return entered; });
  }

  // Second concurrent call on RemoteLanHost must immediately fail with Busy.
  const InferenceResponse second_resp = provider.complete(make_simple_request("two"));
  assert(!second_resp.ok);
  assert(second_resp.status.state == EndpointState::Busy);
  assert(second_resp.error_code == "slot_busy");
  assert(second_resp.transport_error == TransportErrorKind::Busy);

  {
    std::lock_guard<std::mutex> lock(mu);
    release = true;
  }
  cv.notify_all();
  t.join();

  assert(first_resp.ok);
  assert(first_resp.text == "done");
  assert(transport.call_count == 1);
}

// ============================================================
// E. MODEL DISCOVERY
// ============================================================

void test_model_discovery_cases() {
  // 1) Valid 1-model response.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest& req) {
      assert(req.method == "GET");
      assert(req.path == "/v1/models");
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.body = R"({"object":"list","data":[{"id":"qwen3-4b-q4km","object":"model"}]})";
      return resp;
    };
    OpenAiHttpProvider provider(transport, make_remote_config());
    const ModelDiscoveryResult res = provider.discover_models();
    assert(res.ok);
    assert(res.models.size() == 1);
    assert(res.models[0] == "qwen3-4b-q4km");
    assert(res.selected_model == "qwen3-4b-q4km");
    assert(res.status.state == EndpointState::Connected);
  }

  // 2) Empty data: [] must NOT be treated as a transport failure.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.body = R"({"object":"list","data":[]})";
      return resp;
    };
    OpenAiHttpProvider provider(transport, make_remote_config());
    const ModelDiscoveryResult res = provider.discover_models();
    assert(res.ok);
    assert(res.models.empty());
    assert(res.transport_error == TransportErrorKind::None);
    assert(res.status.state == EndpointState::ModelUnavailable);
  }

  // 3) Invalid JSON -> ok=false, ProtocolError.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.body = "not-json{{{";
      return resp;
    };
    OpenAiHttpProvider provider(transport, make_remote_config());
    const ModelDiscoveryResult res = provider.discover_models();
    assert(!res.ok);
    assert(res.transport_error == TransportErrorKind::ProtocolError);
    assert(res.status.state == EndpointState::ModelUnavailable);
  }

  // 4) Auth failure -> ok=false, AuthFailed.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 401;
      resp.body = R"({"error":{"message":"bad key","code":"invalid_api_key"}})";
      return resp;
    };
    OpenAiHttpProvider provider(transport, make_remote_config());
    const ModelDiscoveryResult res = provider.discover_models();
    assert(!res.ok);
    assert(res.status.state == EndpointState::AuthFailed);
    assert(res.error_code == "invalid_api_key");
  }

  // 5) Configured model override preserved when listed (and flagged when absent).
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.body = R"({"object":"list","data":[{"id":"model-a"},{"id":"model-b"}]})";
      return resp;
    };
    ProviderConfig cfg = make_remote_config();
    cfg.model = "model-b";
    OpenAiHttpProvider provider(transport, cfg);
    const ModelDiscoveryResult found = provider.discover_models();
    assert(found.ok && found.selected_model == "model-b");
    assert(found.status.state == EndpointState::Connected);

    cfg.model = "missing-model";
    provider.update_config(cfg);
    const ModelDiscoveryResult missing = provider.discover_models();
    assert(missing.ok && missing.selected_model.empty());
    assert(missing.status.state == EndpointState::ModelUnavailable);
  }
}

// ============================================================
// F. TIMEOUTS, CANCELLATION & TRANSPORT ERROR KINDS
// ============================================================

void test_remote_timeouts_and_no_cancel_endpoint() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    assert(req.path != "/v1/completions/cancel");
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"ok"}}]})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  ProviderConfig cfg = make_remote_config();
  // Leave Stage 2/3 timeouts at 0 so RemoteLanHost defaults apply.
  cfg.connect_timeout_ms = 0;
  cfg.write_timeout_ms = 0;
  cfg.header_timeout_ms = 0;
  cfg.stream_idle_timeout_ms = 0;
  assert(!cfg.remote_cancel_verified);

  OpenAiHttpProvider provider(transport, cfg);
  auto cancel = std::make_shared<std::atomic<bool>>(false);
  InferenceRequest req = make_simple_request();
  req.cancel_flag = cancel;

  const InferenceResponse ok_resp = provider.complete(req);
  assert(ok_resp.ok);
  assert(transport.call_count == 1);
  const auto& http = transport.requests.front();
  assert(http.connect_timeout_ms == 8000);
  assert(http.write_timeout_ms == 8000);
  assert(http.header_timeout_ms == 90000);
  assert(http.stream_idle_timeout_ms == 40000);

  // Local cooperative cancel prevents sending any HTTP request (and never calls /cancel).
  cancel->store(true);
  const InferenceResponse cancelled = provider.complete(req);
  assert(!cancelled.ok);
  assert(cancelled.transport_error == TransportErrorKind::Cancelled);
  assert(transport.call_count == 1);
}

void test_posix_transport_error_kinds() {
  PosixHttpTransport transport;

  // Invalid host/port.
  HttpRequest bad_req;
  bad_req.host = "";
  bad_req.port = 0;
  const HttpResponse bad_resp = transport.execute(bad_req);
  assert(!bad_resp.transport_ok);
  assert(bad_resp.error_kind == TransportErrorKind::InvalidRequest);

  // Pre-cancelled request.
  HttpRequest cancel_req;
  cancel_req.host = "127.0.0.1";
  cancel_req.port = 8080;
  cancel_req.cancel_flag = std::make_shared<std::atomic<bool>>(true);
  const HttpResponse cancel_resp = transport.execute(cancel_req);
  assert(!cancel_resp.transport_ok);
  assert(cancel_resp.error_kind == TransportErrorKind::Cancelled);
}

void test_local_ps5_eof_without_done_preserved() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"Local EOF ok"}}]})",
        "",
    });
    return resp;
  };

  ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8080;
  cfg.target_mode = ProviderTargetMode::LocalPs5;
  cfg.stream = true;

  OpenAiHttpProvider provider(transport, cfg);
  const InferenceResponse resp = provider.complete(make_simple_request());
  assert(resp.ok);
  assert(resp.text == "Local EOF ok");
  assert(!resp.stream_completed);
  assert(resp.partial);
}

void test_sse_multiline_data_and_back_to_back_events() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        // Multiline JSON split across consecutive data: lines terminated by blank line.
        R"(data: {"choices":[{"index":0,"delta":)",
        R"(data: {"content":"Split "}}]})",
        "",
        // Back-to-back standalone events without blank line separator.
        R"(data: {"choices":[{"index":0,"delta":{"content":"and joined"}}]})",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  const InferenceResponse resp = provider.complete(make_simple_request());
  assert(resp.ok);
  assert(resp.stream_completed);
  assert(resp.text == "Split and joined");
}

void test_http_403_and_retry_boundaries() {
  // 1) 403 maps to AuthFailed without retrying.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest&) {
      HttpResponse resp;
      resp.transport_ok = true;
      resp.status_code = 403;
      resp.body = R"({"error":{"message":"forbidden test-secret-key-99","code":"invalid_api_key"}})";
      return resp;
    };
    OpenAiHttpProvider provider(transport, make_remote_config());
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(!resp.ok);
    assert(resp.status.state == EndpointState::AuthFailed);
    assert(resp.error.find("test-secret-key-99") == std::string::npos);
    assert(transport.call_count == 1);
  }

  // 2) Pre-stream ConnectTimeout retries safely on RemoteLanHost.
  {
    FakeHttpTransport transport;
    transport.handler = [&](const HttpRequest& req) {
      HttpResponse resp;
      if (transport.call_count == 1) {
        resp.transport_ok = false;
        resp.error_kind = TransportErrorKind::ConnectTimeout;
        resp.error = "Connection timed out";
        return resp;
      }
      resp.transport_ok = true;
      resp.status_code = 200;
      resp.headers.emplace_back("content-type", "text/event-stream");
      emit_sse_lines(req, {
          R"(data: {"choices":[{"index":0,"delta":{"content":"recovered"}}]})",
          "",
          "data: [DONE]",
          "",
      });
      return resp;
    };
    ProviderConfig cfg = make_remote_config();
    cfg.max_retries = 1;
    cfg.retry_backoff_ms = 0;
    OpenAiHttpProvider provider(transport, cfg);
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(resp.ok);
    assert(resp.text == "recovered");
    assert(transport.call_count == 2);
  }

  // 3) Mid-stream transport failure after partial bytes preserves text and never retries.
  {
    FakeHttpTransport transport;
    transport.handler = [](const HttpRequest& req) {
      emit_sse_lines(req, {
          R"(data: {"choices":[{"index":0,"delta":{"content":"partial bytes"}}]})",
          "",
      });
      HttpResponse resp;
      resp.transport_ok = false;
      resp.error_kind = TransportErrorKind::NetworkError;
      resp.error = "Connection reset with Bearer test-secret-key-99";
      return resp;
    };
    ProviderConfig cfg = make_remote_config();
    cfg.max_retries = 2;
    cfg.retry_backoff_ms = 0;
    OpenAiHttpProvider provider(transport, cfg);
    const InferenceResponse resp = provider.complete(make_simple_request());
    assert(!resp.ok);
    assert(resp.partial);
    assert(!resp.stream_completed);
    assert(resp.text == "partial bytes");
    assert(resp.error.find("test-secret-key-99") == std::string::npos);
    assert(transport.call_count == 1);
  }
}

void test_in_flight_guard_released_on_exception() {
  FakeHttpTransport transport;
  transport.handler = [&](const HttpRequest& req) {
    if (transport.call_count == 1) {
      throw std::runtime_error("simulated transport throw");
    }
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"after throw"}}]})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  bool threw = false;
  try {
    (void)provider.complete(make_simple_request("boom"));
  } catch (const std::runtime_error&) {
    threw = true;
  }
  assert(threw);

  const InferenceResponse next = provider.complete(make_simple_request("ok"));
  assert(next.ok);
  assert(next.text == "after throw");
  assert(transport.call_count == 2);
}

void test_no_automatic_model_discovery_on_complete() {
  FakeHttpTransport transport;
  transport.handler = [](const HttpRequest& req) {
    assert(req.path == "/v1/chat/completions");
    HttpResponse resp;
    resp.transport_ok = true;
    resp.status_code = 200;
    resp.headers.emplace_back("content-type", "text/event-stream");
    emit_sse_lines(req, {
        R"(data: {"choices":[{"index":0,"delta":{"content":"direct"}}]})",
        "",
        "data: [DONE]",
        "",
    });
    return resp;
  };

  OpenAiHttpProvider provider(transport, make_remote_config());
  const InferenceResponse resp = provider.complete(make_simple_request());
  assert(resp.ok);
  assert(transport.call_count == 1);
  assert(transport.requests.front().path == "/v1/chat/completions");
}

}  // namespace

int main() {
  test_remote_request_fields_and_clamping();
  test_local_ps5_request_preserved();
  test_sse_immediate_content_no_role_and_usage();
  test_sse_mid_stream_error_preserves_partial_and_never_appends_error();
  test_sse_missing_done_is_incomplete_for_remote();
  test_remote_think_block_suppression_fragmented_and_unterminated();
  test_remote_http_error_mapping_and_no_retry();
  test_remote_single_request_guard();
  test_model_discovery_cases();
  test_remote_timeouts_and_no_cancel_endpoint();
  test_posix_transport_error_kinds();
  test_local_ps5_eof_without_done_preserved();
  test_sse_multiline_data_and_back_to_back_events();
  test_http_403_and_retry_boundaries();
  test_in_flight_guard_released_on_exception();
  test_no_automatic_model_discovery_on_complete();
  std::puts("[PASS] android_api_stage3_tests (16 test functions)");
  return 0;
}
