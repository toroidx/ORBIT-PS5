#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/config_store.hpp"
#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/json_min.hpp"
#include "core/memory_store.hpp"
#include "core/personality.hpp"
#include "providers/http_transport.hpp"
#include "providers/llamacpp_future_provider.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace {

int g_tests_passed = 0;

void pass(const char* name) {
  ++g_tests_passed;
  std::cout << "  [PASS] " << name << "\n";
}

class MockHttpTransport : public orbit::IHttpTransport {
 public:
  std::vector<orbit::HttpResponse> queued;
  std::vector<orbit::HttpRequest> seen;
  std::vector<std::string> sse_lines_for_next;

  orbit::HttpResponse execute(const orbit::HttpRequest& request) override {
    seen.push_back(request);
    if (queued.empty()) {
      orbit::HttpResponse r;
      r.transport_ok = false;
      r.error = "No mock response queued";
      return r;
    }
    orbit::HttpResponse r = queued.front();
    queued.erase(queued.begin());
    if (r.transport_ok && r.status_code == 200 && request.on_line && !sse_lines_for_next.empty()) {
      for (const auto& line : sse_lines_for_next) {
        request.on_line(line);
      }
      sse_lines_for_next.clear();
    }
    return r;
  }
};

// Minimal single-connection loopback TCP server for testing PosixHttpTransport end-to-end.
class LoopbackServer {
 public:
  using Handler = std::function<void(int client_fd, const std::string& raw_request)>;

  explicit LoopbackServer(Handler handler) : handler_(std::move(handler)) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(listen_fd_ >= 0);

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;  // Ephemeral port

    assert(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    port_ = ntohs(addr.sin_port);
    assert(::listen(listen_fd_, 4) == 0);

    thread_ = std::thread([this]() {
      int client = ::accept(listen_fd_, nullptr, nullptr);
      if (client >= 0) {
        std::string req;
        char buf[4096];
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        while (true) {
          ssize_t n = ::recv(client, buf, sizeof(buf), 0);
          if (n <= 0) break;
          req.append(buf, static_cast<std::size_t>(n));
          const auto hdr_end = req.find("\r\n\r\n");
          if (hdr_end != std::string::npos) {
            std::size_t content_len = 0;
            const auto cl_pos = req.find("Content-Length:");
            if (cl_pos != std::string::npos && cl_pos < hdr_end) {
              content_len = static_cast<std::size_t>(std::strtoull(req.c_str() + cl_pos + 15, nullptr, 10));
            }
            if (req.size() >= hdr_end + 4 + content_len) break;
          }
        }
        handler_(client, req);
        ::close(client);
      }
    });
  }

  ~LoopbackServer() {
    if (thread_.joinable()) thread_.join();
    if (listen_fd_ >= 0) ::close(listen_fd_);
  }

  std::uint16_t port() const { return port_; }

 private:
  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  Handler handler_;
  std::thread thread_;
};

void send_all(int fd, const std::string& data) {
  std::size_t off = 0;
  while (off < data.size()) {
    ssize_t n = ::send(fd, data.data() + off, data.size() - off, 0);
    if (n <= 0) break;
    off += static_cast<std::size_t>(n);
  }
}

std::string chunk_frame(const std::string& payload, const std::string& ext = "") {
  std::ostringstream oss;
  oss << std::hex << payload.size() << ext << "\r\n" << payload << "\r\n";
  return oss.str();
}

