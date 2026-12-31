// Host integration tests for ORBIT Phase 2.5F Game Library & Knowledge Management.
// Covers Cases A-O, Q, and R (Case P UI navigation & focus lives in orbit_ui_host_test.cpp).
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "orbit_app.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_lib_test_XXXXXX";
  char* dir = ::mkdtemp(tmpl);
  assert(dir != nullptr);
  return std::string(dir);
}

void remove_temp_dir(const std::string& dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

void ensure_dir(const std::string& path) {
  ::mkdir(path.c_str(), 0755);
}

void write_file(const std::string& path, const std::string& content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(out.is_open());
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
}

std::string read_file(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) return {};
  std::ostringstream oss;
  oss << in.rdbuf();
  return oss.str();
}

orbit::MemorySnapshot make_measured_mem(std::uint64_t direct_free_mb, std::uint64_t flex_free_mb) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mb * 1024ull * 1024ull);
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(8192ull * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(flex_free_mb * 1024ull * 1024ull);
  snap.flexible_total = orbit::MeasuredBytes::from_measured(1024ull * 1024ull * 1024ull);
  snap.source = "mock";
  return snap;
}

std::string make_json_pack(const std::string& game_id,
                           const std::string& display_name,
                           const std::string& version,
                           const std::string& platform_field,
                           const std::string& entries_json,
                           const std::string& source = "community-test",
                           const std::string& license = "CC-BY-4.0") {
  std::ostringstream oss;
  oss << "{\n"
      << "  \"format_version\": 1,\n"
      << "  \"game_id\": \"" << game_id << "\",\n"
      << "  \"display_name\": \"" << display_name << "\",\n"
      << "  \"content_version\": \"" << version << "\",\n";
  if (!platform_field.empty()) {
    oss << "  \"platform\": \"" << platform_field << "\",\n";
  }
  oss << "  \"description\": \"Test offline guide pack for " << display_name << "\",\n"
      << "  \"source\": \"" << source << "\",\n"
      << "  \"license\": \"" << license << "\",\n"
      << "  \"entries\": " << entries_json << "\n"
      << "}\n";
  return oss.str();
}

// Loopback OpenAI-compatible mock that captures request bodies so tests can
// verify prompt fencing, game isolation, spoiler filtering, and multimodal requests.
class CaptureMockServer {
 public:
  CaptureMockServer() {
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

  ~CaptureMockServer() {
    stop_.store(true);
    ::shutdown(listen_fd_, SHUT_RDWR);
    ::close(listen_fd_);
    if (thread_.joinable()) thread_.join();
  }

  std::uint16_t port() const { return port_; }

  std::string last_chat_body() const {
    std::lock_guard<std::mutex> lock(mu_);
    return last_chat_body_;
  }

  std::size_t chat_requests() const {
    std::lock_guard<std::mutex> lock(mu_);
    return chat_requests_;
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
      std::size_t expected_total = 0;
      while (true) {
        ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        const auto hdr_end = req.find("\r\n\r\n");
        if (hdr_end != std::string::npos) {
          if (expected_total == 0) {
            std::size_t cl_val = 0;
            const auto pos = req.find("Content-Length:");
            if (pos != std::string::npos && pos < hdr_end) {
              cl_val = static_cast<std::size_t>(std::strtoull(req.c_str() + pos + 15, nullptr, 10));
            }
            const auto pos_low = req.find("content-length:");
            if (cl_val == 0 && pos_low != std::string::npos && pos_low < hdr_end) {
              cl_val = static_cast<std::size_t>(std::strtoull(req.c_str() + pos_low + 15, nullptr, 10));
            }
            expected_total = hdr_end + 4 + cl_val;
          }
          if (req.size() >= expected_total) break;
        }
      }

      if (req.find("GET /v1/models ") == 0) {
        const std::string json =
            "{\"object\":\"list\",\"data\":[{\"id\":\"qwen3.5-mock\",\"object\":\"model\"}]}";
        std::ostringstream oss;
        oss << "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
            << json.size() << "\r\nConnection: close\r\n\r\n" << json;
        const std::string resp = oss.str();
        (void)::send(client, resp.data(), resp.size(), 0);
      } else if (req.find("POST /v1/chat/completions ") == 0) {
        const auto hdr_end = req.find("\r\n\r\n");
        const std::string body = hdr_end != std::string::npos ? req.substr(hdr_end + 4) : std::string{};
        {
          std::lock_guard<std::mutex> lock(mu_);
          last_chat_body_ = body;
          ++chat_requests_;
        }
        const bool want_stream = body.find("\"stream\":true") != std::string::npos ||
                                 body.find("\"stream\": true") != std::string::npos;
        if (want_stream) {
          const std::string hdr =
              "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n";
          const std::string sse =
              "data: {\"model\":\"qwen3.5-mock\",\"choices\":[{\"delta\":{\"content\":\"Mock reply ok.\"}}]}\n\n"
              "data: [DONE]\n\n";
          (void)::send(client, hdr.data(), hdr.size(), 0);
          (void)::send(client, sse.data(), sse.size(), 0);
        } else {
          const std::string json =
              "{\"id\":\"cmp-1\",\"model\":\"qwen3.5-mock\",\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":\"Mock reply ok.\"}}]}";
          std::ostringstream oss;
          oss << "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
              << json.size() << "\r\nConnection: close\r\n\r\n" << json;
          const std::string resp = oss.str();
          (void)::send(client, resp.data(), resp.size(), 0);
        }
      }
      ::close(client);
    }
  }

  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
  mutable std::mutex mu_;
  std::string last_chat_body_;
  std::size_t chat_requests_ = 0;
};

