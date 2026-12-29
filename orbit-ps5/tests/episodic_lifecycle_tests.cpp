// Dedicated host tests for ORBIT Phase 2.6D.2:
// Episodic rollover, crash-safe archival, archive-aware retrieval & explicit
// personal-memory commands (/remember, /memories, /forget).
//
// Covers all 16 required test cases:
//   1. Migration of >100 episodic messages
//   2. Active storage remains within configured limit
//   3. No message loss during rollover (incl. multi-byte UTF-8 integrity)
//   4. Archive ordering and provenance
//   5. Restart after successful rollover
//   6. Interrupted rollover recovery
//   7. Repeated rollover without duplicate records
//   8. Archived episodic retrieval (incl. ResourceManager Critical gate)
//   9. Conversation isolation across archives
//  10. Game isolation across archives
//  11. General /remember behaviour (incl. near-dup non-merge & flag validation)
//  12. Game-scoped /remember behaviour
//  13. Game-scoped save rejected without active game
//  14. Specific memory deletion (incl. ambiguity & bulk-category refusal)
//  15. Missing memory and storage error handling
//  16. Pinned memory protection (rollover preservation & /forget --force guard)
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/knowledge_types.hpp"
#include "core/memory_context.hpp"
#include "core/memory_retriever.hpp"
#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/resource_manager.hpp"
#include "providers/inference_provider.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << g_passed << ". " << name << "\n";
}

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_episodic_XXXXXX";
  char* dir = ::mkdtemp(tmpl);
  assert(dir != nullptr);
  return std::string(dir);
}

void remove_temp_dir(const std::string& dir) {
  const std::string cmd = "rm -rf \"" + dir + "\"";
  (void)std::system(cmd.c_str());
}

void write_file(const std::string& path, const std::string& content) {
  std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
  assert(ofs.is_open());
  ofs << content;
  ofs.flush();
  assert(ofs.good());
}

std::string read_file(const std::string& path) {
  std::ifstream ifs(path, std::ios::binary);
  if (!ifs.is_open()) return {};
  std::ostringstream oss;
  oss << ifs.rdbuf();
  return oss.str();
}

bool file_exists(const std::string& path) {
  struct stat st {};
  return ::stat(path.c_str(), &st) == 0;
}

std::string json_escape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 8);
  for (unsigned char c : in) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(static_cast<char>(c)); break;
    }
  }
  return out;
}

orbit::EpisodicMessageRecord make_msg(const std::string& conv_id,
                                      const std::string& id,
                                      std::int64_t ts_ms,
                                      const std::string& content,
                                      const std::string& game_id = {},
                                      orbit::MessageRole role = orbit::MessageRole::User) {
  orbit::EpisodicMessageRecord rec;
  rec.conversation_id = conv_id;
  rec.game_id = game_id;
  rec.message.id = id;
  rec.message.role = role;
  rec.message.content = content;
  rec.message.timestamp_ms = ts_ms;
  rec.message.is_fallback = false;
  rec.content_hash = orbit::compute_sha256_hex(content);
  rec.source = orbit::MemorySource::UserExplicit;
  rec.provenance = "test:" + conv_id;
  return rec;
}

std::string build_legacy_json(int message_count, const std::string& conv_id) {
  std::ostringstream oss;
  oss << "{\n  \"memories\": [\n"
      << "    {\"id\":\"leg-pin-1\",\"category\":\"preference\",\"text\":\"Keep hints spoiler-free\","
      << "\"created_at_ms\":1700000000100,\"pinned\":true}\n"
      << "  ],\n  \"messages\": [\n";
  for (int i = 0; i < message_count; ++i) {
    const std::string role = (i % 2 == 0) ? "user" : "assistant";
    std::string content = "Legacy turn " + std::to_string(i);
    if (i == 3) {
      content += " — 日本語テスト café Elden Ring Malenia blade";
    }
    if (i == 12) {
      content += " unique-cobalt-lantern secret";
    }
    oss << "    {\"conversation_id\":\"" << conv_id << "\",\"id\":\"leg-m-" << i
        << "\",\"role\":\"" << role << "\",\"content\":\"" << json_escape(content)
        << "\",\"timestamp_ms\":" << (1700000001000LL + i * 1000LL)
        << ",\"is_fallback\":false}";
    if (i + 1 < message_count) oss << ",";
    oss << "\n";
  }
  oss << "  ]\n}\n";
  return oss.str();
}

orbit::MemorySnapshot make_mem_snapshot(std::uint64_t direct_free_mib) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12190ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mib * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  snap.source = "episodic-test";
  return snap;
}

