// Host unit & filesystem safety tests for Phase 2.6B Persistent Memory storage.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "core/knowledge_store.hpp"
#include "core/memory_store_v2.hpp"

namespace fs = std::filesystem;
using namespace orbit;

namespace {

int g_passed = 0;

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& label) {
    const std::string tmpl = "/tmp/orbit_mem_v2_" + label + "_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* created = ::mkdtemp(buf.data());
    assert(created != nullptr);
    path = created;
  }
  ~TempDir() {
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace, ec);
    for (auto it = fs::recursive_directory_iterator(path, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, ec);
    }
    fs::remove_all(path, ec);
  }
};

std::string read_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

void write_file(const fs::path& p, const std::string& data) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  assert(out.is_open());
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
}

std::size_t count_files(const fs::path& dir) {
  std::size_t n = 0;
  if (!fs::exists(dir)) return 0;
  for (const auto& e : fs::directory_iterator(dir)) {
    if (e.is_regular_file()) ++n;
  }
  return n;
}

MemoryRecord make_rec(const std::string& id,
                      MemoryScope scope,
                      const std::string& game_id,
                      const std::string& text,
                      const std::string& category = "general",
                      bool pinned = false) {
  MemoryRecord r;
  r.id = id;
  r.scope = scope;
  r.game_id = game_id;
  r.category = category;
  r.text = text;
  r.created_at_ms = 1700000000000LL;
  r.updated_at_ms = 1700000000000LL;
  r.last_accessed_ms = 1700000000000LL;
  r.importance = default_importance_for_source(MemorySource::UserExplicit);
  r.pinned = pinned;
  r.source = MemorySource::UserExplicit;
  r.provenance = "unit_test";
  return r;
}

EpisodicMessageRecord make_msg(const std::string& conv_id,
                               const std::string& id,
                               MessageRole role,
                               const std::string& content,
                               const std::string& game_id = {}) {
  EpisodicMessageRecord m;
  m.conversation_id = conv_id;
  m.game_id = game_id;
  m.message.id = id;
  m.message.role = role;
  m.message.content = content;
  m.message.timestamp_ms = 1700000001000LL;
  m.message.provider_id = "openai-http";
  m.message.model_id = "test-model";
  m.source = MemorySource::UserExplicit;
  m.provenance = "unit_test";
  return m;
}

EpisodicSummary make_summary(const std::string& id,
                             const std::string& conv_id,
                             const std::string& text,
                             const std::string& game_id = {}) {
  EpisodicSummary s;
  s.id = id;
  s.conversation_id = conv_id;
  s.game_id = game_id;
  s.text = text;
  s.turn_range_start = 1;
  s.turn_range_end = 10;
  s.message_count = 10;
  s.created_at_ms = 1700000002000LL;
  s.updated_at_ms = 1700000002000LL;
  s.last_accessed_ms = 1700000002000LL;
  s.importance = default_importance_for_source(MemorySource::EpisodicConsolidation);
  s.source = MemorySource::EpisodicConsolidation;
  s.provenance = "extractive";
  return s;
}

