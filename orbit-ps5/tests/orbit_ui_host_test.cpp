// Host unit tests for Phase 2.2A native ORBIT UI state derivation, tone helpers,
// live OrbitUiSnapshot streaming deltas, and memory deletion.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

#include "orbit_app.hpp"
#include "orbit_ui_state.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_ui_host_XXXXXX";
  char* dir = ::mkdtemp(tmpl);
  assert(dir != nullptr);
  return std::string(dir);
}

void remove_temp_dir(const std::string& dir) {
  const std::string rm_cmd = "rm -rf \"" + dir + "\"";
  (void)std::system(rm_cmd.c_str());
}

// Loopback SSE mock server that sends chunk 1 immediately, waits for a release
// flag so the host test can inspect OrbitApp::ui_snapshot() mid-stream, then
// sends chunk 2 and [DONE].
class PausedSseServer {
 public:
  PausedSseServer() {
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
    assert(::listen(listen_fd_, 4) == 0);

    thread_ = std::thread([this]() { serve(); });
  }

  ~PausedSseServer() {
    release_.store(true);
    stop_.store(true);
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    if (thread_.joinable()) thread_.join();
  }

  std::uint16_t port() const { return port_; }
  void release() { release_.store(true); }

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
      tv.tv_usec = 200000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
      while (true) {
        ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        if (req.find("\r\n\r\n") != std::string::npos) {
          const auto hdr_end = req.find("\r\n\r\n");
          std::size_t cl_val = 0;
          const auto cl = req.find("Content-Length:");
          if (cl != std::string::npos && cl < hdr_end) {
            cl_val = static_cast<std::size_t>(std::strtoull(req.c_str() + cl + 15, nullptr, 10));
          }
          if (req.size() >= hdr_end + 4 + cl_val) break;
        }
      }

      if (req.find("GET /v1/models ") == 0) {
        const std::string json =
            "{\"object\":\"list\",\"data\":[{\"id\":\"qwen3.5-ui-mock\",\"object\":\"model\"}]}";
        std::ostringstream oss;
        oss << "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
            << json.size() << "\r\nConnection: close\r\n\r\n" << json;
        const std::string resp = oss.str();
        (void)::send(client, resp.data(), resp.size(), 0);
      } else if (req.find("POST /v1/chat/completions ") == 0) {
        const std::string hdr =
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
        const std::string chunk1 =
            "data: {\"model\":\"qwen3.5-ui-mock\",\"choices\":[{\"delta\":{\"content\":\"Chunk one \"}}]}\n\n";
        const std::string chunk2 =
            "data: {\"model\":\"qwen3.5-ui-mock\",\"choices\":[{\"delta\":{\"content\":\"complete.\"}}]}\n\n"
            "data: [DONE]\n\n";
        (void)::send(client, hdr.data(), hdr.size(), 0);
        (void)::send(client, chunk1.data(), chunk1.size(), 0);
        while (!release_.load() && !stop_.load()) {
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        (void)::send(client, chunk2.data(), chunk2.size(), 0);
      }
      ::close(client);
    }
  }

  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<bool> release_{false};
  std::thread thread_;
};

}  // namespace