std::uint16_t get_unused_loopback_port() {
  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  assert(fd >= 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  assert(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  socklen_t len = sizeof(addr);
  assert(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
  const std::uint16_t port = ntohs(addr.sin_port);
  ::close(fd);
  return port;
}

void test_json_roundtrip_and_safety() {
  const std::string raw =
      R"({"data":[{"id":"qwen3-1.7b"}],"meta":"line1\n\"quoted\" \\ slash","ok":true,"n":42})";
  const auto res = orbit::json::parse(raw);
  assert(res.ok);
  assert(res.value.get("ok")->bool_val == true);
  assert(static_cast<int>(res.value.get("n")->num_val) == 42);
  assert(res.value.get_string("meta") == "line1\n\"quoted\" \\ slash");
  assert(res.value.get("data")->arr_val[0].get_string("id") == "qwen3-1.7b");

  const std::string out = orbit::json::stringify(res.value);
  const auto reparsed = orbit::json::parse(out);
  assert(reparsed.ok);
  assert(reparsed.value.get_string("meta") == "line1\n\"quoted\" \\ slash");

  const auto bad = orbit::json::parse("{\"unterminated\": \"abc");
  assert(!bad.ok);
  pass("json_min parse, escaping, roundtrip, and error handling");
}

void test_memory_persistence_and_games() {
  const std::string tmp_path = "/tmp/orbit_test_memory.json";
  std::remove(tmp_path.c_str());

  {
    orbit::FileMemoryStore store(tmp_path);
    std::string err;
    assert(store.open(err));

    orbit::GameNotesManager games;
    games.upsert_game({"elden-ring", "Elden Ring", "PS5", "Playing", "Reach Leyndell",
                       "Uchigatana +14", "Test notes",
                       {{"t1", "Level Vigor to 40", "Stats", false}}, {}});
    assert(games.active_game() != nullptr);
    assert(games.toggle_checklist_item("elden-ring", "t1"));
    assert(games.active_game()->checklist[0].done == true);
    assert(games.toggle_checklist_item("elden-ring", "t1"));

    orbit::ConversationManager mgr(store, games, "c1");
    assert(mgr.load(err));
    assert(mgr.add_memory("Prefer concise boss advice", "preference", true, err));

    // Phase 2.6C: build_system_prompt() is strictly static (memories and active
    // game notes are injected only via fenced trailing user-turn context blocks).
    const std::string prompt =
        orbit::build_system_prompt(mgr.personality(), mgr.memories(), games.active_game());
    assert(prompt.find("ORBIT") != std::string::npos);
    assert(prompt.find("Prefer concise boss advice") == std::string::npos);
    assert(prompt.find("Elden Ring") == std::string::npos);
    assert(prompt.find("Level Vigor to 40") == std::string::npos);
  }

  // Reopen from disk to prove persistence works.
  {
    orbit::FileMemoryStore store(tmp_path);
    std::string err;
    assert(store.open(err));
    const auto loaded = store.list_memories(err);
    assert(loaded.size() == 1);
    assert(loaded[0].text == "Prefer concise boss advice");
    assert(loaded[0].pinned == true);
  }

  std::remove(tmp_path.c_str());
  pass("FileMemoryStore persistence, GameNotesManager, and prompt composition");
}

void test_openai_provider_states_and_auth() {
  MockHttpTransport mock;
  orbit::ProviderConfig cfg;
  cfg.host = "192.168.1.77";
  cfg.port = 8080;
  cfg.path_prefix = "/v1";
  cfg.model = "";
  cfg.api_key = "test-local-token";
  cfg.max_retries = 1;
  cfg.retry_backoff_ms = 0;

  orbit::OpenAiHttpProvider provider(mock, cfg);

  // 1. Connected + model discovery
  mock.queued.push_back({true, 200, 12, {}, R"({"data":[{"id":"qwen3-1.7b-q4"}]})", ""});
  const auto ok_status = provider.probe();
  assert(ok_status.state == orbit::EndpointState::Connected);
  assert(ok_status.active_model == "qwen3-1.7b-q4");
  assert(mock.seen.back().path == "/v1/models");
  bool saw_auth = false;
  for (const auto& h : mock.seen.back().headers) {
    if (h.first == "Authorization" && h.second == "Bearer test-local-token") saw_auth = true;
  }
  assert(saw_auth);

  // 2. Auth failed
  mock.queued.push_back({true, 401, 5, {}, R"({"error":"unauthorized"})", ""});
  const auto auth_status = provider.probe();
  assert(auth_status.state == orbit::EndpointState::AuthFailed);

  // 3. Model unavailable (empty list)
  mock.queued.push_back({true, 200, 6, {}, R"({"data":[]})", ""});
  const auto empty_model = provider.probe();
  assert(empty_model.state == orbit::EndpointState::ModelUnavailable);

  // 4. Model unavailable (configured model missing)
  cfg.model = "missing-model-xyz";
  provider.update_config(cfg);
  mock.queued.push_back({true, 200, 6, {}, R"({"data":[{"id":"qwen3-1.7b-q4"}]})", ""});
  const auto mismatch_model = provider.probe();
  assert(mismatch_model.state == orbit::EndpointState::ModelUnavailable);

  // 5. Disconnected
  mock.queued.push_back({false, 0, -1, {}, "", "Connection refused"});
  const auto disc_status = provider.probe();
  assert(disc_status.state == orbit::EndpointState::Disconnected);

  pass("OpenAiHttpProvider probe states (connected/auth/model_unavailable/disconnected) and Bearer auth");
}

void test_streaming_retry_and_offline_fallback() {
  MockHttpTransport mock;
  orbit::ProviderConfig cfg;
  cfg.host = "192.168.1.77";
  cfg.port = 8080;
  cfg.model = "qwen3-1.7b";
  cfg.stream = true;
  cfg.max_retries = 1;
  cfg.retry_backoff_ms = 0;

  orbit::OpenAiHttpProvider provider(mock, cfg);

  // First attempt fails transiently, second succeeds with SSE deltas.
  mock.queued.push_back({false, 0, -1, {}, "", "Temporary timeout"});
  mock.queued.push_back(
      {true, 200, 18, {{"content-type", "text/event-stream; charset=utf-8"}}, "", ""});
  mock.sse_lines_for_next = {
      R"(data: {"choices":[{"delta":{"content":"Standing "}}]})",
      R"(data: {"choices":[{"delta":{"content":"by."}}]})",
      "data: [DONE]",
  };

  std::string accumulated;
  orbit::InferenceRequest req;
  req.messages = {{"u1", orbit::MessageRole::User, "Status?", 0, "", "", false, ""}};
  req.on_delta = [&](const std::string& d) { accumulated += d; };

  const auto resp = provider.complete(req);
  assert(resp.ok);
  assert(resp.text == "Standing by.");
  assert(accumulated == "Standing by.");
  assert(mock.seen.size() == 2);

  // SSE response with zero content tokens should fail honestly instead of returning empty success.
  mock.queued.push_back({true, 200, 5, {{"content-type", "text/event-stream"}}, "", ""});
  mock.sse_lines_for_next = {": keepalive", "data: [DONE]"};
  const auto empty_sse = provider.complete(req);
  assert(!empty_sse.ok);
  assert(empty_sse.error.find("without any content tokens") != std::string::npos);

  // Now verify honest fallback to OfflineFallbackProvider when remote fails completely.
  const std::string tmp_path = "/tmp/orbit_test_fallback.json";
  std::remove(tmp_path.c_str());
  orbit::FileMemoryStore store(tmp_path);
  std::string err;
  assert(store.open(err));
  orbit::GameNotesManager games;
  games.upsert_game({"bg3", "Baldur's Gate 3", "PS5", "Playing", "Reach Act 2",
                     "Swords Bard", "Notes", {{"b1", "Respec Shadowheart", "Party", false}}, {}});
  orbit::ConversationManager mgr(store, games, "fb-test");
  orbit::OfflineFallbackProvider offline;

  // /remember shortcut
  const auto rem = mgr.send_user_message("/remember Keep hints spoiler-free", provider, &offline, true);
  assert(rem.ok);
  assert(mgr.memories().size() == 1);

  // Both retry attempts fail -> transparent fallback to offline engine
  mock.queued.push_back({false, 0, -1, {}, "", "Phone asleep"});
  mock.queued.push_back({false, 0, -1, {}, "", "Phone asleep"});
  const auto fb = mgr.send_user_message("What is my next checklist goal?", provider, &offline, true);
  assert(fb.ok);
  assert(fb.assistant_message.is_fallback == true);
  assert(fb.assistant_message.provider_id == "offline-fallback");
  assert(fb.assistant_message.content.find("Respec Shadowheart") != std::string::npos);

  // Verify future llama.cpp provider stays honestly unimplemented.
  orbit::LlamaCppFutureProvider future_llama;
  assert(future_llama.probe().state == orbit::EndpointState::ModelUnavailable);

  std::remove(tmp_path.c_str());
  pass("SSE streaming, empty-SSE error, retry backoff, /remember, offline fallback, and stub");
}

void test_posix_http_transport_and_headers() {
  orbit::PosixHttpTransport transport;

  // 1. GET /v1/models with Bearer auth + Content-Type header preservation.
  {
    std::string received_req;
    LoopbackServer srv([&](int fd, const std::string& req) {
      received_req = req;
      const std::string body = R"({"data":[{"id":"Qwen3.5-0.8B-Q4_K_M"}]})";
      std::ostringstream res;
      res << "HTTP/1.1 200 OK\r\n"
          << "Content-Type: application/json; charset=utf-8\r\n"
          << "X-Orbit-Test: header-kept\r\n"
          << "Content-Length: " << body.size() << "\r\n"
          << "Connection: close\r\n\r\n"
          << body;
      send_all(fd, res.str());
    });

    orbit::ProviderConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.port = srv.port();
    cfg.api_key = "secret-env-token";
    cfg.max_retries = 0;

    orbit::OpenAiHttpProvider provider(transport, cfg);
    const auto status = provider.probe();
    assert(status.state == orbit::EndpointState::Connected);
    assert(status.active_model == "Qwen3.5-0.8B-Q4_K_M");
    assert(received_req.find("Authorization: Bearer secret-env-token") != std::string::npos);

    // Direct transport check for header preservation (lowercased keys).
    LoopbackServer hdr_srv([](int fd, const std::string&) {
      const std::string body = "ok";
      send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-Custom: abc\r\nContent-Length: 2\r\n\r\n" + body);
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = hdr_srv.port();
    req.path = "/health";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.status_code == 200);
    assert(resp.get_header("content-type") == "text/plain");
    assert(resp.get_header("x-custom") == "abc");
    assert(resp.body == "ok");
  }

  // 2. Non-SSE JSON completion returned when server responds with Content-Type: application/json even if stream=true.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      const std::string body = R"({"choices":[{"message":{"content":"JSON fallback ok."}}]})";
      std::ostringstream res;
      res << "HTTP/1.1 200 OK\r\n"
          << "Content-Type: application/json\r\n"
          << "Content-Length: " << body.size() << "\r\n"
          << "Connection: close\r\n\r\n"
          << body;
      send_all(fd, res.str());
    });

    orbit::ProviderConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.port = srv.port();
    cfg.model = "qwen3.5-0.8b";
    cfg.stream = true;
    cfg.max_retries = 0;

    orbit::OpenAiHttpProvider provider(transport, cfg);
    std::string delta_seen;
    orbit::InferenceRequest ireq;
    ireq.messages = {{"u1", orbit::MessageRole::User, "Ping", 0, "", "", false, ""}};
    ireq.on_delta = [&](const std::string& d) { delta_seen += d; };
    const auto out = provider.complete(ireq);
    assert(out.ok);
    assert(out.text == "JSON fallback ok.");
    assert(delta_seen == "JSON fallback ok.");
  }

  // 3. Connection refused on closed loopback port.
  {
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = get_unused_loopback_port();
    req.path = "/v1/models";
    req.connect_timeout_ms = 500;
    const auto resp = transport.execute(req);
    assert(!resp.transport_ok);
    assert(!resp.error.empty());
  }

  // 4. Read timeout enforcement.
  {
    std::atomic<bool> stop_sleep{false};
    LoopbackServer srv([&](int fd, const std::string&) {
      (void)fd;
      for (int i = 0; i < 40 && !stop_sleep.load(); ++i) {
        ::usleep(25000);
      }
    });

    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/v1/models";
    req.read_timeout_ms = 150;
    const auto resp = transport.execute(req);
    stop_sleep.store(true);
    assert(!resp.transport_ok);
    assert(!resp.error.empty());
  }

  pass("PosixHttpTransport headers, Bearer auth, JSON-with-stream-true, refused, and timeout");
}

