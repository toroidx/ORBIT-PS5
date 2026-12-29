// Host integration test for the unified PS5 OrbitApp shell + Ps5PlatformBridge.
// Compiles orbit_ps5_adapter.cpp and orbit_app.cpp directly against the portable
// orbit-ps5 C++17 core and verifies loopback HTTP, in-memory API key handling,
// SSE streaming, offline fallback, memory persistence, honest audio adapters,
// input mapping, async worker lifecycle, and clean shutdown.
//
// SPDX-License-Identifier: GPL-3.0-or-later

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
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "orbit_app.hpp"
#include "orbit_ps5_adapter.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

// Multi-request loopback mock OpenAI-compatible server mimicking llama-server-impl.
class MockLlamaServer {
 public:
  explicit MockLlamaServer(std::string expected_key, std::string model_id)
      : expected_key_(std::move(expected_key)), model_id_(std::move(model_id)) {
    listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(listen_fd_ >= 0);

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    assert(::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
    port_ = ntohs(addr.sin_port);
    assert(::listen(listen_fd_, 8) == 0);

    thread_ = std::thread([this]() { serve(); });
  }

  ~MockLlamaServer() {
    stop_.store(true);
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    if (thread_.joinable()) thread_.join();
  }

  std::uint16_t port() const { return port_; }
  int chat_requests() const { return chat_requests_.load(); }
  int models_requests() const { return models_requests_.load(); }
  std::string last_chat_body() const {
    std::lock_guard<std::mutex> lock(mu_);
    return last_chat_body_;
  }
  std::string last_auth_header() const {
    std::lock_guard<std::mutex> lock(mu_);
    return last_auth_header_;
  }

 private:
  void serve() {
    while (!stop_.load()) {
      int client = ::accept(listen_fd_, nullptr, nullptr);
      if (client < 0) {
        if (stop_.load()) break;
        continue;
      }

      std::string req;
      char buf[4096];
      timeval tv{};
      tv.tv_sec = 0;
      tv.tv_usec = 300000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      while (true) {
        ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        const auto hdr_end = req.find("\r\n\r\n");
        if (hdr_end != std::string::npos) {
          std::size_t content_len = 0;
          const auto cl = req.find("Content-Length:");
          if (cl != std::string::npos && cl < hdr_end) {
            content_len = static_cast<std::size_t>(std::strtoull(req.c_str() + cl + 15, nullptr, 10));
          }
          if (req.size() >= hdr_end + 4 + content_len) break;
        }
      }

      const auto line_end = req.find("\r\n");
      const std::string request_line = line_end == std::string::npos ? req : req.substr(0, line_end);
      const auto hdr_end = req.find("\r\n\r\n");
      const std::string headers = hdr_end == std::string::npos ? "" : req.substr(0, hdr_end);
      const std::string body = hdr_end == std::string::npos ? "" : req.substr(hdr_end + 4);

      std::string auth;
      const auto auth_pos = headers.find("Authorization:");
      if (auth_pos != std::string::npos) {
        const auto auth_end = headers.find("\r\n", auth_pos);
        auth = headers.substr(auth_pos + 14,
                              auth_end == std::string::npos ? std::string::npos : auth_end - (auth_pos + 14));
        while (!auth.empty() && auth.front() == ' ') auth.erase(auth.begin());
      }

      if (!expected_key_.empty() && auth != ("Bearer " + expected_key_)) {
        const std::string resp =
            "HTTP/1.1 401 Unauthorized\r\nContent-Length: 12\r\nConnection: close\r\n\r\nUnauthorized";
        (void)::send(client, resp.data(), resp.size(), 0);
        ::close(client);
        continue;
      }

      if (request_line.find("GET /v1/models ") == 0) {
        models_requests_.fetch_add(1);
        const std::string json =
            "{\"object\":\"list\",\"data\":[{\"id\":\"" + model_id_ + "\",\"object\":\"model\"}]}";
        std::ostringstream oss;
        oss << "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
            << json.size() << "\r\nConnection: close\r\n\r\n" << json;
        const std::string resp = oss.str();
        (void)::send(client, resp.data(), resp.size(), 0);
      } else if (request_line.find("POST /v1/chat/completions ") == 0) {
        chat_requests_.fetch_add(1);
        {
          std::lock_guard<std::mutex> lock(mu_);
          last_chat_body_ = body;
          last_auth_header_ = auth;
        }
        const std::string sse =
            "data: {\"model\":\"" + model_id_ +
            "\",\"choices\":[{\"delta\":{\"content\":\"ORBIT \"}}]}\n\n"
            "data: {\"model\":\"" + model_id_ +
            "\",\"choices\":[{\"delta\":{\"content\":\"online.\"}}]}\n\n"
            "data: [DONE]\n\n";
        std::ostringstream oss;
        oss << "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nContent-Length: "
            << sse.size() << "\r\nConnection: close\r\n\r\n" << sse;
        const std::string resp = oss.str();
        (void)::send(client, resp.data(), resp.size(), 0);
      } else {
        const std::string resp =
            "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found";
        (void)::send(client, resp.data(), resp.size(), 0);
      }
      ::close(client);
    }
  }

  std::string expected_key_;
  std::string model_id_;
  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> models_requests_{0};
  std::atomic<int> chat_requests_{0};
  mutable std::mutex mu_;
  std::string last_chat_body_;
  std::string last_auth_header_;
  std::thread thread_;
};

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_ps5_host_XXXXXX";
  char* dir = ::mkdtemp(tmpl);
  assert(dir != nullptr);
  return std::string(dir);
}

