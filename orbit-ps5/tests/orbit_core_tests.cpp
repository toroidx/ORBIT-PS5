#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/json_min.hpp"
#include "core/memory_store.hpp"
#include "core/personality.hpp"
#include "providers/http_transport.hpp"
#include "providers/llamacpp_future_provider.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"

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

    const std::string prompt =
        orbit::build_system_prompt(mgr.personality(), mgr.memories(), games.active_game());
    assert(prompt.find("Prefer concise boss advice") != std::string::npos);
    assert(prompt.find("Elden Ring") != std::string::npos);
    assert(prompt.find("Level Vigor to 40") != std::string::npos);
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
  mock.queued.push_back({true, 200, 12, R"({"data":[{"id":"qwen3-1.7b-q4"}]})", ""});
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
  mock.queued.push_back({true, 401, 5, R"({"error":"unauthorized"})", ""});
  const auto auth_status = provider.probe();
  assert(auth_status.state == orbit::EndpointState::AuthFailed);

  // 3. Model unavailable (empty list)
  mock.queued.push_back({true, 200, 6, R"({"data":[]})", ""});
  const auto empty_model = provider.probe();
  assert(empty_model.state == orbit::EndpointState::ModelUnavailable);

  // 4. Model unavailable (configured model missing)
  cfg.model = "missing-model-xyz";
  provider.update_config(cfg);
  mock.queued.push_back({true, 200, 6, R"({"data":[{"id":"qwen3-1.7b-q4"}]})", ""});
  const auto mismatch_model = provider.probe();
  assert(mismatch_model.state == orbit::EndpointState::ModelUnavailable);

  // 5. Disconnected
  mock.queued.push_back({false, 0, -1, "", "Connection refused"});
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
  mock.queued.push_back({false, 0, -1, "", "Temporary timeout"});
  mock.queued.push_back({true, 200, 18, "", ""});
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
  mock.queued.push_back({false, 0, -1, "", "Phone asleep"});
  mock.queued.push_back({false, 0, -1, "", "Phone asleep"});
  const auto fb = mgr.send_user_message("What is my next checklist goal?", provider, &offline, true);
  assert(fb.ok);
  assert(fb.assistant_message.is_fallback == true);
  assert(fb.assistant_message.provider_id == "offline-fallback");
  assert(fb.assistant_message.content.find("Respec Shadowheart") != std::string::npos);

  // Verify future llama.cpp provider stays honestly unimplemented.
  orbit::LlamaCppFutureProvider future_llama;
  assert(future_llama.probe().state == orbit::EndpointState::ModelUnavailable);

  std::remove(tmp_path.c_str());
  pass("SSE streaming, retry backoff, /remember shortcut, offline fallback, and future llama.cpp stub");
}

}  // namespace

int main() {
  std::cout << "Running ORBIT native C++17 core tests...\n";
  test_json_roundtrip_and_safety();
  test_memory_persistence_and_games();
  test_openai_provider_states_and_auth();
  test_streaming_retry_and_offline_fallback();
  std::cout << "All " << g_tests_passed << " test groups passed.\n";
  return 0;
}
