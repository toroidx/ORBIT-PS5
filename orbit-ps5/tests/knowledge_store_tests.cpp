// Host unit tests for Phase 2.5B offline knowledge storage & game profiles.
//
// Covers canonical game_id validation, traversal/symlink rejection, registration,
// duplicate rejection, manifest roundtrip, JSONL bounded streaming & byte-offset
// reads, corrupt/truncated record detection, UTF-8 validation, size limits,
// atomic update failure preservation, orphaned temp cleanup, SHA-256 vectors,
// ResourceManager budgeted fields, and reentrant cleanup safety.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <sys/stat.h>
#include <unistd.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "core/knowledge_store.hpp"
#include "core/knowledge_types.hpp"
#include "core/resource_manager.hpp"

namespace fs = std::filesystem;

namespace {

constexpr std::uint64_t MiB(std::uint64_t n) { return n * 1024ull * 1024ull; }

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "[PASS] " << name << "\n";
}

struct ScopedTempDir {
  std::string path;
  explicit ScopedTempDir(const char* tag) {
    std::string tmpl = std::string("/tmp/orbit_kb_") + tag + "_XXXXXX";
    char* created = ::mkdtemp(&tmpl[0]);
    assert(created != nullptr);
    path = created;
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_raw(const std::string& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(out.is_open());
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
  assert(out.good());
}

std::string read_raw(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in.is_open());
  std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return data;
}

orbit::GameKnowledgeManifest make_manifest(const std::string& id, const std::string& name) {
  orbit::GameKnowledgeManifest m;
  m.game_id = id;
  m.display_name = name;
  m.platform = "PS5";
  m.content_version = "1.0.0";
  m.categories = {orbit::KnowledgeCategory::Boss, orbit::KnowledgeCategory::Build};
  m.tags = {"action", "rpg"};
  m.source = "User-supplied personal notes";
  m.license = "CC0-1.0";
  return m;
}

orbit::KnowledgeEntry make_entry(const std::string& game_id,
                                 const std::string& id,
                                 const std::string& title,
                                 const std::string& content,
                                 orbit::KnowledgeCategory cat = orbit::KnowledgeCategory::Boss,
                                 orbit::SpoilerLevel spoiler = orbit::SpoilerLevel::None) {
  orbit::KnowledgeEntry e;
  e.game_id = game_id;
  e.id = id;
  e.title = title;
  e.content = content;
  e.category = cat;
  e.spoiler_level = spoiler;
  e.tags = {"guide", "verified"};
  e.source = "Personal Field Notes §1";
  return e;
}

void test_sha256_vectors() {
  assert(orbit::compute_sha256_hex("") ==
         "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  assert(orbit::compute_sha256_hex("abc") ==
         "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  pass("sha256 known vectors");
}

void test_canonical_game_id_validation() {
  // Valid IDs
  assert(orbit::is_valid_game_id("elden-ring"));
  assert(orbit::is_valid_game_id("game_01"));
  assert(orbit::is_valid_game_id("a"));
  assert(orbit::is_valid_game_id("0-9_a-z"));
  assert(orbit::is_valid_game_id(std::string(orbit::kMaxGameIdLength, 'x')));

  // Invalid IDs
  assert(!orbit::is_valid_game_id(""));
  assert(!orbit::is_valid_game_id(std::string(orbit::kMaxGameIdLength + 1, 'x')));
  assert(!orbit::is_valid_game_id("EldenRing"));          // uppercase
  assert(!orbit::is_valid_game_id("elden ring"));         // space
  assert(!orbit::is_valid_game_id("-leading-dash"));      // leading dash
  assert(!orbit::is_valid_game_id("_leading_under"));     // leading underscore
  assert(!orbit::is_valid_game_id(".hidden"));            // dotfile
  assert(!orbit::is_valid_game_id(".."));                 // traversal
  assert(!orbit::is_valid_game_id("../etc"));             // traversal
  assert(!orbit::is_valid_game_id("a/b"));                // slash
  assert(!orbit::is_valid_game_id("a\\b"));               // backslash
  assert(!orbit::is_valid_game_id("foo..bar"));           // dots
  assert(!orbit::is_valid_game_id("foo%2fbar"));          // percent
  assert(!orbit::is_valid_game_id(std::string("ok\0bad", 6)));  // embedded NUL
  assert(!orbit::is_valid_game_id("bad\nid"));            // control char
  assert(!orbit::is_valid_game_id("caf\xC3\xA9"));        // non-ASCII

  // Verify invalid IDs are rejected before any filesystem operation.
  ScopedTempDir dir("badid");
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(dir.path + "/knowledge").ok);
  for (const char* bad : {"../escape", "a/b", "UPPER", ".tmp_evil", ""}) {
    auto rr = store.register_game(make_manifest(bad, "Bad Game"));
    assert(!rr.ok);
    assert(rr.status == orbit::KnowledgeStoreStatus::InvalidGameId);
  }
  assert(!fs::exists(dir.path + "/escape"));
  assert(!fs::exists(dir.path + "/knowledge/games/a"));
  assert(!fs::exists(dir.path + "/knowledge/games/.tmp_evil"));
  pass("canonical game_id validation and traversal rejection");
}

void test_utf8_validation() {
  assert(orbit::is_valid_utf8("Hello, world! \n\t\r"));
  assert(orbit::is_valid_utf8("Caf\xC3\xA9"));                 // 2-byte U+00E9
  assert(orbit::is_valid_utf8("\xE2\x80\x94"));                // 3-byte em dash
  assert(orbit::is_valid_utf8("\xF0\x9F\x8E\xAE"));            // 4-byte emoji
  assert(!orbit::is_valid_utf8("bad\x01ctrl", true));          // disallowed control byte
  assert(!orbit::is_valid_utf8("no\nws", false));              // control ws disallowed
  assert(!orbit::is_valid_utf8("\xC0\xAF"));                   // overlong 2-byte
  assert(!orbit::is_valid_utf8("\xE0\x80\xAF"));               // overlong 3-byte
  assert(!orbit::is_valid_utf8("\xED\xA0\x80"));               // UTF-16 surrogate
  assert(!orbit::is_valid_utf8("\xF0\x80\x80\xAF"));           // overlong 4-byte
  assert(!orbit::is_valid_utf8("\xF4\x90\x80\x80"));           // > U+10FFFF
  assert(!orbit::is_valid_utf8("\xE2\x80"));                   // truncated 3-byte
  assert(!orbit::is_valid_utf8("\x80"));                       // stray continuation
  assert(!orbit::is_valid_utf8("\xFF"));                       // invalid lead byte
  pass("utf8 validation");
}

void test_register_duplicate_manifest_roundtrip_and_isolation() {
  ScopedTempDir dir("reg");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;

  // Uninitialized operations fail honestly.
  std::vector<orbit::KnowledgeRegistryEntry> list;
  assert(store.list_games(list).status == orbit::KnowledgeStoreStatus::NotInitialized);

  assert(store.init(root).ok);

  auto m1 = make_manifest("alpha-game", "Alpha \"Special\" \\ Edition — \xC3\xA9");
  assert(store.register_game(m1).ok);

  // Duplicate registration must fail without disturbing existing game.
  auto dup = store.register_game(make_manifest("alpha-game", "Conflicting Title"));
  assert(!dup.ok);
  assert(dup.status == orbit::KnowledgeStoreStatus::AlreadyExists);

  auto m2 = make_manifest("beta_game", "Beta Game");
  assert(store.register_game(m2).ok);

  // Verify on-disk layout matches spec exactly.
  assert(fs::is_regular_file(root + "/registry.json"));
  assert(fs::is_regular_file(root + "/games/alpha-game/manifest.json"));
  assert(fs::is_regular_file(root + "/games/alpha-game/entries.jsonl"));
  assert(fs::is_regular_file(root + "/games/alpha-game/metadata.json"));
  assert(fs::is_regular_file(root + "/games/beta_game/manifest.json"));

  // Reopen in a fresh store instance to verify persistence.
  orbit::FilesystemKnowledgeStore reopened;
  assert(reopened.init(root).ok);
  assert(reopened.list_games(list).ok);
  assert(list.size() == 2);

  orbit::GameKnowledgeManifest got;
  assert(reopened.get_manifest("alpha-game", got).ok);
  assert(got.display_name == m1.display_name);
  assert(got.platform == "PS5");
  assert(got.content_version == "1.0.0");
  assert(got.license == "CC0-1.0");
  assert(got.categories.size() == 2);
  assert(got.tags.size() == 2);
  assert(got.status == orbit::ManifestStatus::Empty);

  assert(reopened.get_manifest("nonexistent-game", got).status ==
         orbit::KnowledgeStoreStatus::NotFound);
  pass("register, duplicate rejection, manifest roundtrip, layout");
}

void test_jsonl_write_bounded_read_and_byte_offsets() {
  ScopedTempDir dir("jsonl");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("hollow-knight", "Hollow Knight")).ok);

  std::vector<orbit::KnowledgeEntry> entries;
  entries.push_back(make_entry("hollow-knight", "e1", "False Knight",
                               "Line 1: Jump over shockwave.\nLine 2: Hit \"armor\" \\ cracks.",
                               orbit::KnowledgeCategory::Boss, orbit::SpoilerLevel::None));
  entries.push_back(make_entry("hollow-knight", "e2", "Dashmaster",
                               "Charm found in Fungal Wastes \xE2\x80\x94 speeds up dash cooldown.",
                               orbit::KnowledgeCategory::Item, orbit::SpoilerLevel::Mid));
  entries.push_back(make_entry("hollow-knight", "e3", "True Ending Hint",
                               "Requires Void Heart \xF0\x9F\x8E\xAE before final fight.",
                               orbit::KnowledgeCategory::Lore, orbit::SpoilerLevel::Late));

  // Cross-game entry inside batch must be rejected.
  auto wrong_game = entries;
  wrong_game.push_back(make_entry("other-game", "e4", "Wrong", "Should fail"));
  assert(store.store_entries("hollow-knight", wrong_game).status ==
         orbit::KnowledgeStoreStatus::InvalidGameId);

  // Store valid batch.
  assert(store.store_entries("hollow-knight", entries).ok);

  // Bounded paginated read (max_entries = 2, then remainder).
  orbit::KnowledgeReadOptions opts;
  opts.max_entries = 2;
  opts.start_offset = 0;
  opts.verify_hashes = true;
  auto page1 = store.read_entries("hollow-knight", opts);
  assert(page1.result.ok);
  assert(page1.entries.size() == 2);
  assert(page1.has_more);
  assert(page1.entries[0].id == "e1");
  assert(page1.entries[1].id == "e2");
  assert(page1.entries[0].content == entries[0].content);
  assert(page1.entries[1].content == entries[1].content);

  opts.start_offset = page1.next_offset;
  auto page2 = store.read_entries("hollow-knight", opts);
  assert(page2.result.ok);
  assert(page2.entries.size() == 1);
  assert(!page2.has_more);
  assert(page2.entries[0].id == "e3");
  assert(page2.entries[0].spoiler_level == orbit::SpoilerLevel::Late);

  // Random access via metadata.json tracked byte offsets.
  orbit::KnowledgeStorageMetadata md;
  assert(store.get_metadata("hollow-knight", md).ok);
  assert(md.entry_count == 3);
  assert(md.offsets.size() == 3);
  assert(md.healthy);

  orbit::KnowledgeEntry single;
  assert(store.read_entry_at_offset("hollow-knight",
                                    md.offsets[1].byte_offset,
                                    md.offsets[1].byte_length,
                                    single,
                                    true).ok);
  assert(single.id == "e2");
  assert(single.title == "Dashmaster");
  assert(single.content_hash == md.offsets[1].content_hash);

  // Out-of-bounds offset/length rejected.
  assert(!store.read_entry_at_offset("hollow-knight", 999999, 10, single, true).ok);
  assert(!store.read_entry_at_offset("hollow-knight", 0, 0, single, true).ok);

  // Verify health check with full hash verification passes.
  auto health = store.health_check(true);
  assert(health.healthy);
  assert(health.registered_games == 1);
  assert(health.healthy_games == 1);
  assert(health.corrupt_games == 0);
  pass("jsonl write, bounded paginated read, and byte-offset lookup");
}