void test_chunked_transfer_and_sse_framing() {
  orbit::PosixHttpTransport transport;

  // 1. Chunked response with chunk extensions and byte-at-a-time partial reads.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      const std::string full =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: application/json\r\n"
          "Transfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n" +
          chunk_frame("{\"msg\":\"", ";ext=alpha") +
          chunk_frame("hello ") +
          chunk_frame("world\"}", ";foo=bar;baz=1") +
          "0\r\nX-Trailer: done\r\n\r\n";

      // Send 1 byte at a time for the first half to stress partial chunk boundaries.
      const std::size_t split = full.size() / 2;
      for (std::size_t i = 0; i < split; ++i) {
        send_all(fd, full.substr(i, 1));
        if (i % 12 == 0) ::usleep(1000);
      }
      send_all(fd, full.substr(split));
    });

    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/test";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.status_code == 200);
    assert(resp.get_header("transfer-encoding") == "chunked");
    assert(resp.body == R"({"msg":"hello world"})");
  }

  // 2. Chunked + SSE: multiple events per write, split event across chunks,
  //    and final incomplete event without trailing newline flushed on EOF.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      const std::string header =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream; charset=utf-8\r\n"
          "Transfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n";
      send_all(fd, header);

      // Two complete SSE lines in one chunk.
      const std::string ev12 =
          "data: {\"choices\":[{\"delta\":{\"content\":\"Alpha \"}}]}\r\n\r\n"
          "data: {\"choices\":[{\"delta\":{\"content\":\"Beta \"}}]}\n\n";
      send_all(fd, chunk_frame(ev12));
      ::usleep(5000);

      // One SSE event split across two separate chunk frames and TCP sends.
      send_all(fd, chunk_frame("data: {\"choices\":[{\"del"));
      ::usleep(5000);
      send_all(fd, chunk_frame("ta\":{\"content\":\"Gamma \"}}]}\n\n"));
      ::usleep(5000);

      // Final incomplete SSE event with NO trailing newline (must be flushed on EOF).
      send_all(fd, chunk_frame("data: {\"choices\":[{\"delta\":{\"content\":\"Omega\"}}]}"));
      send_all(fd, "0\r\n\r\n");
    });

    orbit::ProviderConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.port = srv.port();
    cfg.model = "qwen3.5-0.8b";
    cfg.stream = true;
    cfg.max_retries = 0;

    orbit::OpenAiHttpProvider provider(transport, cfg);
    std::vector<std::string> deltas;
    orbit::InferenceRequest ireq;
    ireq.messages = {{"u1", orbit::MessageRole::User, "Go", 0, "", "", false, ""}};
    ireq.on_delta = [&](const std::string& d) { deltas.push_back(d); };
    const auto out = provider.complete(ireq);
    assert(out.ok);
    assert(out.text == "Alpha Beta Gamma Omega");
    assert(deltas.size() == 4);
    assert(deltas[0] == "Alpha ");
    assert(deltas[1] == "Beta ");
    assert(deltas[2] == "Gamma ");
    assert(deltas[3] == "Omega");
  }

  // 3. Malformed chunk size must fail honestly.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: application/json\r\n"
               "Transfer-Encoding: chunked\r\n\r\n"
               "ZZZZ\r\nhello\r\n0\r\n\r\n");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/bad";
    const auto resp = transport.execute(req);
    assert(!resp.transport_ok);
    assert(!resp.error.empty());
  }

  pass("Chunked decoding (partial/extensions/malformed) and SSE framing (multi/split/EOF flush)");
}