void test_layout_crud_and_reload() {
  TempDir tmp("crud");
  const fs::path root = tmp.path / "memory";

  FilesystemPersistentMemoryStore store;
  auto ir = store.init(root.string());
  assert(ir.ok);
  assert(fs::is_directory(root));
  assert(fs::is_directory(root / "games"));
  assert(fs::is_directory(root / "episodic"));
  assert(fs::is_directory(root / "quarantine"));

  // General CRUD.
  assert(store.upsert_record(make_rec("g1", MemoryScope::General, "", "Prefers brief replies", "preference", true)).ok);
  auto upd = make_rec("g1", MemoryScope::General, "", "Prefers very brief tactical replies", "preference", true);
  upd.access_count = 3;
  assert(store.update_record(upd).ok);
  assert(store.update_record(make_rec("missing", MemoryScope::General, "", "x")).status == MemoryStoreStatus::NotFound);

  // Per-game CRUD & strict isolation.
  assert(store.upsert_record(make_rec("er1", MemoryScope::Game, "elden-ring", "Using strength build", "build", false)).ok);
  assert(store.upsert_record(make_rec("h1", MemoryScope::Game, "hades-2", "Focusing on staff boons", "build", false)).ok);

  // Episodic message & summary CRUD.
  assert(store.append_episodic_message(make_msg("ps5-main", "m1", MessageRole::User, "How do I beat Margit?", "elden-ring")).ok);
  assert(store.append_episodic_message(make_msg("ps5-main", "m2", MessageRole::Assistant, "Stay patient and punish jumps.", "elden-ring")).ok);
  assert(store.upsert_episodic_summary(make_summary("s1", "ps5-main", "Discussed Margit phase 1 openings.", "elden-ring")).ok);

  // Reload in a fresh store instance.
  FilesystemPersistentMemoryStore reloaded;
  assert(reloaded.init(root.string()).ok);

  std::vector<MemoryRecord> gen, er, h2, empty_game;
  assert(reloaded.list_records(MemoryScope::General, "", gen).ok && gen.size() == 1);
  assert(gen[0].text == "Prefers very brief tactical replies" && gen[0].pinned && gen[0].access_count == 3);
  assert(gen[0].content_hash == compute_sha256_hex(gen[0].text));

  assert(reloaded.list_records(MemoryScope::Game, "elden-ring", er).ok && er.size() == 1);
  assert(er[0].text == "Using strength build");
  assert(reloaded.list_records(MemoryScope::Game, "hades-2", h2).ok && h2.size() == 1);
  assert(reloaded.list_records(MemoryScope::Game, "hollow-knight", empty_game).ok && empty_game.empty());

  std::vector<std::string> gids;
  assert(reloaded.list_game_ids(gids).ok && gids.size() == 2);

  MemoryRecord got;
  assert(reloaded.get_record(MemoryScope::Game, "elden-ring", "er1", got).ok);
  assert(reloaded.get_record(MemoryScope::Game, "hades-2", "er1", got).status == MemoryStoreStatus::NotFound);

  std::vector<EpisodicMessageRecord> msgs;
  assert(reloaded.list_episodic_messages("ps5-main", msgs).ok && msgs.size() == 2);
  assert(msgs[0].game_id == "elden-ring" && msgs[1].message.model_id == "test-model");

  std::vector<EpisodicSummary> sums;
  assert(reloaded.list_episodic_summaries(sums).ok && sums.size() == 1);
  assert(sums[0].provenance == "extractive" && sums[0].turn_range_end == 10);

  const auto usage = reloaded.storage_usage();
  assert(usage.general_records == 1 && usage.game_files == 2 && usage.game_records == 2);
  assert(usage.episodic_messages == 2 && usage.episodic_summaries == 1);
  assert(usage.total_bytes > 0);

  assert(reloaded.remove_record(MemoryScope::Game, "hades-2", "h1").ok);
  assert(reloaded.list_game_ids(gids).ok && gids.size() == 1);
  assert(reloaded.remove_episodic_summary("s1").ok);
  assert(reloaded.list_episodic_summaries(sums).ok && sums.empty());

  const auto health = reloaded.health_report();
  assert(health.healthy && health.writable && !health.memory_only_mode);
  assert(health.corrupt_files_detected == 0 && health.quarantined_files == 0);
  ++g_passed;
  std::cout << "[PASS] layout, CRUD, isolation, reload, usage\n";
}