void test_corrupt_truncated_and_size_limits() {
  ScopedTempDir dir("corrupt");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("test-game", "Test Game")).ok);

  // Size limits enforced before write.
  auto oversized = make_entry("test-game", "big", "Big",
                              std::string(orbit::kMaxEntryContentBytes + 1, 'a'));
  assert(store.store_entries("test-game", {oversized}).status ==
         orbit::KnowledgeStoreStatus::SizeLimitExceeded);

  auto bad_utf8 = make_entry("test-game", "u8", "Bad", std::string("hi\xFF"));
  assert(store.store_entries("test-game", {bad_utf8}).status ==
         orbit::KnowledgeStoreStatus::InvalidUtf8);

  auto too_many_tags = make_entry("test-game", "tags", "Tags", "valid content");
  too_many_tags.tags.assign(orbit::kMaxTagCount + 1, "t");
  assert(store.store_entries("test-game", {too_many_tags}).status ==
         orbit::KnowledgeStoreStatus::SizeLimitExceeded);

  // Store one valid record, then attempt invalid update -> existing valid data preserved.
  auto valid = make_entry("test-game", "ok1", "Safe Entry", "Original valid body.");
  assert(store.store_entries("test-game", {valid}).ok);
  const std::string saved_jsonl = read_raw(root + "/games/test-game/entries.jsonl");
  const std::string saved_manifest = read_raw(root + "/games/test-game/manifest.json");

  auto duplicate_batch = std::vector<orbit::KnowledgeEntry>{
      make_entry("test-game", "dup", "One", "First"),
      make_entry("test-game", "dup", "Two", "Second"),
  };
  assert(store.store_entries("test-game", duplicate_batch).status ==
         orbit::KnowledgeStoreStatus::InvalidArgument);
  assert(read_raw(root + "/games/test-game/entries.jsonl") == saved_jsonl);
  assert(read_raw(root + "/games/test-game/manifest.json") == saved_manifest);

  // Corrupt: truncated line without trailing newline.
  const std::string epath = root + "/games/test-game/entries.jsonl";
  write_raw(epath, saved_jsonl + "{\"id\":\"trunc\"");
  auto r_trunc = store.read_entries("test-game");
  assert(!r_trunc.result.ok);
  assert(r_trunc.result.status == orbit::KnowledgeStoreStatus::CorruptData);
  assert(r_trunc.corrupt_count >= 1);

  // Corrupt: tampered content hash (still valid JSON).
  std::string tampered = saved_jsonl;
  const std::size_t pos = tampered.find("Original valid body.");
  assert(pos != std::string::npos);
  tampered[pos] = 'X';
  write_raw(epath, tampered);
  auto r_hash = store.read_entries("test-game");
  assert(!r_hash.result.ok);
  assert(r_hash.result.status == orbit::KnowledgeStoreStatus::CorruptData);
  assert(!store.health_check(true).healthy);

  // Corrupt: oversized JSONL line without newline.
  write_raw(epath, std::string(orbit::kMaxJsonlLineBytes + 32, 'x'));
  auto r_line = store.read_entries("test-game");
  assert(!r_line.result.ok);
  assert(r_line.result.status == orbit::KnowledgeStoreStatus::SizeLimitExceeded);

  // Corrupt: oversized manifest.json rejected safely.
  write_raw(root + "/games/test-game/manifest.json",
            std::string(orbit::kMaxManifestFileBytes + 16, ' '));
  orbit::GameKnowledgeManifest m_out;
  assert(store.get_manifest("test-game", m_out).status ==
         orbit::KnowledgeStoreStatus::SizeLimitExceeded ||
         !store.health_check(false).healthy);
  pass("corrupt, truncated, UTF-8, size limits, and rollback preservation");
}