void test_config_store_and_env_api_key() {
  // 1. Defaults & presets.
  orbit::RuntimeConfig cfg;
  assert(cfg.provider.host == "127.0.0.1");
  assert(cfg.provider.port == 8080);
  assert(cfg.model_preset == "qwen3.5-0.8b");
  assert(cfg.personality.tone == orbit::TonePreset::QuietJarvis);

  assert(orbit::apply_model_preset("qwen3.5-4b", cfg));
  assert(cfg.provider.context_size >= 4096);
  assert(orbit::apply_model_preset("qwen3.5-9b", cfg));
  assert(cfg.provider.context_size >= 4096);
  assert(orbit::apply_model_preset("auto", cfg));
  assert(!orbit::apply_model_preset("nonexistent-preset-99b", cfg));

  // 2. Save + load roundtrip without leaking api_key into JSON.
  const std::string cfg_path = "/tmp/orbit_test_config.json";
  std::remove(cfg_path.c_str());

  cfg.provider.host = "127.0.0.1";
  cfg.provider.port = 18080;
  cfg.provider.model = "";
  cfg.provider.api_key = "DO_NOT_PERSIST_THIS_SECRET";
  cfg.api_key_env = "ORBIT_UNIT_TEST_API_KEY";
  cfg.personality.tone = orbit::TonePreset::TacticalCoop;
  cfg.personality.verbosity = orbit::Verbosity::Detailed;

  std::string err;
  assert(orbit::save_runtime_config(cfg_path, cfg, err));

  // Confirm raw JSON file does not contain the secret key.
  {
    std::ifstream ifs(cfg_path);
    assert(ifs.good());
    std::ostringstream oss;
    oss << ifs.rdbuf();
    const std::string raw = oss.str();
    assert(raw.find("DO_NOT_PERSIST_THIS_SECRET") == std::string::npos);
  }

  // Load back and resolve API key strictly from env var.
  orbit::RuntimeConfig loaded;
  assert(orbit::load_runtime_config(cfg_path, loaded, err));
  assert(loaded.provider.port == 18080);
  assert(loaded.personality.tone == orbit::TonePreset::TacticalCoop);
  assert(loaded.personality.verbosity == orbit::Verbosity::Detailed);
  assert(loaded.api_key_env == "ORBIT_UNIT_TEST_API_KEY");
  assert(loaded.provider.api_key.empty());

  ::setenv("ORBIT_UNIT_TEST_API_KEY", "env-loaded-token", 1);
  orbit::resolve_api_key_from_env(loaded);
  assert(loaded.provider.api_key == "env-loaded-token");

  ::unsetenv("ORBIT_UNIT_TEST_API_KEY");
  orbit::resolve_api_key_from_env(loaded);
  assert(loaded.provider.api_key.empty());

  std::remove(cfg_path.c_str());
  pass("ConfigStore presets, atomic save/load roundtrip, and env-only API key resolution");
}