void test_validation_utf8_gameid_duplicates_limits() {
  TempDir tmp("validation");
  FilesystemPersistentMemoryStore store;
  MemoryPolicy pol;
  pol.max_text_bytes = 64;
  pol.max_summary_bytes = 80;
  pol.max_message_bytes = 64;
  pol.max_general_records = 2;
  pol.max_per_game_records = 2;
  pol.reject_duplicate_content = true;
  assert(store.init((tmp.path / "memory").string(), pol).ok);

  // Scope isolation checks.
  assert(store.upsert_record(make_rec("bad1", MemoryScope::General, "elden-ring", "leak")).status ==
         MemoryStoreStatus::InvalidArgument);
  assert(store.upsert_record(make_rec("bad2", MemoryScope::Game, "", "missing game")).status ==
         MemoryStoreStatus::InvalidGameId);

  // Invalid game IDs.
  for (const char* bad_gid : {"../evil", "EldenRing", "a/b", "bad id", "-lead", ".hidden"}) {
    assert(store.upsert_record(make_rec("badgid", MemoryScope::Game, bad_gid, "text")).status ==
           MemoryStoreStatus::InvalidGameId);
  }

  // Invalid UTF-8.
  auto bad_utf8 = make_rec("utf1", MemoryScope::General, "", std::string("bad\xFF\xFEutf8"));
  assert(store.upsert_record(bad_utf8).status == MemoryStoreStatus::InvalidUtf8);
  auto bad_sum_utf8 = make_summary("sbad", "ps5-main", std::string("bad\xC0\xAFutf8"));
  assert(store.upsert_episodic_summary(bad_sum_utf8).status == MemoryStoreStatus::InvalidUtf8);
  auto bad_msg_utf8 = make_msg("ps5-main", "mbad", MessageRole::User, std::string("bad\x80"));
  assert(store.append_episodic_message(bad_msg_utf8).status == MemoryStoreStatus::InvalidUtf8);

  // Hash mismatch rejected on write.
  auto bad_hash = make_rec("hbad", MemoryScope::General, "", "Valid text");
  bad_hash.content_hash = std::string(64, '0');
  assert(store.upsert_record(bad_hash).status == MemoryStoreStatus::CorruptData);

  // Entry size limits.
  assert(store.upsert_record(make_rec("big1", MemoryScope::General, "", std::string(65, 'a'))).status ==
         MemoryStoreStatus::SizeLimitExceeded);
  assert(store.upsert_episodic_summary(make_summary("sbig", "ps5-main", std::string(81, 'b'))).status ==
         MemoryStoreStatus::SizeLimitExceeded);
  assert(store.append_episodic_message(make_msg("ps5-main", "mbig", MessageRole::User, std::string(65, 'c'))).status ==
         MemoryStoreStatus::SizeLimitExceeded);

  // Duplicate content & duplicate message ID & record count limit.
  assert(store.upsert_record(make_rec("g1", MemoryScope::General, "", "Fact one")).ok);
  assert(store.upsert_record(make_rec("g2", MemoryScope::General, "", "Fact one")).status ==
         MemoryStoreStatus::DuplicateContent);
  assert(store.upsert_record(make_rec("g2", MemoryScope::General, "", "Fact two")).ok);
  assert(store.upsert_record(make_rec("g3", MemoryScope::General, "", "Fact three")).status ==
         MemoryStoreStatus::SizeLimitExceeded);

  // Duplicate episodic message ID rejected.
  assert(store.append_episodic_message(make_msg("ps5-main", "m1", MessageRole::User, "Hello")).ok);
  assert(store.append_episodic_message(make_msg("ps5-main", "m1", MessageRole::User, "Hello again")).status ==
         MemoryStoreStatus::AlreadyExists);

  // Per-file size limit enforced.
  MemoryPolicy tiny;
  tiny.max_file_bytes = 64;
  FilesystemPersistentMemoryStore tiny_store;
  assert(tiny_store.init((tmp.path / "tiny_mem").string(), tiny).ok);
  assert(tiny_store.upsert_record(make_rec("t1", MemoryScope::General, "", "Exceeds tiny file cap")).status ==
         MemoryStoreStatus::SizeLimitExceeded);

  ++g_passed;
  std::cout << "[PASS] validation, UTF-8, game_id, hashes, duplicates, size limits\n";
}

void test_symlink_rejection() {
  TempDir tmp("symlink");
  const fs::path root = tmp.path / "memory";
  const fs::path outside = tmp.path / "outside.jsonl";
  write_file(outside, "sensitive\n");

  // Traversal in memory_root rejected.
  FilesystemPersistentMemoryStore bad_root;
  assert(bad_root.init((tmp.path / "a/../memory").string()).status == MemoryStoreStatus::PathUnsafe);

  fs::create_directories(root / "games");
  fs::create_directories(root / "episodic");
  fs::create_directories(root / "quarantine");
  assert(::symlink(outside.c_str(), (root / "general.jsonl").c_str()) == 0);
  assert(::symlink(outside.c_str(), (root / "games" / "elden-ring.jsonl").c_str()) == 0);

  FilesystemPersistentMemoryStore store;
  auto ir = store.init(root.string());
  assert(ir.ok);  // Non-fatal: startup continues!
  const auto h = store.health_report();
  assert(!h.healthy && h.corrupt_files_detected >= 2);

  // Refuses to overwrite symlinked general.jsonl.
  assert(store.upsert_record(make_rec("g1", MemoryScope::General, "", "Should fail")).status ==
         MemoryStoreStatus::PathUnsafe);
  assert(read_file(outside) == "sensitive\n");

  // Refuses to migrate from symlinked legacy file.
  const fs::path sym_legacy = tmp.path / "legacy_link.json";
  assert(::symlink(outside.c_str(), sym_legacy.c_str()) == 0);
  assert(store.migrate_from_legacy_json(sym_legacy.string()).status == MemoryStoreStatus::PathUnsafe);
  ++g_passed;
  std::cout << "[PASS] symlink & traversal rejection\n";
}