int main() {
  namespace ui = orbit::ps5::ui_state;
  std::cout << "Running ORBIT Phase 2.2A UI state & snapshot host tests...\n";

  // 1. Honest status derivation across all runtime states.
  {
    orbit::ps5::OrbitUiSnapshot snap;
    auto uninit = ui::derive_runtime_status(false, false, false, false, "", "", snap);
    assert(uninit.is_loading && !uninit.is_ready);
    assert(uninit.title == "Initializing");

    snap.initialized = true;
    auto failed = ui::derive_runtime_status(false, true, false, true, "Qwen3.5", "", snap);
    assert(failed.is_error && !failed.is_ready);
    assert(failed.title == "Runtime Error");

    auto loading = ui::derive_runtime_status(true, false, false, true, "Qwen3.5", "Loading weights", snap);
    assert(loading.is_loading && !loading.is_ready);
    assert(loading.detail == "Loading weights");

    auto no_model = ui::derive_runtime_status(false, false, false, false, "", "", snap);
    assert(no_model.is_offline && !no_model.is_ready);
    assert(no_model.title == "No Model Loaded");

    snap.endpoint_state = orbit::EndpointState::Connected;
    auto ready = ui::derive_runtime_status(false, false, true, true, "Qwen3.5", "", snap);
    assert(ready.is_ready && !ready.is_error && !ready.is_offline);
    assert(ready.title == "Connected");

    snap.busy = true;
    snap.core_state = orbit::CoreState::Speaking;
    auto streaming = ui::derive_runtime_status(false, false, true, true, "Qwen3.5", "", snap);
    assert(streaming.severity == ui::RuntimeSeverity::active);
    assert(streaming.title == "Responding");
    assert(!streaming.is_offline);

    auto busy_offline = ui::derive_runtime_status(false, false, false, false, "", "", snap);
    assert(busy_offline.is_offline);

    snap.busy = false;
    snap.last_error = "HTTP 500 from loopback";
    auto err = ui::derive_runtime_status(false, false, true, true, "Qwen3.5", "", snap);
    assert(err.is_error && !err.is_ready);
    assert(err.detail == "HTTP 500 from loopback");
    pass("derive_runtime_status() reports honest loading/error/offline/connected/streaming states");
  }

  // 2. Tone helpers and explicit offline message badge.
  {
    assert(std::string(ui::tone_display_label("quiet_jarvis")) == "Quiet Jarvis");
    assert(ui::next_tone_key("quiet_jarvis") == "tactical_coop");
    assert(ui::next_tone_key("concise_coach") == "quiet_jarvis");

    orbit::ChatMessage user_msg;
    user_msg.role = orbit::MessageRole::User;
    assert(ui::format_message_badge(user_msg) == "You");

    orbit::ChatMessage fb_msg;
    fb_msg.role = orbit::MessageRole::Assistant;
    fb_msg.is_fallback = true;
    assert(ui::format_message_badge(fb_msg).find("OFFLINE") != std::string::npos);

    orbit::ChatMessage live_msg;
    live_msg.role = orbit::MessageRole::Assistant;
    live_msg.model_id = "qwen3.5-0.8b";
    assert(ui::format_message_badge(live_msg).find("qwen3.5-0.8b") != std::string::npos);

    assert(ui::single_line_preview("line1\n  line2\tline3", 64) == "line1 line2 line3");
    pass("Tone preset helpers, explicit OFFLINE badge, and preview formatting");
  }

  // 3. Live OrbitUiSnapshot streaming delta, memory add/delete, and tone persistence.
  {
    const std::string root = make_temp_dir();
    PausedSseServer server;
    orbit::ps5::OrbitApp app;
    std::string err;
    assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));

    assert(app.set_tone("lore_archivist", err));
    assert(app.tone() == "lore_archivist");
    assert(app.ui_snapshot().tone == "lore_archivist");
    pass("OrbitApp::set_tone() updates tone() and ui_snapshot()");

    assert(app.remember("Keep subtitles enabled", "preference", true, err));
    assert(app.remember("Temporary note", "general", false, err));
    auto mem_snap = app.ui_snapshot();
    assert(mem_snap.memories.size() == 2);
    const std::string del_id = mem_snap.memories[1].id;
    assert(app.forget_memory(del_id, err));
    mem_snap = app.ui_snapshot();
    assert(mem_snap.memories.size() == 1);
    assert(mem_snap.memories[0].text == "Keep subtitles enabled");
    pass("OrbitApp::forget_memory() deletes entry and refreshes ui_snapshot().memories");

    app.sync_runtime_endpoint(server.port(), "qwen3.5-ui-mock", "", true);
    std::string reject;
    assert(app.submit_ask_async("Stream test", &reject));

    bool saw_chunk1 = false;
    for (int i = 0; i < 200; ++i) {
      const auto mid = app.ui_snapshot();
      if (mid.busy && mid.active_prompt == "Stream test" &&
          mid.streaming_text.find("Chunk one ") != std::string::npos) {
        assert(mid.core_state == orbit::CoreState::Speaking);
        saw_chunk1 = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    server.release();
    while (app.is_busy()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(saw_chunk1);

    const auto done = app.ui_snapshot();
    assert(!done.busy);
    assert(done.active_prompt.empty());
    assert(done.streaming_text.empty());
    assert(done.visible_messages.size() == 2);
    assert(done.visible_messages[0].content == "Stream test");
    assert(done.visible_messages[1].content == "Chunk one complete.");
    assert(!done.visible_messages[1].is_fallback);
    assert(done.observation_state == orbit::ObservationState::Disabled);
    pass("OrbitApp::ui_snapshot() exposes live streaming deltas then finalizes history");

    app.shutdown();
    remove_temp_dir(root);
  }

  // 4. Phase 2.4C observation status derivation & timestamp formatting.
  {
    orbit::ps5::OrbitUiSnapshot snap;
    snap.observation_state = orbit::ObservationState::Disabled;
    auto v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Off" && !v.is_active && !v.is_error);

    snap.observation_state = orbit::ObservationState::Paused;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Paused" && v.is_warning && !v.is_active);

    snap.observation_state = orbit::ObservationState::Observing;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Active" && v.is_active && !v.is_warning);

    snap.observation_elevated_pressure = true;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Active (reduced)" && v.is_active && v.is_warning);
    snap.observation_elevated_pressure = false;

    snap.observation_state = orbit::ObservationState::Processing;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Processing" && v.is_active);

    snap.observation_state = orbit::ObservationState::Unavailable;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Unavailable" && v.is_error);

    snap.observation_state = orbit::ObservationState::MemoryLimited;
    snap.observation_memory_limited = true;
    v = ui::derive_visual_status(snap);
    assert(v.badge == "Observe: Low mem" && v.state_label == "Memory Limited" && v.is_warning);

    assert(ui::format_observation_timestamp(0) == "none");
    assert(ui::format_observation_timestamp(3661000) == "01:01:01");
    pass("derive_visual_status() covers all 6 ObservationController states honestly");
  }

  // 5. Phase 2.5E compact knowledge status badge derivation.
  {
    orbit::ps5::OrbitUiSnapshot snap;
    assert(ui::derive_knowledge_status(snap).badge == "KB: None");
    snap.active_game_knowledge_status = "empty";
    assert(ui::derive_knowledge_status(snap).badge == "KB: Empty");
    snap.active_game_knowledge_status = "unavailable";
    assert(ui::derive_knowledge_status(snap).is_warning);
    snap.active_game_knowledge_status = "skipped";
    assert(ui::derive_knowledge_status(snap).badge == "KB: Skipped");
    snap.active_game_knowledge_status = "ready";
    snap.knowledge_entry_count = 42;
    assert(ui::derive_knowledge_status(snap).badge == "KB: Ready (42)");
    snap.last_retrieved_refs = 2;
    assert(ui::derive_knowledge_status(snap).badge == "KB: 2 refs");
    snap.last_retrieval_skipped = true;
    assert(ui::derive_knowledge_status(snap).badge == "KB: Skipped");
    assert(ui::derive_knowledge_status(snap).is_warning);
    pass("derive_knowledge_status() reports active-game knowledge status honestly");
  }

  // 6. Phase 2.5F Case P: LibraryCursorState navigation, focus, modals, chat_line & formatters.
  {
    assert(std::string(ui::spoiler_display_label(orbit::SpoilerLevel::None)) == "No spoilers");
    assert(std::string(ui::spoiler_display_label(orbit::SpoilerLevel::Mid)) == "Mid-game spoilers");
    assert(std::string(ui::spoiler_display_label(orbit::SpoilerLevel::Late)) == "Late-game spoilers");
    assert(ui::next_spoiler_level(orbit::SpoilerLevel::None) == orbit::SpoilerLevel::Mid);
    assert(ui::next_spoiler_level(orbit::SpoilerLevel::Mid) == orbit::SpoilerLevel::Late);
    assert(ui::next_spoiler_level(orbit::SpoilerLevel::Late) == orbit::SpoilerLevel::None);
    assert(std::string(ui::spoiler_description(orbit::SpoilerLevel::None)).find("metadata") != std::string::npos);

    assert(ui::format_storage_bytes(512) == "512 B");
    assert(ui::format_storage_bytes(2048) == "2.0 KB");
    assert(ui::format_storage_bytes(5ull * 1024ull * 1024ull) == "5.0 MB");

    assert(std::string(ui::index_status_label("ready")) == "Indexed");
    assert(std::string(ui::index_status_label("stale")) == "Stale");
    assert(std::string(ui::index_status_label("unavailable")) == "Unavailable");
    assert(std::string(ui::index_status_label("none")) == "Not indexed");

    assert(std::string(ui::inbox_status_label(orbit::ps5::InboxPackStatus::DuplicatePack)) == "Duplicate pack");
    assert(std::string(ui::inbox_status_label(orbit::ps5::InboxPackStatus::UpdateAvailable)) == "Update available");
    assert(std::string(ui::import_phase_label(orbit::ps5::KnowledgeImportUiPhase::Importing)) == "Import in progress");
    assert(std::string(ui::import_phase_label(orbit::ps5::KnowledgeImportUiPhase::Cancelled)) == "Cancelled");

    orbit::ps5::OrbitUiSnapshot ksnap;
    assert(ui::derive_knowledge_status(ksnap).chat_line.empty());
    ksnap.active_game_knowledge_status = "ready";
    ksnap.knowledge_entry_count = 10;
    assert(ui::derive_knowledge_status(ksnap).chat_line == "Game knowledge available");
    ksnap.last_retrieved_refs = 1;
    assert(ui::derive_knowledge_status(ksnap).chat_line == "1 reference retrieved");
    ksnap.last_retrieved_refs = 3;
    assert(ui::derive_knowledge_status(ksnap).chat_line == "3 references retrieved");
    ksnap.last_retrieved_refs = 0;
    ksnap.last_retrieval_reason = "No relevant references found";
    assert(ui::derive_knowledge_status(ksnap).chat_line == "No relevant references found");
    ksnap.last_retrieval_skipped = true;
    ksnap.last_retrieval_reason = "memory_pressure";
    assert(ui::derive_knowledge_status(ksnap).chat_line.find("skipped") != std::string::npos);

    ui::LibraryCursorState cur;
    assert(cur.section == 0 && !cur.in_list);
    cur.move_down(3, 2);
    assert(cur.section == 1 && !cur.in_list);
    cur.move_up(3, 2);
    assert(cur.section == 0);
    cur.in_list = true;
    cur.move_down(3, 2);
    cur.move_down(3, 2);
    cur.move_down(3, 2);  // clamped at 2
    assert(cur.game_cursor == 2);
    assert(ui::LibraryCursorState::first_visible(5, 10, 4) == 3);
    assert(ui::LibraryCursorState::first_visible(0, 3, 5) == 0);

    // Modal blocks navigation and Circle unwinds innermost layer first.
    cur.detail_open = true;
    cur.confirm_delete = true;
    cur.move_up(3, 2);
    assert(cur.game_cursor == 2);
    assert(cur.go_back() && !cur.confirm_delete && cur.detail_open);
    assert(cur.go_back() && !cur.detail_open && cur.in_list);
    assert(cur.go_back() && !cur.in_list);
    assert(!cur.go_back());

    cur.confirm_delete = true;
    cur.detail_open = true;
    cur.clamp(0, 0);
    assert(!cur.confirm_delete && !cur.detail_open && cur.game_cursor == 0);
    pass("P: LibraryCursorState navigation, modal unwind, spoiler helpers, formatters, and chat_line");
  }

  std::cout << "All " << g_passed << " ORBIT Phase 2.2A/2.4C/2.5E/2.5F UI host tests passed!\n";
  return 0;
}