void test_orphaned_temp_cleanup_and_remove_game() {
  ScopedTempDir dir("cleanup");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("rm-game", "Remove Me")).ok);
  assert(store.store_entries("rm-game", {make_entry("rm-game", "a", "Title", "Body")}).ok);

  // Create fake abandoned temp files.
  write_raw(root + "/registry.json.999.1.tmp", "stale");
  write_raw(root + "/games/rm-game/entries.jsonl.999.2.tmp", "stale");

  auto h = store.health_check(false);
  assert(h.orphaned_temp_files == 2);

  assert(store.cleanup_orphaned_temp_files() == 2);
  assert(store.health_check(true).healthy);
  assert(store.health_check(false).orphaned_temp_files == 0);

  // Live entry remains readable after orphan cleanup.
  assert(store.read_entries("rm-game").entries.size() == 1);

  // Remove game cleanly unregisters and deletes its folder.
  assert(store.remove_game("rm-game").ok);
  assert(!fs::exists(root + "/games/rm-game"));
  std::vector<orbit::KnowledgeRegistryEntry> list;
  assert(store.list_games(list).ok && list.empty());
  assert(store.remove_game("rm-game").status == orbit::KnowledgeStoreStatus::NotFound);
  pass("orphaned temp cleanup and remove_game");
}