void test_backup_recovery_truncation_corrupt_schema_quarantine() {
  TempDir tmp("recovery");
  const fs::path root = tmp.path / "memory";

  {
    FilesystemPersistentMemoryStore s;
    assert(s.init(root.string()).ok);
    assert(s.upsert_record(make_rec("g1", MemoryScope::General, "", "Version one")).ok);
    assert(s.upsert_record(make_rec("g2", MemoryScope::General, "", "Version two")).ok);  // creates general.jsonl.bak
    assert(fs::exists(root / "general.jsonl.bak"));
    assert(s.migrate_from_legacy_json((tmp.path / "none.json").string()).ok);  // creates schema.json
  }

  // Corrupt primary general.jsonl with truncated JSONL line -> must recover from .bak and quarantine bad file.
  write_file(root / "general.jsonl", "{\"schema_version\":2,\"id\":\"g1\",\"broken");
  // Also corrupt schema.json (no .bak exists yet) -> must quarantine without losing general records.
  write_file(root / "schema.json", "{not-json");

  FilesystemPersistentMemoryStore recovered;
  assert(recovered.init(root.string()).ok);
  const auto h = recovered.health_report();
  assert(h.recovered_from_backup);
  assert(h.quarantined_files >= 2);
  assert(h.corrupt_files_detected >= 2);
  assert(count_files(root / "quarantine") >= 2);

  std::vector<MemoryRecord> recs;
  assert(recovered.list_records(MemoryScope::General, "", recs).ok);
  assert(recs.size() == 1 && recs[0].id == "g1" && recs[0].text == "Version one");

  // Tampered SHA-256 inside a game file with no .bak -> quarantined safely, empty state.
  const fs::path bad_game = root / "games" / "bad-game.jsonl";
  assert(recovered.upsert_record(make_rec("bg1", MemoryScope::Game, "bad-game", "Original text")).ok);
  std::string raw = read_file(bad_game);
  const auto pos = raw.find("Original text");
  assert(pos != std::string::npos);
  raw.replace(pos, 13, "Tampered text");
  write_file(bad_game, raw);

  FilesystemPersistentMemoryStore after_tamper;
  assert(after_tamper.init(root.string()).ok);
  std::vector<MemoryRecord> bg;
  assert(after_tamper.list_records(MemoryScope::Game, "bad-game", bg).ok && bg.empty());
  assert(after_tamper.health_report().quarantined_files >= 1);

  // Duplicate IDs inside JSONL file rejected as corrupt & quarantined.
  const fs::path dup_file = root / "games" / "dup-game.jsonl";
  assert(after_tamper.upsert_record(make_rec("dg1", MemoryScope::Game, "dup-game", "Only once")).ok);
  const std::string line = read_file(dup_file);
  write_file(dup_file, line + line);
  FilesystemPersistentMemoryStore after_dup;
  assert(after_dup.init(root.string()).ok);
  std::vector<MemoryRecord> dg;
  assert(after_dup.list_records(MemoryScope::Game, "dup-game", dg).ok && dg.empty());
  assert(after_dup.health_report().quarantined_files >= 1);

  ++g_passed;
  std::cout << "[PASS] backup recovery, truncated JSONL, corrupt schema, hash tamper, quarantine\n";
}