void test_conversation_history_and_all_tone_presets() {
  const std::string tmp_path = "/tmp/orbit_test_tones.json";
  std::remove(tmp_path.c_str());

  struct ToneCheck {
    orbit::TonePreset preset;
    const char* expected_phrase;
  };
  const ToneCheck checks[] = {
      {orbit::TonePreset::QuietJarvis, "quiet composure"},
      {orbit::TonePreset::TacticalCoop, "crisp tactical guidance"},
      {orbit::TonePreset::LoreArchivist, "spoiler-safe lore archivist"},
      {orbit::TonePreset::ConciseCoach, "shortest accurate answer"},
  };

  orbit::FileMemoryStore store(tmp_path);
  std::string err;
  assert(store.open(err));
  orbit::GameNotesManager games;
  orbit::ConversationManager mgr(store, games, "tone-test");

  MockHttpTransport mock;
  orbit::ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8080;
  cfg.model = "qwen3.5-0.8b";
  cfg.stream = false;
  cfg.max_retries = 0;
  orbit::OpenAiHttpProvider provider(mock, cfg);

  for (const auto& tc : checks) {
    orbit::PersonalityConfig p = mgr.personality();
    p.tone = tc.preset;
    mgr.set_personality(p);

    mock.queued.push_back(
        {true,
         200,
         5,
         {{"content-type", "application/json"}},
         R"({"choices":[{"message":{"content":"Acknowledged."}}]})",
         ""});
    const auto res = mgr.send_user_message("Ping tone", provider, nullptr, false);
    assert(res.ok);

    const auto parsed = orbit::json::parse(mock.seen.back().body);
    assert(parsed.ok);
    const auto* msgs = parsed.value.get("messages");
    assert(msgs != nullptr && msgs->type == orbit::json::Value::Type::Array && !msgs->arr_val.empty());
    assert(msgs->arr_val[0].get_string("role") == "system");
    const std::string sys = msgs->arr_val[0].get_string("content");
    assert(sys.find(tc.expected_phrase) != std::string::npos);
  }

  // Verify multi-turn history appears in subsequent request.
  mock.queued.push_back(
      {true,
       200,
       5,
       {{"content-type", "application/json"}},
       R"({"choices":[{"message":{"content":"Your loadout is Dual Katanas."}}]})",
       ""});
  const auto turn2 = mgr.send_user_message("Follow up question", provider, nullptr, false);
  assert(turn2.ok);
  const auto parsed2 = orbit::json::parse(mock.seen.back().body);
  assert(parsed2.ok);
  const auto* msgs2 = parsed2.value.get("messages");
  assert(msgs2 != nullptr && msgs2->arr_val.size() >= 10);  // 1 system + 4 prior turns (8) + 1 new user
  assert(msgs2->arr_val.back().get_string("role") == "user");
  assert(msgs2->arr_val.back().get_string("content") == "Follow up question");

  std::remove(tmp_path.c_str());
  pass("ConversationManager multi-turn history and system prompt for all 4 tone presets");
}