void test_symlink_path_escape_rejection() {
  ScopedTempDir dir("symlink");
  const std::string root = dir.path + "/knowledge";
  const std::string secret = dir.path + "/outside_secret.txt";
  write_raw(secret, "SECRET");

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("sym-game", "Sym Game")).ok);

  // Replace entries.jsonl with a symlink -> must fail with PathUnsafe.
  const std::string epath = root + "/games/sym-game/entries.jsonl";
  fs::remove(epath);
  assert(::symlink(secret.c_str(), epath.c_str()) == 0);
  auto rd = store.read_entries("sym-game");
  assert(!rd.result.ok);
  assert(rd.result.status == orbit::KnowledgeStoreStatus::PathUnsafe);

  // Replace game dir with symlink to outside directory -> must fail with PathUnsafe.
  const std::string outside_dir = dir.path + "/outside_dir";
  fs::create_directory(outside_dir);
  const std::string gdir = root + "/games/sym-dir";
  assert(::symlink(outside_dir.c_str(), gdir.c_str()) == 0);
  orbit::GameKnowledgeManifest m;
  assert(store.get_manifest("sym-dir", m).status == orbit::KnowledgeStoreStatus::PathUnsafe);

  // Replace registry.json with symlink -> init() must refuse with PathUnsafe.
  ScopedTempDir dir2("symreg");
  const std::string root2 = dir2.path + "/knowledge";
  fs::create_directories(root2 + "/games");
  assert(::symlink(secret.c_str(), (root2 + "/registry.json").c_str()) == 0);
  orbit::FilesystemKnowledgeStore store2;
  assert(store2.init(root2).status == orbit::KnowledgeStoreStatus::PathUnsafe);
  pass("symlink and path escape rejection");
}