void test_legacy_migration_interrupted_and_idempotent() {
  TempDir tmp("migration");
  const fs::path root = tmp.path / "memory";
  const fs::path legacy = tmp.path / "orbit_memory.json";

  const std::string legacy_payload =
      R"({"version":1,"memories":[)"
      R"({"id":"m1","category":"preference","text":"Likes stealth builds","created_at_ms":1000,"pinned":true},)"
      R"({"id":"m2","category":"game","text":"Beat boss using fire","created_at_ms":2000,"pinned":false})"
      R"(],"messages":[)"
      R"({"conversation_id":"ps5-main","id":"u1","role":"user","content":"Hello ORBIT","timestamp_ms":3000,"provider_id":"","model_id":"","is_fallback":false,"fallback_reason":""},)"
      R"({"conversation_id":"ps5-main","id":"a1","role":"assistant","content":"Ready.","timestamp_ms":3001,"provider_id":"offline-fallback","model_id":"orbit-offline-recall","is_fallback":true,"fallback_reason":"offline"})"
      R"(]})";
  write_file(legacy, legacy_payload);
  const std::string orig_sha = compute_sha256_hex(legacy_payload);

  // Simulate an interrupted prior migration: m1 already written to general.jsonl, schema.json absent.
  {
    FilesystemPersistentMemoryStore partial;
    assert(partial.init(root.string()).ok);
    auto m1 = make_rec("m1", MemoryScope::General, "", "Likes stealth builds", "preference", true);
    m1.created_at_ms = 1000;
    m1.updated_at_ms = 1000;
    m1.last_accessed_ms = 1000;
    m1.importance = default_importance_for_source(MemorySource::MigratedLegacy);
    m1.source = MemorySource::MigratedLegacy;
    m1.provenance = "legacy_v1:category=preference";
    assert(partial.upsert_record(m1).ok);
    assert(!fs::exists(root / "schema.json"));
  }

  // Run migration — must recover cleanly with zero duplicates and commit schema.json.
  FilesystemPersistentMemoryStore store;
  assert(store.init(root.string()).ok);
  assert(store.migrate_from_legacy_json(legacy.string()).ok);
  assert(fs::exists(root / "schema.json"));
  const auto meta = store.schema_metadata();
  assert(meta.migrated_from_v1 && meta.migration_verified);
  assert(meta.legacy_file_sha256 == orig_sha);

  // Verify legacy file untouched byte-for-byte.
  assert(compute_sha256_hex(read_file(legacy)) == orig_sha);

  // Verify zero invented game IDs and preserved categories/provenance.
  std::vector<MemoryRecord> gen;
  assert(store.list_records(MemoryScope::General, "", gen).ok && gen.size() == 2);
  std::vector<std::string> gids;
  assert(store.list_game_ids(gids).ok && gids.empty());
  bool saw_game_cat = false;
  for (const auto& r : gen) {
    assert(r.game_id.empty());
    assert(r.source == MemorySource::MigratedLegacy);
    if (r.id == "m2") {
      saw_game_cat = (r.category == "game" && r.provenance == "legacy_v1:category=game");
    }
  }
  assert(saw_game_cat);

  // Verify episodic messages preserved with fallback provenance.
  std::vector<EpisodicMessageRecord> msgs;
  assert(store.list_episodic_messages("ps5-main", msgs).ok && msgs.size() == 2);
  assert(msgs[1].message.is_fallback && msgs[1].message.provider_id == "offline-fallback");
  assert(msgs[1].source == MemorySource::MigratedLegacy);

  // Repeated migration call must be an idempotent no-op with zero duplicates.
  assert(store.migrate_from_legacy_json(legacy.string()).ok);
  assert(store.list_records(MemoryScope::General, "", gen).ok && gen.size() == 2);
  assert(store.list_episodic_messages("ps5-main", msgs).ok && msgs.size() == 2);

  ++g_passed;
  std::cout << "[PASS] legacy migration (interrupted recovery, idempotent, no invented game IDs, untouched v1)\n";
}

void test_storage_unavailable_and_knowledge_independence() {
  TempDir tmp("fallback");

  // Block root path with a regular file -> init falls back cleanly to memory-only mode.
  const fs::path blocker = tmp.path / "not_a_dir";
  write_file(blocker, "block");
  FilesystemPersistentMemoryStore fallback_store;
  auto fr = fallback_store.init(blocker.string());
  assert(!fr.ok && fr.status == MemoryStoreStatus::MemoryOnlyFallback);
  assert(fallback_store.is_memory_only_mode());
  assert(fallback_store.health_report().memory_only_mode);
  assert(fallback_store.upsert_record(make_rec("mem1", MemoryScope::General, "", "In-memory only")).ok);
  std::vector<MemoryRecord> mems;
  assert(fallback_store.list_records(MemoryScope::General, "", mems).ok && mems.size() == 1);

  // Knowledge pack deletion must never touch personal game memories.
  FilesystemKnowledgeStore kb;
  assert(kb.init((tmp.path / "knowledge").string()).ok);
  GameKnowledgeManifest manifest;
  manifest.game_id = "elden-ring";
  manifest.display_name = "Elden Ring";
  assert(kb.register_game(manifest).ok);

  FilesystemPersistentMemoryStore pmem;
  assert(pmem.init((tmp.path / "memory").string()).ok);
  assert(pmem.upsert_record(make_rec("er1", MemoryScope::Game, "elden-ring", "Keep my build note", "build", true)).ok);

  assert(kb.remove_game("elden-ring").ok);
  std::vector<MemoryRecord> er;
  assert(pmem.list_records(MemoryScope::Game, "elden-ring", er).ok && er.size() == 1);
  assert(er[0].text == "Keep my build note");

  ++g_passed;
  std::cout << "[PASS] memory-only fallback & knowledge-pack independence\n";
}

}  // namespace

int main() {
  test_layout_crud_and_reload();
  test_validation_utf8_gameid_duplicates_limits();
  test_symlink_rejection();
  test_backup_recovery_truncation_corrupt_schema_quarantine();
  test_legacy_migration_interrupted_and_idempotent();
  test_storage_unavailable_and_knowledge_independence();
  std::cout << "memory_store_v2_tests: " << g_passed << "/6 test groups passed\n";
  return 0;
}