void test_http_completion_edge_cases() {
  orbit::PosixHttpTransport transport;

  // 1. Complete chunked response.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: text/plain\r\n"
               "Transfer-Encoding: chunked\r\n\r\n" +
                   chunk_frame("Hello, ") + chunk_frame("ORBIT!") + "0\r\n\r\n");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/complete-chunked";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.status_code == 200);
    assert(resp.body == "Hello, ORBIT!");
  }

  // 2a. Truncated chunked response (EOF before terminating 0-length chunk).
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: text/plain\r\n"
               "Transfer-Encoding: chunked\r\n\r\n" +
                   chunk_frame("Partial data"));
      // Intentionally close without sending 0\r\n\r\n.
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/truncated-chunked";
    std::string streamed_line_check;
    req.on_line = [&](const std::string& l) { streamed_line_check += l; };
    const auto resp = transport.execute(req);
    assert(!resp.transport_ok);
    assert(resp.error.find("Incomplete chunked") != std::string::npos);
    assert(streamed_line_check.empty());  // Must not flush truncated trailing line.
  }

  // 2b. Truncated chunked trailer (0\r\n without terminating blank line).
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Transfer-Encoding: chunked\r\n\r\n" +
                   chunk_frame("body") + "0\r\nX-Trailer: unfinished\r\n");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/truncated-trailer";
    const auto resp = transport.execute(req);
    assert(!resp.transport_ok);
    assert(resp.error.find("Incomplete chunked") != std::string::npos);
  }

  // 3a. Complete Content-Length response.
  {
    const std::string payload = "Exact length body!";
    LoopbackServer srv([&](int fd, const std::string&) {
      std::ostringstream res;
      res << "HTTP/1.1 200 OK\r\n"
          << "Content-Type: text/plain\r\n"
          << "Content-Length: " << payload.size() << "\r\n"
          << "Connection: close\r\n\r\n"
          << payload;
      send_all(fd, res.str());
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/complete-cl";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.body == payload);
  }

  // 3b. Complete Content-Length: 0 response.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd, "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/zero-cl";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.status_code == 204);
    assert(resp.body.empty());
  }

  // 4. Truncated Content-Length response.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: application/json\r\n"
               "Content-Length: 40\r\n"
               "Connection: close\r\n\r\n"
               "{\"cut\":true");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/truncated-cl";
    const auto resp = transport.execute(req);
    assert(!resp.transport_ok);
    assert(resp.error.find("Incomplete HTTP response") != std::string::npos);
    assert(resp.error.find("40") != std::string::npos);
  }

  // 5. Close-delimited response (neither chunked nor Content-Length).
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: text/plain\r\n"
               "Connection: close\r\n\r\n"
               "EOF delimited payload");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/close-delimited";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.body == "EOF delimited payload");
  }

  // 6. Chunked response with trailers.
  {
    LoopbackServer srv([](int fd, const std::string&) {
      send_all(fd,
               "HTTP/1.1 200 OK\r\n"
               "Content-Type: application/json\r\n"
               "Transfer-Encoding: chunked\r\n"
               "Trailer: X-Checksum, X-Status\r\n\r\n" +
                   chunk_frame(R"({"ok":)") + chunk_frame("true}") +
                   "0\r\nX-Checksum: deadbeef\r\nX-Status: complete\r\n\r\n");
    });
    orbit::HttpRequest req;
    req.host = "127.0.0.1";
    req.port = srv.port();
    req.path = "/chunked-trailers";
    const auto resp = transport.execute(req);
    assert(resp.transport_ok);
    assert(resp.body == R"({"ok":true})");
    assert(resp.body.find("deadbeef") == std::string::npos);
  }

  // 7. SSE events split arbitrarily across network reads (chunked + mid-JSON splits).
  {
    LoopbackServer srv([](int fd, const std::string&) {
      const std::string raw =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/event-stream\r\n"
          "Transfer-Encoding: chunked\r\n"
          "Connection: close\r\n\r\n" +
          chunk_frame("data: {\"choices\":[{\"delta\":{\"content\":\"One \"}}]}\r\n\r\n") +
          chunk_frame("data: {\"choices\":[{\"delta\":{\"content\":\"Two \"}}]}\r\n\r\n") +
          chunk_frame("data: {\"choices\":[{\"delta\":{\"content\":\"Three\"}}]}\r\n\r\n") +
          chunk_frame("data: [DONE]\r\n\r\n") + "0\r\n\r\n";
      // Deliver in fixed 7-byte slices to force splits inside headers, sizes, and JSON events.
      for (std::size_t off = 0; off < raw.size(); off += 7) {
        const std::size_t n = std::min<std::size_t>(7, raw.size() - off);
        send_all(fd, raw.substr(off, n));
        ::usleep(1000);
      }
    });
    orbit::ProviderConfig cfg;
    cfg.host = "127.0.0.1";
    cfg.port = srv.port();
    cfg.model = "split-sse-test";
    cfg.stream = true;
    cfg.max_retries = 0;
    orbit::OpenAiHttpProvider provider(transport, cfg);
    std::string combined;
    orbit::InferenceRequest ireq;
    ireq.messages = {{"u1", orbit::MessageRole::User, "Stream", 0, "", "", false, ""}};
    ireq.on_delta = [&](const std::string& d) { combined += d; };
    const auto out = provider.complete(ireq);
    assert(out.ok);
    assert(out.text == "One Two Three");
    assert(combined == "One Two Three");
  }

  pass("HTTP completion checks (complete/truncated chunked & Content-Length, close-delimited, trailers, split SSE)");
}