void test_resource_manager_budget_and_reentrant_cleanup() {
  ScopedTempDir dir("rm");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store(MiB(4));
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("rm-test", "Resource Test")).ok);
  assert(store.store_entries("rm-test", {
      make_entry("rm-test", "r1", "Entry 1", "Body 1"),
      make_entry("rm-test", "r2", "Entry 2", "Body 2"),
  }).ok);

  auto usage_before = store.storage_usage();
  assert(usage_before.cached_bytes > 0);
  assert(usage_before.cached_manifests == 1);
  assert(usage_before.cached_offset_tables == 1);
  assert(usage_before.cache_budget_bytes == MiB(4));

  orbit::ResourceManager rm;
  orbit::ModelBudget budget;
  budget.model_label = "test-model";
  budget.weights_bytes = MiB(100);
  budget.knowledge_cache_bytes = MiB(8);
  budget.knowledge_search_buffer_bytes = MiB(1);
  rm.set_model_budget(budget);

  assert(rm.snapshot().budget.total_planned_bytes() == MiB(109));
  const std::string diag = rm.diagnostics_report();
  assert(diag.find("model_budget_knowledge_cache: 8.0 MiB (budgeted)") != std::string::npos);
  assert(diag.find("model_budget_knowledge_search_buffer: 1.0 MiB (budgeted)") != std::string::npos);

  orbit::register_knowledge_cache_cleanup(rm, store);

  // Add a reentrant observer that reads ResourceManager AND store state during cleanup.
  bool reentrant_ok = false;
  rm.register_cleanup_callback("reentrant_check", [&](orbit::PressureLevel lvl, const std::string&) {
    assert(rm.pressure_level() == lvl);
    const auto s = rm.snapshot();
    assert(s.pressure == lvl);
    const auto u = store.storage_usage();
    if (lvl == orbit::PressureLevel::Critical) {
      assert(u.cached_bytes == 0);
      assert(u.cached_manifests == 0);
      assert(u.cached_offset_tables == 0);
    }
    reentrant_ok = true;
    return std::uint64_t{0};
  });

  // Elevated pressure trims offset tables while retaining lightweight manifests.
  orbit::MemorySnapshot mem;
  mem.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1000));  // Elevated
  assert(rm.update_memory_snapshot(mem) == orbit::PressureLevel::Elevated);
  auto usage_elev = store.storage_usage();
  assert(usage_elev.cached_offset_tables == 0);
  assert(usage_elev.cached_manifests == 1);
  assert(usage_elev.cached_bytes < usage_before.cached_bytes);

  // Critical pressure clears ALL knowledge cache allocations without deadlock.
  mem.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(256));  // Critical
  assert(rm.update_memory_snapshot(mem) == orbit::PressureLevel::Critical);
  assert(reentrant_ok);
  auto usage_crit = store.storage_usage();
  assert(usage_crit.cached_bytes == 0);

  // Disk data remains completely intact after cache eviction.
  orbit::GameKnowledgeManifest m;
  assert(store.get_manifest("rm-test", m).ok);
  assert(m.entry_count == 2);
  pass("ResourceManager knowledge budget, pressure eviction, and reentrancy");
}

}  // namespace

int main() {
  test_sha256_vectors();
  test_canonical_game_id_validation();
  test_utf8_validation();
  test_register_duplicate_manifest_roundtrip_and_isolation();
  test_jsonl_write_bounded_read_and_byte_offsets();
  test_corrupt_truncated_and_size_limits();
  test_orphaned_temp_cleanup_and_remove_game();
  test_symlink_path_escape_rejection();
  test_resource_manager_budget_and_reentrant_cleanup();
  std::cout << "All " << g_passed << " knowledge store tests passed.\n";
  return 0;
}
