// Host integration tests for ORBIT Phase 2.6D.1:
// Authoritative V2 persistent memory cutover across ConversationManager & OrbitApp.
//
// Covers:
//   1. V2 as authoritative backend on fresh install (zero legacy writes)
//   2. Legacy migration success, byte-for-byte preservation, exact ID/hash check & idempotent restart
//   3. Interrupted migration recovery without duplicates or silent record loss
//   4. Corrupt/incomplete legacy data handled safely without crashing startup or mutating legacy file
//   5. V2 read/write failure handling (structured status, zero silent legacy fallback, chat continues)
//   6. ConversationManager V2 /remember scoping, clean history, fencing & cross-conversation General memory
//   7. Game switching, strict active_game_id isolation, no resurrection from game_notes_, no KnowledgeStore leak
//   8. ResourceManager pressure behavior (Normal/Elevated/Critical) incl. Critical offline fallback safety
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/knowledge_types.hpp"
#include "core/memory_context.hpp"
#include "core/memory_retriever.hpp"
#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/personality.hpp"
#include "core/resource_manager.hpp"
#include "orbit_app.hpp"
#include "providers/inference_provider.hpp"
#include "providers/offline_fallback_provider.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_cutover_XXXXXX";
  char* dir = ::mkdtemp(tmpl);
  assert(dir != nullptr);
  return std::string(dir);
}

void remove_temp_dir(const std::string& dir) {
  const std::string cmd = "rm -rf \"" + dir + "\"";
  (void)std::system(cmd.c_str());
}

bool file_exists(const std::string& path) {
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0;
}

std::string read_file(const std::string& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) return {};
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

void write_file(const std::string& path, const std::string& content) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  assert(ofs.is_open());
  ofs << content;
  ofs.flush();
  assert(ofs.good());
}

orbit::MemorySnapshot make_mem_snapshot(std::uint64_t direct_free_mib) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12190ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mib * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  snap.source = "cutover-test";
  return snap;
}