void test_game_notes_persistence() {
  const std::string path = "/tmp/orbit_test_game_notes.json";
  const std::string tmp_path = path + ".tmp";
  std::remove(path.c_str());
  std::remove(tmp_path.c_str());

  // 1. Missing file opens cleanly; create two separate games and mutate notes.
  {
    orbit::GameNotesManager mgr;
    std::string err;
    assert(mgr.open(path, err));
    assert(mgr.games().empty());

    mgr.upsert_game({"elden-ring",
                     "Elden Ring",
                     "PS5",
                     "Playing",
                     "Reach Leyndell",
                     "Uchigatana +14",
                     "Check Roundtable Hold.",
                     {{"er-1", "Level Vigor to 40", "Stats", false}},
                     {{"Boss Order", "Route", "Limgrave -> Liurnia"}}});
    mgr.upsert_game({"bg3",
                     "Baldur's Gate 3",
                     "PS5",
                     "Playing",
                     "Enter Act 2",
                     "Swords Bard",
                     "Recruit Karlach.",
                     {{"bg-1", "Respec Shadowheart", "Party", false}},
                     {}});

    assert(mgr.append_note("elden-ring", "Keep golden runes for vendors."));
    assert(mgr.set_notes("bg3", "Recruit Karlach.\nSave Alfira if Dark Urge."));
    assert(mgr.toggle_checklist_item("elden-ring", "er-1"));
    assert(mgr.set_active_game("bg3"));

    // Updating one game must not lose the other game's notes.
    std::string er_notes, bg_notes;
    assert(mgr.get_notes("elden-ring", er_notes));
    assert(mgr.get_notes("bg3", bg_notes));
    assert(er_notes == "Check Roundtable Hold.\nKeep golden runes for vendors.");
    assert(bg_notes == "Recruit Karlach.\nSave Alfira if Dark Urge.");

    // Confirm atomic rename left no lingering .tmp file.
    std::ifstream leftover(tmp_path);
    assert(!leftover.good());
  }

  // 2. Destroy and recreate manager; confirm all notes, guides, checklist, and active game survived.
  {
    orbit::GameNotesManager reloaded;
    std::string err;
    assert(reloaded.open(path, err));
    assert(reloaded.games().size() == 2);
    assert(reloaded.active_game() != nullptr);
    assert(reloaded.active_game()->id == "bg3");

    std::string er_notes;
    assert(reloaded.get_notes("elden-ring", er_notes));
    assert(er_notes == "Check Roundtable Hold.\nKeep golden runes for vendors.");
    const auto* er = reloaded.find_game("elden-ring");
    assert(er != nullptr);
    assert(er->checklist.size() == 1 && er->checklist[0].done == true);
    assert(er->guides.size() == 1 && er->guides[0].title == "Boss Order");

    // Clear notes for one game without deleting the game or affecting the other game.
    assert(reloaded.clear_notes("bg3"));
    std::string bg_notes;
    assert(reloaded.get_notes("bg3", bg_notes));
    assert(bg_notes.empty());
    assert(reloaded.get_notes("elden-ring", er_notes));
    assert(er_notes == "Check Roundtable Hold.\nKeep golden runes for vendors.");

    // Remove one game and confirm persistence.
    assert(reloaded.remove_game("bg3"));
  }

  // 3. Reopen again after clear_notes + remove_game.
  {
    orbit::GameNotesManager final_mgr;
    std::string err;
    assert(final_mgr.open(path, err));
    assert(final_mgr.games().size() == 1);
    assert(final_mgr.find_game("bg3") == nullptr);
    assert(final_mgr.active_game() != nullptr && final_mgr.active_game()->id == "elden-ring");
    std::string er_notes;
    assert(final_mgr.get_notes("elden-ring", er_notes));
    assert(er_notes == "Check Roundtable Hold.\nKeep golden runes for vendors.");

    // 4. Malformed JSON must fail safely without wiping existing in-memory games/notes.
    const std::string bad_path = "/tmp/orbit_test_game_notes_bad.json";
    {
      std::ofstream out(bad_path);
      out << "{broken json";
    }
    assert(!final_mgr.load_from_file(bad_path, err));
    assert(!err.empty());
    assert(final_mgr.games().size() == 1);
    assert(final_mgr.get_notes("elden-ring", er_notes));
    assert(er_notes == "Check Roundtable Hold.\nKeep golden runes for vendors.");

    // 5. Invalid schema (missing 'games' array) must fail safely too.
    {
      std::ofstream out(bad_path);
      out << R"({"version":1,"active_game_id":"x"})";
    }
    assert(!final_mgr.load_from_file(bad_path, err));
    assert(final_mgr.games().size() == 1);
    std::remove(bad_path.c_str());
  }

  std::remove(path.c_str());
  std::remove(tmp_path.c_str());
  pass("GameNotesManager atomic JSON persistence, per-game isolation, reload, remove, and error safety");
}