void remove_temp_dir(const std::string& dir) {
  const std::string rm_cmd = "rm -rf \"" + dir + "\"";
  (void)std::system(rm_cmd.c_str());
}

}  // namespace

int main() {
  std::cout << "Running ORBIT PS5 OrbitApp host integration tests...\n";
  const std::string root = make_temp_dir();
  const std::string secret_key = "ephemeral-ps5-runtime-key-123";
  MockLlamaServer server(secret_key, "qwen3.5-0.8b-mock-gguf");

  std::vector<std::string> logs;
  std::vector<std::string> notifications;
  std::vector<orbit::CoreState> cues;

  orbit::ps5::Ps5HostCallbacks cb;
  cb.log = [&](const std::string& m) { logs.push_back(m); };
  cb.notify = [&](const std::string& m) { notifications.push_back(m); };
  cb.play_state_cue = [&](orbit::CoreState s) { cues.push_back(s); };

  orbit::ps5::OrbitApp app;
  std::string err;
  assert(app.init(root, server.port(), std::move(cb), err));
  assert(app.is_initialized());
  assert(!app.platform().audio_output().is_supported());
  assert(!app.platform().audio_input().is_supported());
  assert(app.ui_snapshot().memory_v2_authoritative);
  assert(app.ui_snapshot().backend_name == "persistent-v2");
  assert(app.ui_snapshot().memory_migration_verified);
  assert(app.ui_snapshot().legacy_writes_retired);
  pass("OrbitApp init & honest PS5 audio adapters");

  // Input snapshot mapping test.
  orbit::ps5::PadInputSnapshot snap;
  snap.connected = true;
  snap.nav_up = true;
  snap.confirm = true;
  snap.north = true;
  app.platform().input().push_snapshot(snap);
  assert(app.process_input() == orbit::platform::InputAction::NavUp);
  assert(app.process_input() == orbit::platform::InputAction::Confirm);
  assert(app.process_input() == orbit::platform::InputAction::ToggleExpandPanel);
  assert(app.process_input() == orbit::platform::InputAction::None);
  pass("Ps5InputAdapter snapshot -> InputAction mapping");

  // Memory persistence test.
  assert(app.remember("Prefer performance mode in Returnal", "preference", true, err));
  pass("OrbitApp remember() persistence");

  // Offline fallback test when llama-server is not yet serving.
  auto offline = app.ask_sync("Show my saved memory");
  assert(offline.ok);
  assert(offline.assistant_message.provider_id == "offline-fallback");
  assert(offline.assistant_message.content.find("Returnal") != std::string::npos);
  pass("OfflineFallbackProvider active when server_serving=false");

  // Sync live runtime endpoint with in-memory Bearer key and verify secret is NEVER persisted.
  app.sync_runtime_endpoint(server.port(), "Qwen3.5-0.8B", secret_key, true);
  assert(app.set_tone("tactical_coop", err));
  const std::string cfg_text = read_file(root + "/orbit_config.json");
  assert(cfg_text.find(secret_key) == std::string::npos);
  assert(cfg_text.find("tactical_coop") != std::string::npos);
  pass("Runtime API key stays strictly in memory (never written to orbit_config.json)");

  // Synchronous SSE turn against loopback mock llama-server.
  std::string streamed;
  auto online = app.ask_sync("Status report?", [&](const std::string& d) { streamed += d; });
  assert(online.ok);
  assert(!online.assistant_message.is_fallback);
  assert(online.assistant_message.provider_id == "openai-http");
  assert(online.assistant_message.model_id == "qwen3.5-0.8b-mock-gguf");
  assert(online.assistant_message.content == "ORBIT online.");
  assert(streamed == "ORBIT online.");
  assert(server.models_requests() >= 1);
  assert(server.chat_requests() == 1);
  assert(server.last_auth_header() == "Bearer " + secret_key);
  assert(server.last_chat_body().find("ORBIT") != std::string::npos);
  assert(server.last_chat_body().find("Returnal") != std::string::npos);
  assert(!cues.empty());
  pass("Loopback /v1/models discovery + SSE streaming + personality + memory injection");

  // Async worker turn and UI frame model check.
  std::string reject;
  assert(app.submit_ask_async("Ping async", &reject));
  while (app.is_busy()) {
    usleep(5000);
  }
  assert(server.chat_requests() == 2);
  const auto frame = app.build_frame_model();
  assert(frame.endpoint_state == orbit::EndpointState::Connected);
  assert(frame.active_model == "qwen3.5-0.8b-mock-gguf");
  assert(frame.visible_messages.size() >= 6);
  const std::string status_file = read_file(root + "/orbit_runtime_status.txt");
  assert(status_file.find("discovered_model: qwen3.5-0.8b-mock-gguf") != std::string::npos);
  assert(status_file.find(secret_key) == std::string::npos);
  pass("Async worker ask, UiFrameModel snapshot & secret-free status file");

  // Phase 2.4D: OrbitApp multimodal capability, UI snapshot & zero-leak verification.
  orbit::MultimodalCapability mm_cap;
  mm_cap.server_serving = true;
  mm_cap.vision_model_loaded = true;
  mm_cap.projector_loaded = false;  // Simulate loaded model without mmproj.
  mm_cap.architecture_supported = true;
  mm_cap.image_input_supported = false;
  mm_cap.model_id = "qwen3.5-0.8b-mock-gguf";
  mm_cap.model_architecture = "qwen35";
  app.set_multimodal_capability(mm_cap);
  const auto snap_no_mm = app.ui_snapshot();
  assert(!snap_no_mm.vision_model_ready);
  assert(!snap_no_mm.projector_loaded);
  assert(snap_no_mm.vision_status_reason.find("mmproj") != std::string::npos);

  orbit::MultimodalPromptConfig mm_cfg;
  mm_cfg.allow_text_only_fallback = true;
  const auto mm_res = app.ask_with_visual_context_full("Describe screen", mm_cfg, 1000);
  assert(mm_res.response.ok);
  assert(app.ui_snapshot().multimodal_fallbacks == 0);  // No frames buffered yet.
  assert(app.multimodal_diagnostics().find("projector_available: no") != std::string::npos);
  assert(app.write_status_file(err));
  const std::string mm_status_file = read_file(root + "/orbit_runtime_status.txt");
  assert(mm_status_file.find("ORBIT Multimodal Inference Diagnostics") != std::string::npos);
  assert(mm_status_file.find("data:image/") == std::string::npos);
  assert(mm_status_file.find(secret_key) == std::string::npos);
  assert(read_file(root + "/orbit_memory.json").empty());
  assert(read_file(root + "/memory/general.jsonl").find("data:image/") == std::string::npos);
  assert(read_file(root + "/memory/episodic/active_ps5-main.jsonl").find("data:image/") == std::string::npos);
  pass("OrbitApp multimodal capability, diagnostics & zero image/secret leak check");

  // Phase 2.5B: verify Ps5StoragePaths::knowledge_root() resolution without changing legacy paths.
  const auto p_full = orbit::ps5::Ps5StoragePaths::from_root("/data/ORBIT");
  assert(p_full.knowledge_root() == "/data/ORBIT/knowledge");
  assert(p_full.memory_file == "/data/ORBIT/orbit_memory.json");
  assert(p_full.game_notes_file == "/data/ORBIT/orbit_game_notes.json");
  const auto p_fallback = orbit::ps5::Ps5StoragePaths::from_root("/download0/ORBIT/");
  assert(p_fallback.knowledge_root() == "/download0/ORBIT/knowledge");
  pass("Ps5StoragePaths::knowledge_root() resolves cleanly without moving legacy files");

  // Phase 2.5E: active-game offline game knowledge retrieval via OrbitApp + OrbitUiSnapshot.
  {
    assert(app.knowledge_store() != nullptr);
    orbit::GameKnowledgeManifest km;
    km.game_id = "elden-ring";
    km.display_name = "Elden Ring";
    km.platform = "PS5";
    km.content_version = "1.0.0";
    km.source = "host-test";
    km.license = "CC0";
    km.updated_at_ms = 1000;
    assert(app.knowledge_store()->register_game(km).ok);
    orbit::KnowledgeEntry ke;
    ke.id = "er-test-1";
    ke.game_id = "elden-ring";
    ke.title = "Margit Counter";
    ke.content = "Use heavy jump attacks to stagger Margit cleanly.";
    ke.category = orbit::KnowledgeCategory::Boss;
    ke.spoiler_level = orbit::SpoilerLevel::None;
    ke.source = "test_guide.md";
    ke.updated_at_ms = 1000;
    assert(app.knowledge_store()->store_entries("elden-ring", {ke}).ok);

    // Shut down before seeding orbit_game_notes.json so shutdown() does not overwrite it.
    app.shutdown();
    orbit::GameNotesManager gnm;
    assert(gnm.open(root + "/orbit_game_notes.json", err));
    orbit::GameProfile gp;
    gp.id = "elden-ring";
    gp.title = "Elden Ring";
    gp.platform = "PS5";
    gp.status = "Playing";
    gnm.upsert_game(gp);
    assert(gnm.save(err));
    // Re-init cleanly so OrbitApp picks up the seeded game profile.
    assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
    app.sync_runtime_endpoint(server.port(), "Qwen3.5-0.8B", secret_key, true);
    assert(app.set_active_game("elden-ring", err));

    const auto before_snap = app.ui_snapshot();
    assert(before_snap.active_game_knowledge_status == "ready");
    assert(before_snap.knowledge_entry_count == 1);

    const auto kb_turn = app.ask_sync("How do I stagger Margit?");
    assert(kb_turn.ok);
    const auto after_snap = app.ui_snapshot();
    assert(after_snap.last_retrieved_refs == 1);
    assert(!after_snap.last_retrieval_skipped);
    assert(server.last_chat_body().find("test_guide.md") != std::string::npos);
    assert(read_file(root + "/orbit_memory.json").empty());
    assert(read_file(root + "/memory/general.jsonl").find("test_guide.md") == std::string::npos);
    assert(read_file(root + "/memory/episodic/active_ps5-main.jsonl").find("test_guide.md") == std::string::npos);
    pass("OrbitApp active-game offline knowledge retrieval & clean history/snapshot");
  }

  // Clean shutdown + config secrecy + authoritative V2 persistence re-check.
  app.shutdown();
  assert(!app.is_initialized());
  assert(read_file(root + "/orbit_config.json").find(secret_key) == std::string::npos);
  assert(read_file(root + "/orbit_memory.json").empty());
  assert(read_file(root + "/memory/episodic/active_ps5-main.jsonl").find("ORBIT online.") != std::string::npos);
  assert(read_file(root + "/memory/general.jsonl").find("Returnal") != std::string::npos);
  pass("Clean shutdown & authoritative V2 persisted memory verification");

  remove_temp_dir(root);
  std::cout << "All " << g_passed << " OrbitApp PS5 host integration tests passed!\n";
  return 0;
}