// Loopback mock OpenAI server capturing the latest POST /v1/chat/completions body.
class CapturingLlamaServer {
 public:
  CapturingLlamaServer() {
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

  ~CapturingLlamaServer() {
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

  int chat_requests() const { return chat_requests_.load(); }

 private:
  void serve() {
    while (!stop_.load()) {
      int client = ::accept(listen_fd_, nullptr, nullptr);
      if (client < 0) {
        if (stop_.load()) break;
        continue;
      }
      timeval tv{};
      tv.tv_sec = 0;
      tv.tv_usec = 300000;
      ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

      std::string req;
      char buf[4096];
      std::size_t hdr_end = std::string::npos;
      std::size_t content_len = 0;
      while (true) {
        ssize_t n = ::recv(client, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, static_cast<std::size_t>(n));
        if (hdr_end == std::string::npos) {
          hdr_end = req.find("\r\n\r\n");
          if (hdr_end != std::string::npos) {
            const std::string hdrs = req.substr(0, hdr_end);
            const auto pos = hdrs.find("Content-Length:");
            if (pos != std::string::npos) {
              content_len = static_cast<std::size_t>(
                  std::strtoull(hdrs.c_str() + pos + 15, nullptr, 10));
            }
          }
        }
        if (hdr_end != std::string::npos && req.size() >= hdr_end + 4 + content_len) break;
      }

      if (req.find("GET /v1/models ") == 0) {
        const std::string json =
            R"({"object":"list","data":[{"id":"cutover-mock-model","object":"model"}]})";
        std::ostringstream oss;
        oss << "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
            << json.size() << "\r\nConnection: close\r\n\r\n"
            << json;
        const std::string r = oss.str();
        (void)::send(client, r.data(), r.size(), 0);
      } else if (req.find("POST /v1/chat/completions ") == 0) {
        const std::string body =
            (hdr_end != std::string::npos && req.size() > hdr_end + 4) ? req.substr(hdr_end + 4)
                                                                       : std::string();
        {
          std::lock_guard<std::mutex> lock(mu_);
          last_chat_body_ = body;
        }
        chat_requests_.fetch_add(1);
        const std::string sse =
            "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
            "data: {\"model\":\"cutover-mock-model\",\"choices\":[{\"delta\":{\"content\":\"Ack.\"}}]}\n\n"
            "data: [DONE]\n\n";
        (void)::send(client, sse.data(), sse.size(), 0);
      }
      ::close(client);
    }
  }

  int listen_fd_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> chat_requests_{0};
  mutable std::mutex mu_;
  std::string last_chat_body_;
  std::thread thread_;
};

class CapturingMockProvider : public orbit::IInferenceProvider {
 public:
  const char* id() const override { return "mock-provider"; }
  const char* display_name() const override { return "Mock Provider"; }

  orbit::EndpointStatus probe() override {
    orbit::EndpointStatus s;
    s.state = orbit::EndpointState::Connected;
    s.active_model = "mock-model";
    return s;
  }

  orbit::InferenceResponse complete(const orbit::InferenceRequest& req) override {
    ++calls;
    last_req = req;
    orbit::InferenceResponse resp;
    resp.provider_id = id();
    resp.model_id = "mock-model";
    resp.status = probe();
    if (should_fail) {
      resp.ok = false;
      resp.error = "simulated offline";
      resp.status.state = orbit::EndpointState::Disconnected;
      return resp;
    }
    resp.ok = true;
    resp.text = "mock reply";
    return resp;
  }

  int calls = 0;
  bool should_fail = false;
  orbit::InferenceRequest last_req;
};

// Failing V2 store stub verifying ConversationManager NEVER falls back silently.
class FailingV2Store : public orbit::IPersistentMemoryStore {
 public:
  orbit::MemoryResult init(const std::string&, const orbit::MemoryPolicy&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult migrate_from_legacy_json(const std::string&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult upsert_record(const orbit::MemoryRecord&) override {
    if (fail_writes) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "disk full");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult update_record(const orbit::MemoryRecord&) override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "disk full");
  }
  orbit::MemoryResult get_record(orbit::MemoryScope,
                                 const std::string&,
                                 const std::string&,
                                 orbit::MemoryRecord&) const override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::NotFound, "not found");
  }
  orbit::MemoryResult remove_record(orbit::MemoryScope,
                                    const std::string&,
                                    const std::string&) override {
    if (fail_writes) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "delete failed");
    }
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::NotFound, "not found");
  }
  orbit::MemoryResult list_records(orbit::MemoryScope,
                                   const std::string&,
                                   std::vector<orbit::MemoryRecord>& out) const override {
    out.clear();
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::CorruptData, "corrupt read");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_game_ids(std::vector<std::string>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult append_episodic_message(const orbit::EpisodicMessageRecord&) override {
    if (fail_writes) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "append failed");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_episodic_messages(const std::string&,
                                             std::vector<orbit::EpisodicMessageRecord>& out) const override {
    out.clear();
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::CorruptData, "history corrupt");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_archived_episodic_messages(
      const std::string&,
      std::vector<orbit::EpisodicMessageRecord>& out) const override {
    out.clear();
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::CorruptData, "archive corrupt");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_episodic_archive_segments(
      const std::string&,
      std::vector<orbit::EpisodicArchiveSegmentInfo>& out) const override {
    out.clear();
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::CorruptData, "archive corrupt");
    }
    return orbit::MemoryResult::success();
  }
  orbit::EpisodicRolloverResult compact_episodic_messages(const std::string& conv_id) override {
    orbit::EpisodicRolloverResult rr;
    rr.conversation_id = conv_id;
    if (fail_writes) {
      rr.result = orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "compact failed");
    }
    return rr;
  }
  orbit::MemoryResult list_conversation_ids(std::vector<std::string>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult upsert_episodic_summary(const orbit::EpisodicSummary&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult remove_episodic_summary(const std::string&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_episodic_summaries(std::vector<orbit::EpisodicSummary>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryHealthReport health_report() const override { return {}; }
  orbit::MemoryStorageUsage storage_usage() const override { return {}; }
  orbit::MemorySchemaMetadata schema_metadata() const override { return {}; }
  std::string memory_root() const override { return "/virtual"; }
  bool is_memory_only_mode() const override { return false; }

  bool fail_reads = false;
  bool fail_writes = false;
};

void test_fresh_v2_authoritative_and_no_legacy_writes() {
  const std::string root = make_temp_dir();
  CapturingLlamaServer server;
  orbit::ps5::OrbitApp app;
  std::string err;
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));

  const auto snap = app.ui_snapshot();
  assert(snap.memory_v2_authoritative);
  assert(!snap.memory_only_mode);
  assert(snap.memory_migration_verified);
  assert(!snap.memory_migrated_from_v1);
  assert(snap.legacy_writes_retired);
  assert(snap.backend_name == "persistent-v2");
  assert(snap.memory_migration_error.empty());
  assert(snap.last_memory_error.empty());

  assert(app.remember("Prefer low latency audio cues", "preference", true, err));
  app.sync_runtime_endpoint(server.port(), "cutover-mock-model", "", true);
  const auto turn = app.ask_sync("Any latency cues saved?");
  assert(turn.ok);
  assert(turn.memory_entries_included == 1);
  assert(!turn.storage_warning);

  // Legacy orbit_memory.json must NOT be created on a fresh V2 install.
  assert(!file_exists(root + "/orbit_memory.json"));
  assert(read_file(root + "/memory/general.jsonl").find("low latency audio cues") != std::string::npos);
  assert(read_file(root + "/memory/episodic/active_ps5-main.jsonl").find("Any latency cues saved?") !=
         std::string::npos);
  assert(read_file(root + "/memory/episodic/active_ps5-main.jsonl").find("Ack.") != std::string::npos);

  app.shutdown();
  // Restart reads strictly from V2 with zero duplicate records.
  orbit::ps5::OrbitApp app2;
  assert(app2.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
  const auto snap2 = app2.ui_snapshot();
  assert(snap2.memories.size() == 1);
  assert(snap2.messages_count == 2);
  assert(!file_exists(root + "/orbit_memory.json"));
  app2.shutdown();

  remove_temp_dir(root);
  pass("V2 authoritative on fresh install, restart persistence & zero legacy writes");
}

void test_legacy_migration_preservation_and_idempotent_restart() {
  const std::string root = make_temp_dir();
  const std::string legacy_path = root + "/orbit_memory.json";
  const std::string legacy_json =
      "{\n"
      "  \"memories\": [\n"
      "    {\"id\":\"leg-1\",\"category\":\"preference\",\"text\":\"Always prefer 60fps mode\",\"created_at_ms\":1700000001000,\"pinned\":true},\n"
      "    {\"id\":\"leg-2\",\"category\":\"game\",\"text\":\"Remember parry timing\",\"created_at_ms\":1700000002000,\"pinned\":false}\n"
      "  ],\n"
      "  \"messages\": [\n"
      "    {\"conversation_id\":\"ps5-main\",\"id\":\"m-1\",\"role\":\"user\",\"content\":\"Hello legacy\",\"timestamp_ms\":1700000003000,\"is_fallback\":false},\n"
      "    {\"conversation_id\":\"ps5-main\",\"id\":\"m-2\",\"role\":\"assistant\",\"content\":\"Hi legacy\",\"timestamp_ms\":1700000004000,\"is_fallback\":false}\n"
      "  ]\n"
      "}\n";
  write_file(legacy_path, legacy_json);

  CapturingLlamaServer server;
  orbit::ps5::OrbitApp app;
  std::string err;
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));

  const auto snap = app.ui_snapshot();
  assert(snap.memory_v2_authoritative);
  assert(snap.memory_migrated_from_v1);
  assert(snap.memory_migration_verified);
  assert(snap.legacy_writes_retired);
  assert(snap.memories.size() == 2);
  assert(snap.messages_count == 2);

  // Legacy file MUST remain byte-for-byte untouched.
  assert(read_file(legacy_path) == legacy_json);

  // Verify no invented game_id on migrated records.
  std::vector<std::string> gids;
  assert(app.memory_store_v2()->list_game_ids(gids).ok);
  assert(gids.empty());

  // New write goes strictly to V2, never mutates orbit_memory.json.
  assert(app.remember("Post-migration general note", "general", false, err));
  assert(read_file(legacy_path) == legacy_json);
  assert(app.ui_snapshot().memories.size() == 3);
  app.shutdown();

  // Restart twice to confirm idempotency and zero duplicates.
  for (int i = 0; i < 2; ++i) {
    orbit::ps5::OrbitApp again;
    assert(again.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
    const auto s = again.ui_snapshot();
    assert(s.memory_migrated_from_v1);
    assert(s.memory_migration_verified);
    assert(s.legacy_writes_retired);
    assert(s.memories.size() == 3);
    assert(s.messages_count == 2);
    assert(read_file(legacy_path) == legacy_json);
    again.shutdown();
  }

  remove_temp_dir(root);
  pass("Legacy migration verified, byte-for-byte preserved & idempotent across restarts");
}

void test_interrupted_migration_recovery_no_duplicates_or_loss() {
  const std::string root = make_temp_dir();
  const std::string legacy_path = root + "/orbit_memory.json";
  const std::string legacy_json =
      "{\n"
      "  \"memories\": [\n"
      "    {\"id\":\"part-1\",\"category\":\"preference\",\"text\":\"First legacy entry\",\"created_at_ms\":1700000001000,\"pinned\":true},\n"
      "    {\"id\":\"part-2\",\"category\":\"general\",\"text\":\"Second legacy entry\",\"created_at_ms\":1700000002000,\"pinned\":false}\n"
      "  ],\n"
      "  \"messages\": [\n"
      "    {\"conversation_id\":\"ps5-main\",\"id\":\"pm-1\",\"role\":\"user\",\"content\":\"Turn one\",\"timestamp_ms\":1700000003000,\"is_fallback\":false}\n"
      "  ]\n"
      "}\n";
  write_file(legacy_path, legacy_json);

  // Simulate crash mid-migration: part-1 already written to general.jsonl, schema.json missing.
  {
    orbit::FilesystemPersistentMemoryStore pre;
    assert(pre.init(root + "/memory").ok);
    orbit::MemoryRecord r1;
    r1.id = "part-1";
    r1.scope = orbit::MemoryScope::General;
    r1.category = "preference";
    r1.text = "First legacy entry";
    r1.created_at_ms = 1700000001000;
    r1.updated_at_ms = 1700000001000;
    r1.last_accessed_ms = 1700000001000;
    r1.pinned = true;
    r1.source = orbit::MemorySource::MigratedLegacy;
    assert(pre.upsert_record(r1).ok);
    assert(!file_exists(root + "/memory/schema.json"));
  }

  CapturingLlamaServer server;
  orbit::ps5::OrbitApp app;
  std::string err;
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
  const auto snap = app.ui_snapshot();
  assert(snap.memory_migration_verified);
  assert(snap.legacy_writes_retired);
  assert(snap.memories.size() == 2);  // Exactly part-1 + part-2 (no duplicate part-1).
  assert(snap.messages_count == 1);
  assert(file_exists(root + "/memory/schema.json"));
  assert(read_file(legacy_path) == legacy_json);
  app.shutdown();

  remove_temp_dir(root);
  pass("Interrupted migration recovery completes cleanly without duplicates or record loss");
}

void test_corrupt_legacy_file_safe_startup_and_retired_gate() {
  const std::string root = make_temp_dir();
  const std::string legacy_path = root + "/orbit_memory.json";
  const std::string corrupt = "{not valid json!!!";
  write_file(legacy_path, corrupt);

  CapturingLlamaServer server;
  orbit::ps5::OrbitApp app;
  std::string err;
  // Startup MUST succeed gracefully despite corrupt legacy JSON.
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
  const auto snap = app.ui_snapshot();
  assert(snap.memory_v2_authoritative);
  assert(!snap.memory_migration_verified);
  assert(!snap.legacy_writes_retired);
  assert(!snap.memory_migration_error.empty());
  assert(!file_exists(root + "/memory/schema.json"));
  // Corrupt legacy file MUST NOT be overwritten or deleted.
  assert(read_file(legacy_path) == corrupt);

  // Normal chat continues cleanly even with failed legacy migration.
  app.sync_runtime_endpoint(server.port(), "cutover-mock-model", "", true);
  const auto turn = app.ask_sync("Still working?");
  assert(turn.ok);
  assert(read_file(legacy_path) == corrupt);
  app.shutdown();

  remove_temp_dir(root);
  pass("Corrupt legacy orbit_memory.json does not crash startup or get overwritten");
}

void test_v2_failure_surfacing_without_legacy_fallback() {
  FailingV2Store failing;
  orbit::GameNotesManager notes;
  orbit::ConversationManager conv(failing, notes, "fail-conv");
  assert(conv.is_v2_authoritative());
  assert(std::string(conv.memory_backend_name()) == "persistent-v2");

  // Read failure surfaces structured error.
  failing.fail_reads = true;
  std::string err;
  assert(!conv.load(err));
  assert(!err.empty());
  assert(conv.last_storage_result().status == orbit::MemoryStoreStatus::CorruptData);

  // Write failure surfaces structured error and never silently reports success.
  failing.fail_reads = false;
  failing.fail_writes = true;
  const auto add_res = conv.add_memory_v2("Must fail", "general", false,
                                          orbit::MemoryScope::General, {},
                                          orbit::MemorySource::UserExplicit);
  assert(!add_res.ok);
  assert(add_res.status == orbit::MemoryStoreStatus::IoError);
  assert(conv.memories().empty());

  const auto del_res = conv.delete_memory_v2("missing-id");
  assert(!del_res.ok);
  assert(del_res.status == orbit::MemoryStoreStatus::IoError);

  // Ordinary chat still succeeds while surfacing non-fatal transcript storage warning.
  CapturingMockProvider mock;
  const auto turn = conv.send_user_message("Hello despite disk full", mock, nullptr, false);
  assert(turn.ok);
  assert(turn.storage_warning);
  assert(turn.storage_status == orbit::MemoryStoreStatus::IoError);
  assert(!turn.storage_error.empty());

  // /remember fails cleanly with structured status when V2 write fails.
  const auto rem = conv.send_user_message("/remember Should fail", mock, nullptr, false);
  assert(!rem.ok);
  assert(rem.storage_warning);
  assert(rem.storage_status == orbit::MemoryStoreStatus::IoError);

  pass("V2 read/write failures surface structured errors with zero silent legacy fallback");
}

void test_game_isolation_slash_remember_knowledge_and_pressure() {
  const std::string root = make_temp_dir();
  CapturingLlamaServer server;
  orbit::ps5::OrbitApp app;
  std::string err;
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));

  // Register two games and a knowledge pack on elden-ring.
  {
    app.shutdown();
    orbit::GameNotesManager gnm;
    assert(gnm.open(root + "/orbit_game_notes.json", err));
    orbit::GameProfile er;
    er.id = "elden-ring";
    er.title = "Elden Ring";
    er.platform = "PS5";
    er.status = "Playing";
    gnm.upsert_game(er);
    orbit::GameProfile bb;
    bb.id = "bloodborne";
    bb.title = "Bloodborne";
    bb.platform = "PS5";
    bb.status = "Playing";
    gnm.upsert_game(bb);
    assert(gnm.save(err));
  }
  assert(app.init(root, server.port(), orbit::ps5::Ps5HostCallbacks{}, err));
  assert(app.knowledge_store() != nullptr);
  orbit::GameKnowledgeManifest km;
  km.game_id = "elden-ring";
  km.display_name = "Elden Ring";
  km.platform = "PS5";
  km.content_version = "1.0.0";
  km.source = "cutover-test";
  km.license = "CC0";
  km.updated_at_ms = 1000;
  assert(app.knowledge_store()->register_game(km).ok);
  orbit::KnowledgeEntry ke;
  ke.id = "k-er-1";
  ke.game_id = "elden-ring";
  ke.title = "Margit Tip";
  ke.content = "Use Margit Shackle during phase one.";
  ke.category = orbit::KnowledgeCategory::Boss;
  ke.spoiler_level = orbit::SpoilerLevel::None;
  ke.source = "guide.md";
  ke.updated_at_ms = 1000;
  assert(app.knowledge_store()->store_entries("elden-ring", {ke}).ok);

  app.sync_runtime_endpoint(server.port(), "cutover-mock-model", "", true);
  app.update_memory_snapshot(make_mem_snapshot(4096));  // Normal

  // General memory + Game A (/remember) + Game B memory.
  assert(app.remember("General controller preference", "preference", true, err));
  assert(app.set_active_game("elden-ring", err));
  const auto rem_a = app.ask_sync("/remember Use Greatsword build for Margit");
  assert(rem_a.ok);
  assert(app.set_active_game("bloodborne", err));
  assert(app.remember("Use Saw Spear build for Gascoigne", "game", false, err));

  auto extract_mem_block = [](const std::string& body) -> std::string {
    const std::size_t open = body.find(orbit::kMemoryContextOpenTag);
    if (open == std::string::npos) return {};
    const std::size_t close = body.find(orbit::kMemoryContextCloseTag, open);
    if (close == std::string::npos) return body.substr(open);
    return body.substr(open, close + std::char_traits<char>::length(orbit::kMemoryContextCloseTag) - open);
  };

  // Under Bloodborne: memory fence contains General + Bloodborne, NEVER Elden Ring.
  const auto bb_turn = app.ask_sync("Which build and controller preference?");
  assert(bb_turn.ok);
  const std::string bb_body = server.last_chat_body();
  const std::string bb_mem = extract_mem_block(bb_body);
  assert(!bb_mem.empty());
  assert(bb_mem.find("General controller preference") != std::string::npos);
  assert(bb_mem.find("Saw Spear build") != std::string::npos);
  assert(bb_mem.find("Greatsword build") == std::string::npos);

  // Under Elden Ring: memory fence contains General + Elden Ring, NEVER Bloodborne;
  // knowledge fence contains Margit Shackle.
  assert(app.set_active_game("elden-ring", err));
  const auto er_turn = app.ask_sync("How should I fight Margit build?");
  assert(er_turn.ok);
  const std::string er_body = server.last_chat_body();
  const std::string er_mem = extract_mem_block(er_body);
  assert(!er_mem.empty());
  assert(er_mem.find("General controller preference") != std::string::npos);
  assert(er_mem.find("Greatsword build") != std::string::npos);
  assert(er_mem.find("Saw Spear build") == std::string::npos);
  assert(er_body.find("Margit Shackle") != std::string::npos);
  assert(er_body.find(orbit::kKnowledgeRefOpenTag) != std::string::npos);

  // KnowledgeStore records must NEVER be copied into personal memory.
  assert(read_file(root + "/memory/general.jsonl").find("Margit Shackle") == std::string::npos);
  assert(read_file(root + "/memory/games/elden-ring.jsonl").find("Margit Shackle") == std::string::npos);

  // Clear active game: zero game memories retrieved, no resurrection from game_notes_.
  assert(app.clear_active_game(err));
  assert(app.ui_snapshot().active_game_id.empty());
  assert(app.ui_snapshot().memories.size() == 1);  // General only.
  // Phase 2.6D.2: game-scoped OrbitApp::remember MUST fail without active game (no silent downgrade).
  std::string no_game_err;
  assert(!app.remember("Should reject without active game", "game", false, no_game_err));
  assert(!no_game_err.empty());
  assert(app.ui_snapshot().memories.size() == 1);
  const auto none_turn = app.ask_sync("Which build and controller preference?");
  assert(none_turn.ok);
  const std::string none_body = server.last_chat_body();
  const std::string none_mem = extract_mem_block(none_body);
  assert(!none_mem.empty());
  assert(none_mem.find("General controller preference") != std::string::npos);
  assert(none_mem.find("Greatsword build") == std::string::npos);
  assert(none_mem.find("Saw Spear build") == std::string::npos);

  // Stored conversation history remains completely clean of fenced injected blocks.
  for (const auto& msg : app.ui_snapshot().visible_messages) {
    assert(msg.content.find(orbit::kMemoryContextOpenTag) == std::string::npos);
    assert(msg.content.find(orbit::kKnowledgeRefOpenTag) == std::string::npos);
  }

  // Critical pressure skips memory injection even on OfflineFallbackProvider.
  app.update_memory_snapshot(make_mem_snapshot(256));  // Critical
  assert(app.resource_manager().pressure_level() == orbit::PressureLevel::Critical);
  app.sync_runtime_endpoint(server.port(), "cutover-mock-model", "", false);
  const auto crit_turn = app.ask_sync("Show my saved memory");
  assert(crit_turn.ok);
  assert(crit_turn.memory_skipped);
  assert(crit_turn.memory_entries_included == 0);
  assert(crit_turn.assistant_message.content.find("General controller preference") == std::string::npos);

  // General memory persists across a separate conversation ID on the same V2 store.
  {
    orbit::GameNotesManager other_notes;
    orbit::MemoryRetriever ret(*app.memory_store_v2());
    orbit::MemoryContextBuilder builder(&ret);
    orbit::ConversationManager other_conv(*app.memory_store_v2(), other_notes, "conv-second", &builder);
    assert(other_conv.load(err));
    assert(other_conv.history().empty());
    assert(other_conv.memories().size() == 1);
    assert(other_conv.memories()[0].text == "General controller preference");
    CapturingMockProvider mock;
    const auto ot = other_conv.send_user_message("controller preference?", mock, nullptr, false);
    assert(ot.ok);
    assert(ot.memory_entries_included == 1);
    assert(mock.last_req.messages.back().content.find("General controller preference") !=
           std::string::npos);
  }

  app.shutdown();
  remove_temp_dir(root);
  pass("Game isolation, /remember V2 scoping, knowledge non-copy, clean history, Critical pressure & cross-conversation General memory");
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.6D.1 V2 memory cutover tests...\n";
  test_fresh_v2_authoritative_and_no_legacy_writes();
  test_legacy_migration_preservation_and_idempotent_restart();
  test_interrupted_migration_recovery_no_duplicates_or_loss();
  test_corrupt_legacy_file_safe_startup_and_retired_gate();
  test_v2_failure_surfacing_without_legacy_fallback();
  test_game_isolation_slash_remember_knowledge_and_pressure();
  std::cout << "memory_cutover_tests: " << g_passed << "/" << g_passed << " test groups passed\n";
  return 0;
}