void test_auto_model_identification() {
  MockHttpTransport mock;
  orbit::ProviderConfig cfg;
  cfg.host = "127.0.0.1";
  cfg.port = 8080;
  cfg.model = "";  // Auto-discover mode.
  cfg.stream = true;
  cfg.max_retries = 0;

  orbit::OpenAiHttpProvider provider(mock, cfg);

  // 1. Automatic discovery stores model ID in provider runtime state.
  mock.queued.push_back(
      {true, 200, 3, {{"content-type", "application/json"}}, R"({"data":[{"id":"qwen-local-auto"}]})", ""});
  const auto status = provider.probe();
  assert(status.state == orbit::EndpointState::Connected);
  assert(status.active_model == "qwen-local-auto");
  assert(provider.discovered_model() == "qwen-local-auto");
  assert(provider.active_model() == "qwen-local-auto");

  // 2. Streaming SSE completion sends discovered model ID and reports it consistently.
  mock.queued.push_back({true, 200, 8, {{"content-type", "text/event-stream"}}, "", ""});
  mock.sse_lines_for_next = {
      R"(data: {"choices":[{"delta":{"content":"Ready."}}]})",
      "data: [DONE]",
  };
  orbit::InferenceRequest req;
  req.messages = {{"u1", orbit::MessageRole::User, "Ping", 0, "", "", false, ""}};
  const auto stream_resp = provider.complete(req);
  assert(stream_resp.ok);
  assert(stream_resp.model_id == "qwen-local-auto");
  assert(stream_resp.status.active_model == "qwen-local-auto");
  const auto req_json = orbit::json::parse(mock.seen.back().body);
  assert(req_json.ok);
  assert(req_json.value.get_string("model") == "qwen-local-auto");

  // 3. Non-streaming JSON completion also consistently reports the discovered model ID.
  cfg.stream = false;
  provider.update_config(cfg);  // Same endpoint & empty model -> keeps discovered_model_.
  assert(provider.discovered_model() == "qwen-local-auto");
  mock.queued.push_back(
      {true,
       200,
       6,
       {{"content-type", "application/json"}},
       R"({"choices":[{"message":{"content":"Confirmed."}}]})",
       ""});
  const auto json_resp = provider.complete(req);
  assert(json_resp.ok);
  assert(json_resp.model_id == "qwen-local-auto");
  assert(json_resp.status.active_model == "qwen-local-auto");

  // 4. Empty or malformed /v1/models clears stale discovered model ID and returns ModelUnavailable.
  mock.queued.push_back({true, 200, 2, {{"content-type", "application/json"}}, R"({"data":[]})", ""});
  const auto empty_probe = provider.probe();
  assert(empty_probe.state == orbit::EndpointState::ModelUnavailable);
  assert(provider.discovered_model().empty());

  mock.queued.push_back({true, 200, 2, {{"content-type", "application/json"}}, "{malformed", ""});
  const auto bad_probe = provider.probe();
  assert(bad_probe.state == orbit::EndpointState::ModelUnavailable);
  assert(provider.discovered_model().empty());

  // 5. Streaming response without prior probe() reads model metadata from SSE chunk.
  cfg.stream = true;
  provider.update_config(cfg);
  mock.queued.push_back({true, 200, 5, {{"content-type", "text/event-stream"}}, "", ""});
  mock.sse_lines_for_next = {
      R"(data: {"model":"chunk-meta-model","choices":[{"delta":{"content":"Hi"}}]})",
      "data: [DONE]",
  };
  const auto chunk_meta_resp = provider.complete(req);
  assert(chunk_meta_resp.ok);
  assert(chunk_meta_resp.model_id == "chunk-meta-model");
  assert(chunk_meta_resp.status.active_model == "chunk-meta-model");

  // 6. Explicit model configuration overrides discovery and is preserved in requests/responses.
  cfg.model = "explicit-override-model";
  provider.update_config(cfg);
  assert(provider.active_model() == "explicit-override-model");
  assert(provider.discovered_model().empty());
  mock.queued.push_back({true, 200, 5, {{"content-type", "text/event-stream"}}, "", ""});
  mock.sse_lines_for_next = {
      R"(data: {"model":"different-server-label","choices":[{"delta":{"content":"Yes"}}]})",
      "data: [DONE]",
  };
  const auto explicit_resp = provider.complete(req);
  assert(explicit_resp.ok);
  assert(explicit_resp.model_id == "explicit-override-model");
  assert(explicit_resp.status.active_model == "explicit-override-model");
  const auto explicit_req = orbit::json::parse(mock.seen.back().body);
  assert(explicit_req.ok && explicit_req.value.get_string("model") == "explicit-override-model");

  // 7. Changing endpoint host/port clears stale discovered model.
  cfg.model = "";
  provider.update_config(cfg);
  mock.queued.push_back(
      {true, 200, 2, {{"content-type", "application/json"}}, R"({"data":[{"id":"server-a-model"}]})", ""});
  assert(provider.probe().state == orbit::EndpointState::Connected);
  assert(provider.discovered_model() == "server-a-model");
  cfg.port = 9090;
  provider.update_config(cfg);
  assert(provider.discovered_model().empty());

  pass("Automatic /v1/models discovery, explicit override, malformed handling, and streaming metadata");
}

}  // namespace

int main() {
  std::cout << "Running ORBIT native C++17 core tests...\n";
  test_json_roundtrip_and_safety();
  test_memory_persistence_and_games();
  test_openai_provider_states_and_auth();
  test_streaming_retry_and_offline_fallback();
  test_posix_http_transport_and_headers();
  test_chunked_transfer_and_sse_framing();
  test_config_store_and_env_api_key();
  test_conversation_history_and_all_tone_presets();
  test_http_completion_edge_cases();
  test_game_notes_persistence();
  test_auto_model_identification();
  std::cout << "All " << g_tests_passed << " test groups passed.\n";
  return 0;
}