// Minimal valid 1x1 RGB PNG bytes for multimodal request construction test (Case R).
std::vector<std::uint8_t> make_1x1_png() {
  return {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
      0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
      0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE,
      0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41, 0x54,
      0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00, 0x00, 0x03, 0x01, 0x01, 0x00,
      0x18, 0xDD, 0x8D, 0xB0,
      0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44,
      0xAE, 0x42, 0x60, 0x82
  };
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.5F Game Library & Knowledge Management tests (Cases A-O, Q, R)...\n";

  const std::string root = make_temp_dir();
  CaptureMockServer server;

  {
    orbit::ps5::OrbitApp app;
    std::string err;
    assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
    app.sync_runtime_endpoint(server.port(), "qwen3.5-mock", "", true);
    app.update_memory_snapshot(make_measured_mem(4096, 512));

    // Case A: Empty game library.
    {
      app.refresh_game_library();
      const auto snap = app.ui_snapshot();
      assert(snap.library_games.empty());
      assert(snap.inbox_packs.empty());
      assert(snap.active_game_id.empty());
      assert(snap.active_game_title.empty());
      assert(snap.active_game_knowledge_status == "none");
      assert(snap.knowledge_spoiler_level == orbit::SpoilerLevel::None);
      pass("A: Empty game library starts clean with no active game and default None spoiler filter");
    }

    const std::string inbox_dir = app.ui_snapshot().knowledge_inbox_dir;
    assert(!inbox_dir.empty());
    ensure_dir(inbox_dir);

    // Case G: Knowledge inbox discovery (supported, unsupported, hidden dotfile, subdir, symlink).
    {
      const std::string er_json = make_json_pack(
          "elden-ring", "Elden Ring", "1.0.0", "",
          R"([
            {"id":"er-margit-early","title":"Margit Stagger","content":"Heavy jump attacks and guard counters stagger Margit reliably in phase one.","category":"boss","spoiler_level":"none","tags":["margit","limgrave"]},
            {"id":"er-radahn-mid","title":"Radahn Mid-Game Festival","content":"Summon Blaidd and Alexander during the Radahn festival in Caelid.","category":"boss","spoiler_level":"mid","tags":["radahn","caelid"]},
            {"id":"er-ending-late","title":"Elden Beast Ending","content":"Elden Beast awaits inside the Erdtree after defeating Radagon.","category":"lore","spoiler_level":"late","tags":["ending","radagon"]}
          ])");
      const std::string cp_json = make_json_pack(
          "cyberpunk-2077", "Cyberpunk 2077", "2.1.0", "PS5",
          R"([
            {"id":"cp-sandevistan","title":"Sandevistan Timing","content":"Use Apogee Sandevistan to slow combat time and flank heavy turrets.","category":"build","spoiler_level":"none","tags":["cyberware","sandevistan"]},
            {"id":"cp-phantom-mid","title":"Dogtown Checkpoint","content":"Sneak through the Dogtown parking structure to bypass Barghest patrols.","category":"quest","spoiler_level":"mid","tags":["dogtown"]}
          ])");

      write_file(inbox_dir + "/elden_ring.json", er_json);
      write_file(inbox_dir + "/cyberpunk.json", cp_json);
      write_file(inbox_dir + "/notes.jsonl", "{\"id\":\"j1\",\"title\":\"T\",\"content\":\"C\"}\n");
      write_file(inbox_dir + "/guide.md", "# Section\n\nUseful tip text.\n");
      write_file(inbox_dir + "/tips.txt", "Plain text tip.\n");
      write_file(inbox_dir + "/archive.bin", "unsupported binary");
      write_file(inbox_dir + "/.hidden.json", "{}");
      ensure_dir(inbox_dir + "/subdir");
      assert(::symlink((inbox_dir + "/elden_ring.json").c_str(),
                       (inbox_dir + "/link.json").c_str()) == 0);

      const auto packs = app.scan_knowledge_inbox();
      bool saw_er = false, saw_cp = false, saw_jsonl = false, saw_md = false, saw_txt = false, saw_bin = false;
      for (const auto& p : packs) {
        assert(p.filename != ".hidden.json");
        assert(p.filename != "subdir");
        assert(p.filename != "link.json");
        if (p.filename == "elden_ring.json") { saw_er = true; assert(p.supported_format); }
        if (p.filename == "cyberpunk.json") { saw_cp = true; assert(p.supported_format); }
        if (p.filename == "notes.jsonl") { saw_jsonl = true; assert(p.supported_format); }
        if (p.filename == "guide.md") { saw_md = true; assert(p.supported_format); }
        if (p.filename == "tips.txt") { saw_txt = true; assert(p.supported_format); }
        if (p.filename == "archive.bin") { saw_bin = true; assert(!p.supported_format); }
      }
      assert(saw_er && saw_cp && saw_jsonl && saw_md && saw_txt && saw_bin);
      pass("G: Knowledge inbox discovers supported/unsupported packs and ignores hidden/dir/symlink entries");
    }

    // Case H: Valid validation & import workflow.
    {
      const auto v_er = app.validate_inbox_pack("elden_ring.json");
      assert(v_er.has_result);
      assert(v_er.status == orbit::ps5::InboxPackStatus::Valid);
      assert(v_er.game_id == "elden-ring");
      assert(v_er.entry_count == 3);

      const auto res_er = app.import_inbox_pack_sync("elden_ring.json", false);
      assert(res_er.ok);
      assert(res_er.game_id == "elden-ring");
      assert(res_er.entries_imported == 3);

      const auto res_cp = app.import_inbox_pack_sync("cyberpunk.json", false);
      assert(res_cp.ok);
      assert(res_cp.game_id == "cyberpunk-2077");
      assert(res_cp.entries_imported == 2);
      pass("H: Valid pack validation and atomic import succeed and populate store");
    }

    // Case B: Multiple registered games with accurate metadata (never inventing platform).
    {
      app.refresh_game_library();
      const auto snap = app.ui_snapshot();
      assert(snap.library_games.size() == 2);
      bool checked_er = false, checked_cp = false;
      for (const auto& g : snap.library_games) {
        if (g.game_id == "elden-ring") {
          checked_er = true;
          assert(g.display_name == "Elden Ring");
          assert(g.platform.empty());  // Must NOT invent missing platform!
          assert(g.content_version == "1.0.0");
          assert(g.entry_count == 3);
          assert(g.storage_bytes > 0);
          assert(!g.is_active);
        } else if (g.game_id == "cyberpunk-2077") {
          checked_cp = true;
          assert(g.display_name == "Cyberpunk 2077");
          assert(g.platform == "PS5");
          assert(g.content_version == "2.1.0");
          assert(g.entry_count == 2);
          assert(g.storage_bytes > 0);
        }
      }
      assert(checked_er && checked_cp);

      const auto det_er = app.inspect_game_details("elden-ring");
      assert(det_er.found);
      assert(det_er.source == "community-test");
      assert(det_er.license == "CC-BY-4.0");
      assert(det_er.spoilers.none_count == 1);
      assert(det_er.spoilers.mid_count == 1);
      assert(det_er.spoilers.late_count == 1);
      assert(det_er.metadata_healthy);
      pass("B: Multiple games list accurate metadata, spoiler counts, and omit missing platform");
    }

    // Case I: Invalid import workflow (malformed JSON, traversal filename, unsupported format).
    {
      write_file(inbox_dir + "/broken.json", "{ not valid json");
      const auto v_bad = app.validate_inbox_pack("broken.json");
      assert(v_bad.status == orbit::ps5::InboxPackStatus::Invalid);
      assert(!v_bad.errors.empty());

      const auto r_bad = app.import_inbox_pack_sync("broken.json", false);
      assert(!r_bad.ok);

      const auto v_trav = app.validate_inbox_pack("../elden_ring.json");
      assert(v_trav.status == orbit::ps5::InboxPackStatus::Invalid);

      const auto r_unsup = app.import_inbox_pack_sync("archive.bin", false);
      assert(!r_unsup.ok);

      assert(app.ui_snapshot().library_games.size() == 2);
      pass("I: Invalid, malformed, traversal, and unsupported packs are rejected cleanly");
    }

    // Case J: Duplicate & update handling (no silent overwrite).
    {
      const auto v_dup = app.validate_inbox_pack("elden_ring.json");
      assert(v_dup.status == orbit::ps5::InboxPackStatus::DuplicatePack);

      const auto r_refuse = app.import_inbox_pack_sync("elden_ring.json", false);
      assert(!r_refuse.ok);

      // Modify pack on disk -> UpdateAvailable.
      const std::string er_v2 = make_json_pack(
          "elden-ring", "Elden Ring", "1.1.0", "",
          R"([
            {"id":"er-margit-early","title":"Margit Stagger Updated","content":"Heavy jump attacks and guard counters stagger Margit reliably in phase one. Watch the delayed cane swing.","category":"boss","spoiler_level":"none","tags":["margit","limgrave"]},
            {"id":"er-radahn-mid","title":"Radahn Mid-Game Festival","content":"Summon Blaidd and Alexander during the Radahn festival in Caelid.","category":"boss","spoiler_level":"mid","tags":["radahn","caelid"]},
            {"id":"er-ending-late","title":"Elden Beast Ending","content":"Elden Beast awaits inside the Erdtree after defeating Radagon.","category":"lore","spoiler_level":"late","tags":["ending","radagon"]}
          ])");
      write_file(inbox_dir + "/elden_ring_v2.json", er_v2);
      const auto v_upd = app.validate_inbox_pack("elden_ring_v2.json");
      assert(v_upd.status == orbit::ps5::InboxPackStatus::UpdateAvailable);

      const auto r_no_upd = app.import_inbox_pack_sync("elden_ring_v2.json", false);
      assert(!r_no_upd.ok);
      assert(app.inspect_game_details("elden-ring").summary.content_version == "1.0.0");

      const auto r_upd = app.import_inbox_pack_sync("elden_ring_v2.json", true);
      assert(r_upd.ok);
      assert(r_upd.updated_existing);
      assert(app.inspect_game_details("elden-ring").summary.content_version == "1.1.0");
      pass("J: Duplicate packs detected; updates require explicit allow_update and preserve version otherwise");
    }

    // Case C: Game selection by ID and exact display name.
    {
      assert(app.set_active_game("Elden Ring", err));
      assert(app.ui_snapshot().active_game_id == "elden-ring");
      assert(app.ui_snapshot().active_game_title == "Elden Ring");

      assert(app.set_active_game("cyberpunk-2077", err));
      assert(app.ui_snapshot().active_game_id == "cyberpunk-2077");
      assert(app.ui_snapshot().active_game_title == "Cyberpunk 2077");
      assert(!app.set_active_game("does-not-exist", err));
      pass("C: set_active_game matches registered knowledge packs by display name or ID");
    }

    // Case L: Index rebuild (non-active game stays unloaded from RAM; active loads/rebuilds cleanly).
    {
      assert(app.rebuild_game_index("elden-ring", err));
      const auto det_er = app.inspect_game_details("elden-ring");
      assert(det_er.summary.index_status == "ready");
      assert(det_er.summary.index_disk_bytes > 0);
      assert(!det_er.index_loaded_in_ram);  // Cyberpunk is active; Elden Ring must not stay resident!

      assert(app.rebuild_game_index("cyberpunk-2077", err));
      const auto det_cp = app.inspect_game_details("cyberpunk-2077");
      assert(det_cp.summary.index_status == "ready");
      assert(det_cp.summary.index_disk_bytes > 0);
      pass("L: Index rebuild creates on-disk index while keeping non-active game unloaded from RAM");
    }

    // Case D, F, Q: Active game switching, cross-game isolation, and Phase 2.5E inference integration.
    {
      assert(app.set_active_game("elden-ring", err));
      const auto res1 = app.ask_sync("How do I stagger Margit?");
      assert(res1.ok && !res1.assistant_message.is_fallback);
      const std::string body1 = server.last_chat_body();
      assert(body1.find("Margit Stagger Updated") != std::string::npos);
      assert(body1.find("Sandevistan") == std::string::npos);
      assert(app.ui_snapshot().last_retrieved_refs >= 1);
      const std::size_t hist_after_er = app.ui_snapshot().messages_count;
      assert(hist_after_er == 2);

      // Switch to Cyberpunk 2077 -> history preserved, refs cleared, next query isolated.
      assert(app.set_active_game("cyberpunk-2077", err));
      assert(app.ui_snapshot().messages_count == hist_after_er);
      assert(app.ui_snapshot().last_retrieved_refs == 0);
      assert(!app.inspect_game_details("elden-ring").index_loaded_in_ram);

      const auto res2 = app.ask_sync("Tell me about Sandevistan timing and Margit");
      assert(res2.ok && !res2.assistant_message.is_fallback);
      const std::string body2 = server.last_chat_body();
      assert(body2.find("Apogee Sandevistan") != std::string::npos);
      assert(body2.find("Margit Stagger Updated") == std::string::npos);
      assert(body2.find("Dogtown Checkpoint") == std::string::npos);  // Mid spoiler blocked by default!
      pass("D/F/Q: Switching games preserves chat history, enforces cross-game isolation, and keeps 2.5E active");
    }

    // Case E: Clearing active game unloads index without suspending cache or losing history.
    {
      const std::size_t hist_before = app.ui_snapshot().messages_count;
      assert(app.clear_active_game(err));
      const auto snap = app.ui_snapshot();
      assert(snap.active_game_id.empty());
      assert(snap.active_game_knowledge_status == "none");
      assert(snap.messages_count == hist_before);
      assert(!app.inspect_game_details("cyberpunk-2077").index_loaded_in_ram);

      // Re-activating must still retrieve normally (cache was NOT suspended).
      assert(app.set_active_game("elden-ring", err));
      const auto res = app.ask_sync("How do I stagger Margit?");
      assert(res.ok && !res.assistant_message.is_fallback);
      assert(server.last_chat_body().find("Margit Stagger Updated") != std::string::npos);
      pass("E: clear_active_game unloads index, preserves history, and leaves cache usable on re-activation");
    }

    // Case N: Spoiler preference changes apply immediately and persist across restart.
    {
      assert(app.set_active_game("elden-ring", err));
      // Default None: Mid and Late must be filtered out.
      (void)app.ask_sync("Tell me about Radahn festival and Elden Beast ending");
      {
        const std::string body = server.last_chat_body();
        assert(body.find("Blaidd and Alexander") == std::string::npos);
        assert(body.find("Radagon") == std::string::npos);
      }

      // Mid: Radahn allowed, Elden Beast Late still blocked.
      assert(app.set_spoiler_level(orbit::SpoilerLevel::Mid, err));
      assert(app.spoiler_level() == orbit::SpoilerLevel::Mid);
      (void)app.ask_sync("Tell me about Radahn festival and Elden Beast ending");
      {
        const std::string body = server.last_chat_body();
        assert(body.find("Blaidd and Alexander") != std::string::npos);
        assert(body.find("Radagon") == std::string::npos);
      }

      // Late: Both allowed.
      assert(app.set_spoiler_level(orbit::SpoilerLevel::Late, err));
      assert(app.spoiler_level() == orbit::SpoilerLevel::Late);
      (void)app.ask_sync("Tell me about Radahn festival and Elden Beast ending");
      {
        const std::string body = server.last_chat_body();
        assert(body.find("Blaidd and Alexander") != std::string::npos);
        assert(body.find("Radagon") != std::string::npos);
      }

      // Verify persisted in orbit_config.json.
      const std::string cfg_text = read_file(root + "/orbit_config.json");
      assert(cfg_text.find("knowledge_max_spoiler") != std::string::npos);
      assert(cfg_text.find("late") != std::string::npos);
      pass("N: Spoiler filter applies immediately to retrieval and writes to orbit_config.json");
    }

    // Case K: Import cancellation on a larger JSONL pack.
    {
      std::ostringstream big;
      for (int i = 0; i < 1200; ++i) {
        big << "{\"id\":\"bulk-" << i << "\",\"title\":\"Entry " << i
            << "\",\"content\":\"Detailed strategy text for bulk test item number " << i
            << " covering timing, positioning, dodging, and stamina management in combat.\"}\n";
      }
      write_file(inbox_dir + "/bulk_cancel.jsonl", big.str());

      assert(app.start_inbox_pack_import("bulk_cancel.jsonl", false, err, "bulk-game", "Bulk Game"));
      app.cancel_knowledge_import();

      for (int i = 0; i < 400 && app.is_knowledge_import_active(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      assert(!app.is_knowledge_import_active());
      const auto imp = app.ui_snapshot().knowledge_import;
      assert(imp.phase == orbit::ps5::KnowledgeImportUiPhase::Cancelled ||
             imp.phase == orbit::ps5::KnowledgeImportUiPhase::Completed);
      if (imp.phase == orbit::ps5::KnowledgeImportUiPhase::Cancelled) {
        assert(!app.inspect_game_details("bulk-game").found);
      }
      pass("K: Background import cancellation completes safely without corrupting existing library");
    }

    // Case O: ResourceManager pressure handling (Elevated allowed, Critical refuses import & rebuild).
    {
      app.update_memory_snapshot(make_measured_mem(640, 192));  // Elevated
      assert(app.resource_manager().pressure_level() == orbit::PressureLevel::Elevated);
      assert(app.set_active_game("elden-ring", err));
      const auto r_elev = app.ask_sync("Margit stagger");
      assert(r_elev.ok && !r_elev.assistant_message.is_fallback);

      app.update_memory_snapshot(make_measured_mem(128, 32));   // Critical
      assert(app.resource_manager().pressure_level() == orbit::PressureLevel::Critical);
      assert(!app.rebuild_game_index("elden-ring", err));
      assert(!err.empty());
      assert(!app.start_inbox_pack_import("guide.md", false, err, "md-game", "MD Game"));
      assert(!err.empty());

      // Restore healthy memory.
      app.update_memory_snapshot(make_measured_mem(4096, 512));
      assert(app.resource_manager().pressure_level() == orbit::PressureLevel::Normal);
      pass("O: ResourceManager pressure blocks import and rebuild under Critical memory");
    }

    // Case R: Existing multimodal request construction remains functional (honest unready fallback).
    {
      orbit::MultimodalCapability cap;
      cap.vision_model_loaded = false;
      cap.projector_loaded = false;
      cap.reason = "No mmproj loaded";
      app.set_multimodal_capability(cap);

      auto png = std::make_shared<const std::vector<std::uint8_t>>(make_1x1_png());
      orbit::VisualFrame frame;
      frame.id = 1;
      frame.source = orbit::VisualSource::LocalCaptureDir;
      frame.metadata.format = orbit::ImageFormat::Png;
      frame.metadata.width = 1;
      frame.metadata.height = 1;
      frame.metadata.size_bytes = png->size();
      frame.metadata.mime_type = "image/png";
      frame.metadata.extension = ".png";
      frame.timestamp_ms = 123456;
      frame.label = "test.png";
      frame.encoded_bytes = png;

      orbit::MultimodalPromptConfig mm_cfg;
      mm_cfg.max_frames = 1;
      const std::vector<orbit::VisualFrame> explicit_frames{frame};
      const auto mm_res = app.ask_with_visual_context_full(
          "What is on screen?", mm_cfg, 123500, nullptr, &explicit_frames);
      assert(mm_res.diagnostics.used_text_only_fallback);
      assert(mm_res.response.ok);
      assert(!app.multimodal_diagnostics().empty());
      pass("R: Existing multimodal pipeline remains functional and falls back honestly without mmproj");
    }

    // Case M: Game deletion (confirmed=false fails closed; confirmed=true deletes only target).
    {
      assert(app.remember("Keep this player memory", "preference", true, err));
      const std::size_t mem_before = app.ui_snapshot().memories.size();
      const std::size_t msgs_before = app.ui_snapshot().messages_count;

      assert(!app.remove_game_knowledge("elden-ring", false, err));
      assert(app.inspect_game_details("elden-ring").found);

      assert(app.set_active_game("elden-ring", err));
      assert(app.remove_game_knowledge("elden-ring", true, err));
      assert(!app.inspect_game_details("elden-ring").found);
      assert(app.ui_snapshot().active_game_id.empty());
      assert(app.inspect_game_details("cyberpunk-2077").found);
      assert(app.ui_snapshot().memories.size() == mem_before);
      assert(app.ui_snapshot().messages_count == msgs_before);
      pass("M: Game deletion requires confirmation, clears active game, preserves other games/memory/history");
    }

    app.shutdown();
  }

  // Verify spoiler setting persists across full OrbitApp restart (part of Case N).
  {
    orbit::ps5::OrbitApp app2;
    std::string err;
    assert(app2.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
    assert(app2.spoiler_level() == orbit::SpoilerLevel::Late);
    assert(app2.ui_snapshot().knowledge_spoiler_level == orbit::SpoilerLevel::Late);
    app2.shutdown();
    pass("N (reload): Spoiler preference persists across OrbitApp shutdown and re-init");
  }

  remove_temp_dir(root);
  std::cout << "All " << g_passed << " ORBIT Phase 2.5F Game Library tests passed!\n";
  return 0;
}