class MockProvider : public orbit::IInferenceProvider {
 public:
  const char* id() const override { return "mock-ep"; }
  const char* display_name() const override { return "Mock EP"; }
  orbit::EndpointStatus probe() override {
    orbit::EndpointStatus s;
    s.state = orbit::EndpointState::Connected;
    s.active_model = "mock-ep";
    return s;
  }
  orbit::InferenceResponse complete(const orbit::InferenceRequest& req) override {
    ++calls;
    last_req = req;
    orbit::InferenceResponse r;
    r.ok = true;
    r.text = "ok";
    r.provider_id = id();
    r.model_id = "mock-ep";
    r.status = probe();
    return r;
  }
  int calls = 0;
  orbit::InferenceRequest last_req;
};

class FailingCommandStore : public orbit::IPersistentMemoryStore {
 public:
  orbit::MemoryResult init(const std::string&, const orbit::MemoryPolicy&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult migrate_from_legacy_json(const std::string&) override {
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult upsert_record(const orbit::MemoryRecord&) override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "disk full");
  }
  orbit::MemoryResult update_record(const orbit::MemoryRecord&) override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "disk full");
  }
  orbit::MemoryResult get_record(orbit::MemoryScope scope,
                                 const std::string& game_id,
                                 const std::string& id,
                                 orbit::MemoryRecord& out) const override {
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "read failed");
    }
    if (id == "existing-id") {
      out.id = id;
      out.scope = scope;
      out.game_id = game_id;
      out.text = "Dummy record";
      out.pinned = false;
      return orbit::MemoryResult::success();
    }
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::NotFound, "not found");
  }
  orbit::MemoryResult remove_record(orbit::MemoryScope,
                                    const std::string&,
                                    const std::string&) override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "delete io error");
  }
  orbit::MemoryResult list_records(orbit::MemoryScope,
                                   const std::string&,
                                   std::vector<orbit::MemoryRecord>& out) const override {
    out.clear();
    if (fail_reads) {
      return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::CorruptData, "corrupt list");
    }
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_game_ids(std::vector<std::string>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult append_episodic_message(const orbit::EpisodicMessageRecord&) override {
    return orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "append failed");
  }
  orbit::MemoryResult list_episodic_messages(
      const std::string&,
      std::vector<orbit::EpisodicMessageRecord>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_archived_episodic_messages(
      const std::string&,
      std::vector<orbit::EpisodicMessageRecord>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::MemoryResult list_episodic_archive_segments(
      const std::string&,
      std::vector<orbit::EpisodicArchiveSegmentInfo>& out) const override {
    out.clear();
    return orbit::MemoryResult::success();
  }
  orbit::EpisodicRolloverResult compact_episodic_messages(const std::string& cid) override {
    orbit::EpisodicRolloverResult rr;
    rr.conversation_id = cid;
    rr.result = orbit::MemoryResult::failure(orbit::MemoryStoreStatus::IoError, "compact failed");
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
};

// Tests 1, 2, 3, 4, 5, 7 together use a shared helper so each invariant is verified independently.
void test_1_to_5_and_7_migration_rollover_restart_and_idempotency() {
  const std::string root = make_temp_dir();
  const std::string legacy_path = root + "/orbit_memory.json";
  const std::string legacy_json = build_legacy_json(245, "ps5_main");
  write_file(legacy_path, legacy_json);

  // Test 1: Migration of >100 episodic messages.
  {
    orbit::FilesystemPersistentMemoryStore store;
    assert(store.init(root + "/memory").ok);
    const auto mres = store.migrate_from_legacy_json(legacy_path);
    assert(mres.ok);
    assert(read_file(legacy_path) == legacy_json);  // Non-destructive byte-for-byte check.
    const auto meta = store.schema_metadata();
    assert(meta.migrated_from_v1);
    assert(meta.migration_verified);
    assert(meta.migrated_messages_count == 245);
    pass("Migration of >100 episodic messages (245 records, legacy preserved byte-for-byte)");

    // Test 2: Active storage remains within configured limit (100).
    std::vector<orbit::EpisodicMessageRecord> active;
    std::vector<orbit::EpisodicMessageRecord> archived;
    assert(store.list_episodic_messages("ps5_main", active).ok);
    assert(store.list_archived_episodic_messages("ps5_main", archived).ok);
    assert(active.size() == 100);
    assert(archived.size() == 145);

    // Appending beyond 100 rolls over cleanly and keeps active <= 100.
    for (int i = 245; i < 310; ++i) {
      auto rec = make_msg("ps5_main", "post-" + std::to_string(i),
                          1700000001000LL + i * 1000LL, "Post-migration turn " + std::to_string(i));
      assert(store.append_episodic_message(rec).ok);
      assert(store.list_episodic_messages("ps5_main", active).ok);
      assert(active.size() <= 100);
    }
    assert(store.list_episodic_messages("ps5_main", active).ok);
    assert(store.list_archived_episodic_messages("ps5_main", archived).ok);
    assert(active.size() <= 100);
    assert(active.size() + archived.size() == 310);
    pass("Active storage remains within configured 100-message limit during migration & appends");

    // Test 3: No message loss during rollover + UTF-8 integrity.
    std::unordered_set<std::string> seen;
    bool found_utf8 = false;
    for (const auto& m : archived) {
      assert(seen.insert(m.message.id).second);
      assert(orbit::is_valid_utf8(m.message.content));
      assert(m.content_hash == orbit::compute_sha256_hex(m.message.content));
      if (m.message.id == "leg-m-3") {
        assert(m.message.content.find("日本語テスト café Elden Ring Malenia blade") !=
               std::string::npos);
        found_utf8 = true;
      }
    }
    for (const auto& m : active) {
      assert(seen.insert(m.message.id).second);
      assert(orbit::is_valid_utf8(m.message.content));
      assert(m.content_hash == orbit::compute_sha256_hex(m.message.content));
    }
    assert(seen.size() == 310);
    assert(found_utf8);
    pass("Zero message loss and exact multi-byte UTF-8 integrity across rollover");

    // Test 4: Archive ordering and provenance (segment filenames parsed with underscore in conv_id).
    std::vector<orbit::EpisodicArchiveSegmentInfo> segs;
    assert(store.list_episodic_archive_segments("ps5_main", segs).ok);
    assert(segs.size() >= 2);
    for (std::size_t i = 0; i < segs.size(); ++i) {
      assert(segs[i].conversation_id == "ps5_main");
      assert(segs[i].segment_index == static_cast<std::uint32_t>(i + 1));
      assert(segs[i].message_count > 0);
      assert(segs[i].message_count <= 100);
      if (i > 0) {
        assert(segs[i - 1].last_timestamp_ms <= segs[i].first_timestamp_ms);
      }
    }
    // Check chronological order within archived + active boundary.
    for (std::size_t i = 1; i < archived.size(); ++i) {
      assert(archived[i - 1].message.timestamp_ms <= archived[i].message.timestamp_ms);
    }
    assert(archived.back().message.timestamp_ms <= active.front().message.timestamp_ms);
    assert(archived.front().source == orbit::MemorySource::MigratedLegacy);
    assert(archived.front().provenance == "legacy_v1:conv=ps5_main");
    assert(archived.front().conversation_id == "ps5_main");
    pass("Archive ordering, segment sequencing (conv ID with underscore) and provenance preserved");

    const auto usage = store.storage_usage();
    assert(usage.episodic_archive_files == segs.size());
    assert(usage.episodic_archived_messages == archived.size());
    assert(usage.episodic_messages == active.size());
    const auto health = store.health_report();
    assert(health.healthy);
    assert(health.episodic_archive_files == segs.size());
    assert(health.episodic_archived_messages == archived.size());
  }

  // Test 5: Restart after successful rollover.
  {
    orbit::FilesystemPersistentMemoryStore restarted;
    assert(restarted.init(root + "/memory").ok);
    std::vector<orbit::EpisodicMessageRecord> active;
    std::vector<orbit::EpisodicMessageRecord> archived;
    assert(restarted.list_episodic_messages("ps5_main", active).ok);
    assert(restarted.list_archived_episodic_messages("ps5_main", archived).ok);
    assert(active.size() <= 100);
    assert(active.size() + archived.size() == 310);
    assert(restarted.schema_metadata().migrated_from_v1);
    assert(restarted.schema_metadata().migration_verified);
    pass("Restart after successful rollover reloads exact active + archived records");

    // Test 7: Repeated rollover without duplicate records.
    const std::size_t before_arch = archived.size();
    const std::size_t before_act = active.size();
    for (int i = 0; i < 3; ++i) {
      const auto rr = restarted.compact_episodic_messages("ps5_main");
      assert(rr.result.ok);
      assert(!rr.performed);
      assert(rr.archived_count == 0);
      assert(rr.deduplicated_count == 0);
    }
    // Attempting to re-insert an already-archived ID must be rejected.
    const auto dup_arch = make_msg("ps5_main", "leg-m-12", 1700000013000LL,
                                   "Duplicate attempt against archive");
    const auto dup_res = restarted.append_episodic_message(dup_arch);
    assert(!dup_res.ok);
    assert(dup_res.status == orbit::MemoryStoreStatus::AlreadyExists);

    assert(restarted.list_episodic_messages("ps5_main", active).ok);
    assert(restarted.list_archived_episodic_messages("ps5_main", archived).ok);
    assert(archived.size() == before_arch);
    assert(active.size() == before_act);
    pass("Repeated rollover is idempotent with zero duplicate records");
  }

  remove_temp_dir(root);
}

// Test 6: Interrupted rollover recovery (archive written before active shrink).
void test_6_interrupted_rollover_recovery() {
  const std::string root = make_temp_dir();
  const std::string mem_root = root + "/memory";
  const std::string conv = "crash-conv";

  orbit::MemoryPolicy pol;
  pol.max_active_episodic_messages = 10;
  pol.archive_rollover_batch_size = 5;
  pol.max_archive_segment_messages = 10;

  // Step 1: Write 10 messages (m-0..m-9) into active_<conv>.jsonl cleanly.
  {
    orbit::FilesystemPersistentMemoryStore s;
    assert(s.init(mem_root, pol).ok);
    for (int i = 0; i < 10; ++i) {
      assert(s.append_episodic_message(
                   make_msg(conv, "m-" + std::to_string(i), 1000LL + i * 100LL,
                            "Crash test turn " + std::to_string(i)))
                 .ok);
    }
  }

  // Step 2: Simulate crash after writing archive segment 000001 containing m-0..m-3,
  // BEFORE active_<conv>.jsonl was rewritten (so active still has m-0..m-9).
  const std::string active_path = mem_root + "/episodic/active_" + conv + ".jsonl";
  const std::string active_content = read_file(active_path);
  assert(!active_content.empty());
  std::istringstream iss(active_content);
  std::string line;
  std::ostringstream partial_arch;
  int lines = 0;
  while (std::getline(iss, line) && lines < 4) {
    if (!line.empty()) {
      partial_arch << line << "\n";
      ++lines;
    }
  }
  assert(lines == 4);
  const std::string seg_path = mem_root + "/episodic/archive_" + conv + "_000001.jsonl";
  write_file(seg_path, partial_arch.str());
  assert(file_exists(seg_path));

  // Step 3: Re-open store — init() MUST reconcile and deduplicate overlapping m-0..m-3.
  {
    orbit::FilesystemPersistentMemoryStore recovered;
    assert(recovered.init(mem_root, pol).ok);
    std::vector<orbit::EpisodicMessageRecord> active;
    std::vector<orbit::EpisodicMessageRecord> archived;
    assert(recovered.list_episodic_messages(conv, active).ok);
    assert(recovered.list_archived_episodic_messages(conv, archived).ok);
    assert(archived.size() == 4);
    assert(active.size() == 6);

    std::unordered_set<std::string> ids;
    for (const auto& m : archived) assert(ids.insert(m.message.id).second);
    for (const auto& m : active) assert(ids.insert(m.message.id).second);
    assert(ids.size() == 10);
  }

  // Step 4: Verify hash-conflict safety — corrupting overlap refuses silent deletion.
  {
    orbit::FilesystemPersistentMemoryStore probe;
    assert(probe.init(mem_root, pol).ok);
  }
  // Inject a self-consistent active record reusing archived ID m-0 with different content/hash.
  {
    std::string raw_active = read_file(active_path);
    std::istringstream arch_ss(read_file(seg_path));
    std::string first_arch_line;
    assert(std::getline(arch_ss, first_arch_line));
    const std::string old_hash = orbit::compute_sha256_hex("Crash test turn 0");
    const std::string new_hash = orbit::compute_sha256_hex("CONFLICTING TEXT!");
    const std::size_t pos = first_arch_line.find("Crash test turn 0");
    assert(pos != std::string::npos);
    first_arch_line.replace(pos, 17, "CONFLICTING TEXT!");
    const std::size_t hpos = first_arch_line.find(old_hash);
    assert(hpos != std::string::npos);
    first_arch_line.replace(hpos, old_hash.size(), new_hash);
    write_file(active_path, first_arch_line + "\n" + raw_active);

    orbit::FilesystemPersistentMemoryStore conflict_store;
    assert(conflict_store.init(mem_root, pol).ok);
    const auto rr = conflict_store.compact_episodic_messages(conv);
    assert(!rr.result.ok);
    assert(rr.result.status == orbit::MemoryStoreStatus::CorruptData);
    // Archived original m-0 must remain untouched on disk and in memory.
    std::vector<orbit::EpisodicMessageRecord> archived_after;
    assert(conflict_store.list_archived_episodic_messages(conv, archived_after).ok);
    assert(archived_after.size() == 4);
    assert(archived_after.front().message.content == "Crash test turn 0");
  }

  remove_temp_dir(root);
  pass("Interrupted rollover recovery deduplicates safely and aborts on hash conflict");
}

// Tests 8, 9, 10: Archived retrieval, conversation isolation, game isolation & Critical pressure.
void test_8_9_10_archived_retrieval_and_isolation() {
  const std::string root = make_temp_dir();
  orbit::MemoryPolicy pol;
  pol.max_active_episodic_messages = 10;
  pol.archive_rollover_batch_size = 5;
  pol.max_archive_segment_messages = 10;

  orbit::FilesystemPersistentMemoryStore store;
  assert(store.init(root + "/memory", pol).ok);

  // Conversation A (elden-ring): early archived message about golden-seed flask, plus 12 newer turns.
  assert(store.append_episodic_message(
                make_msg("conv-a", "a-old", 1000, "Found golden-seed flask near Gatefront", "elden-ring"))
             .ok);
  for (int i = 1; i <= 12; ++i) {
    assert(store.append_episodic_message(
                 make_msg("conv-a", "a-" + std::to_string(i), 1000 + i * 100,
                          "Routine hallway walk " + std::to_string(i), "elden-ring"))
               .ok);
  }

  // Conversation B (elden-ring): different conversation ID, same game.
  assert(store.append_episodic_message(
                make_msg("conv-b", "b-old", 1000, "Discussed golden-seed flask in Conv B", "elden-ring"))
             .ok);
  for (int i = 1; i <= 12; ++i) {
    assert(store.append_episodic_message(
                 make_msg("conv-b", "b-" + std::to_string(i), 1000 + i * 100,
                          "Other chatter " + std::to_string(i), "elden-ring"))
               .ok);
  }

  // Conversation A also holds an archived message tagged with a different game (bloodborne).
  assert(store.append_episodic_message(
                make_msg("conv-a", "a-bb-old", 500, "Saw hunter-axe golden-seed shortcut", "bloodborne"))
             .ok);
  assert(store.compact_episodic_messages("conv-a").result.ok);

  // Confirm a-old and a-bb-old are in archive.
  std::vector<orbit::EpisodicMessageRecord> arch_a;
  assert(store.list_archived_episodic_messages("conv-a", arch_a).ok);
  bool old_archived = false;
  for (const auto& m : arch_a) {
    if (m.message.id == "a-old") old_archived = true;
  }
  assert(old_archived);

  // Test 8: Archived episodic retrieval returns the archived record from conv-a / elden-ring.
  orbit::MemoryRetriever retriever(store);
  orbit::MemoryQuery q;
  q.text = "golden-seed flask";
  q.active_game_id = "elden-ring";
  q.conversation_id = "conv-a";
  q.include_episodic_messages = true;
  q.include_archived_episodic = true;
  q.max_results = 6;
  const auto res_a = retriever.search(q);
  assert(res_a.result.ok);
  bool found_a_old = false;
  bool found_b = false;
  bool found_bb = false;
  for (const auto& h : res_a.hits) {
    if (h.is_message && h.episodic_message.message.id == "a-old") {
      found_a_old = true;
      assert(h.is_archived);
    }
    if (h.is_message && h.episodic_message.conversation_id == "conv-b") found_b = true;
    if (h.is_message && h.episodic_message.game_id == "bloodborne") found_bb = true;
  }
  assert(found_a_old);
  assert(!found_b);
  assert(!found_bb);
  pass("Archived episodic retrieval finds older archived turn with is_archived=true");

  // MemoryContextBuilder labels archived tag and respects ResourceManager Critical pressure.
  orbit::ResourceManager rm;
  orbit::MemoryContextBuilder builder(&retriever, &rm);
  orbit::MemoryContextConfig cfg;
  cfg.include_episodic_messages = true;
  cfg.include_archived_episodic = true;
  const auto normal_ctx =
      builder.build_for_query("elden-ring", "conv-a", "golden-seed flask", cfg);
  assert(normal_ctx.entries_included >= 1);
  assert(normal_ctx.formatted_block.find("episodic archive: conv-a") != std::string::npos);
  assert(normal_ctx.formatted_block.find("Discussed golden-seed flask in Conv B") ==
         std::string::npos);
  assert(normal_ctx.formatted_block.find("hunter-axe") == std::string::npos);

  rm.update_memory_snapshot(make_mem_snapshot(256));  // Critical
  assert(rm.pressure_level() == orbit::PressureLevel::Critical);
  const auto crit_ctx =
      builder.build_for_query("elden-ring", "conv-a", "golden-seed flask", cfg);
  assert(crit_ctx.skipped);
  assert(crit_ctx.entries_included == 0);
  assert(crit_ctx.formatted_block.empty());

  // Test 9: Conversation isolation across archives (conv-c sees neither conv-a nor conv-b archives).
  orbit::MemoryQuery qc = q;
  qc.conversation_id = "conv-c";
  assert(retriever.search(qc).hits.empty());
  pass("Conversation isolation holds strictly across archived episodic segments");

  // Test 10: Game isolation across archives (empty active_game_id and wrong game_id block tagged archives).
  orbit::MemoryQuery q_none = q;
  q_none.active_game_id.clear();
  for (const auto& h : retriever.search(q_none).hits) {
    assert(h.episodic_message.game_id.empty());
  }
  orbit::MemoryQuery q_bb = q;
  q_bb.active_game_id = "bloodborne";
  q_bb.text = "golden-seed";
  const auto bb_res = retriever.search(q_bb);
  bool saw_bb = false;
  for (const auto& h : bb_res.hits) {
    assert(h.episodic_message.game_id != "elden-ring");
    if (h.is_message && h.episodic_message.message.id == "a-bb-old") saw_bb = true;
  }
  assert(saw_bb);
  pass("Game isolation holds strictly across archived episodic segments");

  // Self-echo exclusion skips exclude_message_id.
  orbit::MemoryQuery q_excl = q;
  q_excl.exclude_message_id = "a-old";
  for (const auto& h : retriever.search(q_excl).hits) {
    assert(!h.is_message || h.episodic_message.message.id != "a-old");
  }

  remove_temp_dir(root);
}

// Tests 11, 12, 13, 14, 15, 16: Explicit memory commands (/remember, /memories, /forget).
void test_11_to_16_explicit_memory_commands() {
  const std::string root = make_temp_dir();
  orbit::FilesystemPersistentMemoryStore store;
  assert(store.init(root + "/memory").ok);
  orbit::MemoryRetriever retriever(store);
  orbit::MemoryContextBuilder builder(&retriever);
  orbit::GameNotesManager notes;
  orbit::ConversationManager conv(store, notes, "cmd-conv", &builder);
  std::string err;
  assert(conv.load(err));
  MockProvider mock;

  // Test 13: Game-scoped save rejected without active game (even if game_notes_ has one).
  orbit::GameProfile gp;
  gp.id = "elden-ring";
  gp.title = "Elden Ring";
  gp.platform = "PS5";
  gp.status = "Playing";
  notes.upsert_game(gp);
  notes.set_active_game("elden-ring");  // Deliberately set only on game_notes_, NOT conv.active_game_id_.
  assert(conv.active_game_id().empty());

  const auto rej_game = conv.send_user_message("/remember game: Use Moonveil", mock, nullptr, false);
  assert(!rej_game.ok);
  assert(rej_game.storage_status == orbit::MemoryStoreStatus::InvalidGameId);
  assert(!conv.add_memory("Should fail", "game", false, err));
  assert(conv.last_storage_result().status == orbit::MemoryStoreStatus::InvalidGameId);
  assert(!conv.send_user_message("/memories game", mock, nullptr, false).ok);
  assert(mock.calls == 0);  // Zero LLM calls!
  pass("Game-scoped /remember, add_memory and /memories rejected without active_game_id");

  // Test 11: General /remember behaviour (flags, near-dup non-merge, bad syntax).
  assert(!conv.send_user_message("/remember", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/remember --bogus hello", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/remember general: game: conflict", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/remember general:", mock, nullptr, false).ok);

  const auto g1 = conv.send_user_message(
      "/remember general: Prefer dark UI theme with subtle audio cues", mock, nullptr, false);
  assert(g1.ok);
  assert(g1.assistant_message.content.find("scope=general") != std::string::npos);
  assert(g1.assistant_message.content.find("Prefer dark UI theme with subtle audio cues") !=
         std::string::npos);

  const auto g_near = conv.send_user_message(
      "/remember --general Prefer dark UI theme with subtle audio cues always", mock, nullptr, false);
  assert(g_near.ok);
  assert(g_near.assistant_message.content.find("NOT merged") != std::string::npos);

  // Near-duplicate must NOT have silently merged the two records.
  std::vector<orbit::MemoryRecord> gen_recs;
  assert(store.list_records(orbit::MemoryScope::General, {}, gen_recs).ok);
  assert(gen_recs.size() == 2);
  const std::string gen_id_1 = gen_recs[0].id;
  const std::string gen_id_2 = gen_recs[1].id;

  // Exact duplicate also appends an honest warning pointing to the existing ID.
  const auto g_exact = conv.send_user_message(
      "/remember --general Prefer dark UI theme with subtle audio cues", mock, nullptr, false);
  assert(g_exact.ok);
  assert(g_exact.assistant_message.content.find("identical memory already exists") !=
         std::string::npos);
  assert(store.list_records(orbit::MemoryScope::General, {}, gen_recs).ok);
  assert(gen_recs.size() == 3);

  const auto g_pin = conv.send_user_message("/remember --general --pin Always avoid story spoilers", mock, nullptr, false);
  assert(g_pin.ok);
  assert(g_pin.assistant_message.content.find("pinned") != std::string::npos);
  assert(store.list_records(orbit::MemoryScope::General, {}, gen_recs).ok);
  std::string pinned_id;
  for (const auto& r : gen_recs) {
    if (r.pinned) pinned_id = r.id;
  }
  assert(!pinned_id.empty());

  const auto list_pin = conv.send_user_message("/memories pinned", mock, nullptr, false);
  assert(list_pin.ok);
  assert(list_pin.assistant_message.content.find("Always avoid story spoilers") != std::string::npos);
  assert(list_pin.assistant_message.content.find("Prefer dark UI theme") == std::string::npos);
  assert(mock.calls == 0);
  pass("General /remember flags, validation, pinned flag & near-duplicate non-merge work cleanly");

  // Test 12: Game-scoped /remember behaviour.
  conv.set_active_game_id("elden-ring");
  const auto gm1 = conv.send_user_message("/remember game: Use Bloodhound Fang", mock, nullptr, false);
  assert(gm1.ok);
  assert(gm1.assistant_message.content.find("scope=game") != std::string::npos);
  assert(gm1.assistant_message.content.find("game=elden-ring") != std::string::npos);
  std::vector<orbit::MemoryRecord> er_recs;
  assert(store.list_records(orbit::MemoryScope::Game, "elden-ring", er_recs).ok);
  assert(er_recs.size() == 1);
  assert(er_recs[0].game_id == "elden-ring");
  assert(er_recs[0].source == orbit::MemorySource::SlashRemember);

  // Explicit general: while a game IS active still saves to General.
  const auto gen_while_game = conv.send_user_message("/remember general: Play evenings only", mock, nullptr, false);
  assert(gen_while_game.ok);
  assert(gen_while_game.assistant_message.content.find("scope=general") != std::string::npos);
  assert(store.list_records(orbit::MemoryScope::Game, "elden-ring", er_recs).ok);
  assert(er_recs.size() == 1);

  const auto list_game = conv.send_user_message("/memories game", mock, nullptr, false);
  assert(list_game.ok);
  assert(list_game.assistant_message.content.find("Use Bloodhound Fang") != std::string::npos);
  assert(list_game.assistant_message.content.find("Play evenings only") == std::string::npos);
  assert(mock.calls == 0);
  pass("Game-scoped /remember saves with canonical game_id and respects explicit general: override");

  // Test 14: Specific memory deletion, bulk refusal & cross-scope ambiguity refusal.
  assert(!conv.send_user_message("/forget", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget all", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget *", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget general", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget game", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget episodic", mock, nullptr, false).ok);
  assert(!conv.send_user_message("/forget general all", mock, nullptr, false).ok);

  // Delete one specific unpinned General memory; verify the other remains untouched.
  const auto del_one = conv.send_user_message("/forget " + gen_id_1, mock, nullptr, false);
  assert(del_one.ok);
  assert(del_one.assistant_message.content.find(gen_id_1) != std::string::npos);
  orbit::MemoryRecord probe;
  assert(store.get_record(orbit::MemoryScope::General, {}, gen_id_1, probe).status ==
         orbit::MemoryStoreStatus::NotFound);
  assert(store.get_record(orbit::MemoryScope::General, {}, gen_id_2, probe).ok);

  // Ambiguity check: same ID in both General and elden-ring must be refused unscoped.
  orbit::MemoryRecord shared_g;
  shared_g.id = "shared-dup-id";
  shared_g.scope = orbit::MemoryScope::General;
  shared_g.category = "general";
  shared_g.text = "Shared ID general copy";
  shared_g.created_at_ms = 100;
  shared_g.updated_at_ms = 100;
  shared_g.last_accessed_ms = 100;
  assert(store.upsert_record(shared_g).ok);
  orbit::MemoryRecord shared_gm = shared_g;
  shared_gm.scope = orbit::MemoryScope::Game;
  shared_gm.game_id = "elden-ring";
  shared_gm.category = "game";
  shared_gm.text = "Shared ID game copy";
  assert(store.upsert_record(shared_gm).ok);

  const auto ambig = conv.send_user_message("/forget shared-dup-id", mock, nullptr, false);
  assert(!ambig.ok);
  assert(ambig.assistant_message.content.empty());
  assert(ambig.error.find("Ambiguous") != std::string::npos);
  // Both copies still exist!
  assert(store.get_record(orbit::MemoryScope::General, {}, "shared-dup-id", probe).ok);
  assert(store.get_record(orbit::MemoryScope::Game, "elden-ring", "shared-dup-id", probe).ok);

  // Explicit scoped delete removes ONLY the game copy.
  const auto scoped_del = conv.send_user_message("/forget game shared-dup-id", mock, nullptr, false);
  assert(scoped_del.ok);
  assert(store.get_record(orbit::MemoryScope::General, {}, "shared-dup-id", probe).ok);
  assert(store.get_record(orbit::MemoryScope::Game, "elden-ring", "shared-dup-id", probe).status ==
         orbit::MemoryStoreStatus::NotFound);
  pass("Specific /forget, bulk-category refusal & cross-scope ambiguity refusal verified");

  // Test 15: Missing memory and storage error handling.
  const auto missing = conv.send_user_message("/forget does-not-exist-99", mock, nullptr, false);
  assert(!missing.ok);
  assert(missing.storage_status == orbit::MemoryStoreStatus::NotFound);
  assert(!missing.storage_warning);

  FailingCommandStore failing;
  orbit::GameNotesManager fn;
  orbit::ConversationManager fconv(failing, fn, "fail-cmd");
  const auto fw = fconv.send_user_message("/remember Cannot persist", mock, nullptr, false);
  assert(!fw.ok);
  assert(fw.storage_warning);
  assert(fw.storage_status == orbit::MemoryStoreStatus::IoError);

  const auto fdel = fconv.send_user_message("/forget general existing-id", mock, nullptr, false);
  assert(!fdel.ok);
  assert(fdel.storage_warning);
  assert(fdel.storage_status == orbit::MemoryStoreStatus::IoError);

  failing.fail_reads = true;
  const auto fdel_read = fconv.send_user_message("/forget general existing-id", mock, nullptr, false);
  assert(!fdel_read.ok);
  assert(fdel_read.storage_warning);
  assert(fdel_read.storage_status == orbit::MemoryStoreStatus::IoError);

  const auto flist = fconv.send_user_message("/memories list", mock, nullptr, false);
  assert(!flist.ok);
  assert(flist.storage_warning);
  assert(flist.storage_status == orbit::MemoryStoreStatus::CorruptData);
  pass("Missing memory returns NotFound and storage errors propagate honestly");

  // Test 16: Pinned memory protection (rollover never touches pinned; /forget requires --force).
  for (int i = 0; i < 130; ++i) {
    assert(store.append_episodic_message(
                 make_msg("cmd-conv", "ep-p-" + std::to_string(i), 5000 + i * 10,
                          "Chat filler turn " + std::to_string(i)))
               .ok);
  }
  assert(store.get_record(orbit::MemoryScope::General, {}, pinned_id, probe).ok);
  assert(probe.pinned);

  const auto refuse_pin = conv.send_user_message("/forget " + pinned_id, mock, nullptr, false);
  assert(!refuse_pin.ok);
  assert(refuse_pin.error.find("pinned") != std::string::npos);
  assert(refuse_pin.error.find("--force") != std::string::npos);
  assert(store.get_record(orbit::MemoryScope::General, {}, pinned_id, probe).ok);

  const auto force_pin = conv.send_user_message("/forget general " + pinned_id + " --force", mock, nullptr, false);
  assert(force_pin.ok);
  assert(force_pin.assistant_message.content.find("forced-unpin-delete") != std::string::npos);
  assert(store.get_record(orbit::MemoryScope::General, {}, pinned_id, probe).status ==
         orbit::MemoryStoreStatus::NotFound);
  pass("Pinned memory survives episodic rollover and rejects /forget without --force");

  remove_temp_dir(root);
}

}  // namespace

int main() {
  std::cout << "Running ORBIT Phase 2.6D.2 episodic lifecycle & command tests...\n";
  test_1_to_5_and_7_migration_rollover_restart_and_idempotency();
  test_6_interrupted_rollover_recovery();
  test_8_9_10_archived_retrieval_and_isolation();
  test_11_to_16_explicit_memory_commands();
  std::cout << "episodic_lifecycle_tests: " << g_passed << "/16 checks passed\n";
  return 0;
}
