// Host unit, security, transaction, and streaming scale tests for Phase 2.5D
// KnowledgeImporter (portable C++17).
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "core/knowledge_importer.hpp"
#include "core/knowledge_retriever.hpp"
#include "core/knowledge_store.hpp"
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
    std::string tmpl = std::string("/tmp/orbit_ki_") + tag + "_XXXXXX";
    char* created = ::mkdtemp(&tmpl[0]);
    assert(created != nullptr);
    path = created;
  }
  ~ScopedTempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void write_file(const std::string& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  assert(out.is_open());
  out.write(data.data(), static_cast<std::streamsize>(data.size()));
  out.close();
  assert(out.good());
}

bool has_leftover_staging_dirs(const std::string& kroot) {
  const fs::path inbox = fs::path(kroot) / "inbox";
  if (!fs::exists(inbox)) return false;
  for (const auto& entry : fs::directory_iterator(inbox)) {
    const std::string name = entry.path().filename().string();
    if (name.rfind(".staging_", 0) == 0) return true;
  }
  return false;
}

// Failing wrapper store to deterministically test failed-commit & rollback handling.
class FailingCommitStore : public orbit::IKnowledgeStore {
 public:
  explicit FailingCommitStore(orbit::IKnowledgeStore& inner) : inner_(inner) {}

  orbit::KnowledgeResult init(const std::string& root) override { return inner_.init(root); }
  orbit::KnowledgeResult register_game(const orbit::GameKnowledgeManifest& m) override {
    return inner_.register_game(m);
  }
  orbit::KnowledgeResult get_manifest(const std::string& id,
                                      orbit::GameKnowledgeManifest& out) const override {
    return inner_.get_manifest(id, out);
  }
  orbit::KnowledgeResult list_games(std::vector<orbit::KnowledgeRegistryEntry>& out) const override {
    return inner_.list_games(out);
  }
  orbit::KnowledgeResult store_entries(const std::string& id,
                                       const std::vector<orbit::KnowledgeEntry>& entries) override {
    return inner_.store_entries(id, entries);
  }
  orbit::KnowledgeReadResult read_entries(const std::string& id,
                                          const orbit::KnowledgeReadOptions& opts) const override {
    return inner_.read_entries(id, opts);
  }
  orbit::KnowledgeResult read_entry_at_offset(const std::string& id,
                                              std::uint64_t off,
                                              std::uint32_t len,
                                              orbit::KnowledgeEntry& out,
                                              bool verify) const override {
    return inner_.read_entry_at_offset(id, off, len, out, verify);
  }
  orbit::KnowledgeResult get_metadata(const std::string& id,
                                      orbit::KnowledgeStorageMetadata& out) const override {
    return inner_.get_metadata(id, out);
  }
  orbit::KnowledgeResult remove_game(const std::string& id) override { return inner_.remove_game(id); }
  orbit::KnowledgeHealthReport health_check(bool verify) const override {
    return inner_.health_check(verify);
  }
  orbit::KnowledgeStorageUsage storage_usage() const override { return inner_.storage_usage(); }
  std::uint64_t evict_cache(orbit::PressureLevel lvl, const std::string& reason) override {
    return inner_.evict_cache(lvl, reason);
  }
  std::string knowledge_root() const override { return inner_.knowledge_root(); }
  orbit::KnowledgeResult commit_staged_pack(const orbit::GameKnowledgeManifest& manifest,
                                            const std::string& staged_entries_path,
                                            const std::string& expected_entries_sha256,
                                            std::uint64_t expected_entry_count,
                                            const std::vector<orbit::KnowledgeEntryOffset>& offsets,
                                            bool allow_update,
                                            bool* replaced_existing_out) override {
    if (fail_next_commit) {
      fail_next_commit = false;
      return orbit::KnowledgeResult::failure(orbit::KnowledgeStoreStatus::IoError,
                                             "Simulated disk write failure during commit");
    }
    return inner_.commit_staged_pack(manifest, staged_entries_path, expected_entries_sha256,
                                     expected_entry_count, offsets, allow_update,
                                     replaced_existing_out);
  }

  bool fail_next_commit = false;

 private:
  orbit::IKnowledgeStore& inner_;
};

void test_valid_json_pack_validate_and_import() {
  ScopedTempDir tmp("json_ok");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(kroot).ok);
  orbit::Bm25KnowledgeRetriever retriever(store);
  orbit::KnowledgeImporter importer(store, &retriever);

  const std::string pack_path = inbox + "/elden_ring_pack.json";
  const std::string pack_json = R"({
    "schema_version": 1,
    "game_id": "elden-ring",
    "display_name": "Elden Ring",
    "platform": "PS5",
    "content_version": "1.0.0",
    "description": "Compact user boss & item notes",
    "source": "Personal notes",
    "license": "CC0-1.0",
    "categories": ["boss", "item"],
    "tags": ["souls", "ps5"],
    "entries": [
      {
        "id": "boss-margit",
        "title": "Margit the Fell Omen",
        "content": "Watch for delayed overhead hammer slams and roll inward. Spirit ashes draw aggro cleanly.",
        "category": "boss",
        "tags": ["limgrave", "stormveil"],
        "spoiler_level": "none",
        "source": "Boss Notes §1"
      },
      {
        "id": "item-shackle",
        "title": "Margit's Shackle",
        "content": "Sold by Patches in Murkwater Cave. Pins Margit to the ground twice during phase one.",
        "category": "item",
        "tags": ["limgrave", "patches"],
        "spoiler_level": "mid",
        "source": "Item Guide §2"
      }
    ]
  })";
  write_file(pack_path, pack_json);

  const std::string sha = orbit::compute_sha256_hex(pack_json);

  // Validate-only must succeed without creating registry entry or invalidating index.
  orbit::KnowledgeImportRequest vreq;
  vreq.input_path = pack_path;
  vreq.allowed_root_dir = inbox;
  vreq.expected_sha256 = sha;
  bool saw_progress = false;
  vreq.on_progress = [&](const orbit::KnowledgeImportProgress& p) {
    if (p.finished && p.stage == orbit::KnowledgeImportStage::Completed) saw_progress = true;
  };

  auto vres = importer.validate_pack(vreq);
  assert(vres.ok);
  assert(vres.validated_only);
  assert(vres.entries_imported == 2);
  assert(!vres.index_invalidated);
  assert(vres.input_sha256 == sha);
  assert(saw_progress);
  assert(!has_leftover_staging_dirs(kroot));

  orbit::GameKnowledgeManifest check_m;
  assert(!store.get_manifest("elden-ring", check_m).ok);

  // Real import commits and verifies health + searchability.
  auto ires = importer.import_pack(vreq);
  assert(ires.ok);
  assert(!ires.validated_only);
  assert(!ires.updated_existing);
  assert(ires.index_invalidated);
  assert(ires.entries_imported == 2);
  assert(ires.game_id == "elden-ring");
  assert(ires.content_version == "1.0.0");
  assert(ires.description == "Compact user boss & item notes");
  assert(!has_leftover_staging_dirs(kroot));

  auto health = store.health_check(true);
  assert(health.healthy);
  assert(health.healthy_games == 1);

  assert(retriever.init_game("elden-ring").ok);
  orbit::KnowledgeSearchOptions sopts;
  sopts.game_id = "elden-ring";
  sopts.max_spoiler_level = orbit::SpoilerLevel::None;
  auto sres = retriever.search("Margit hammer", sopts);
  assert(sres.result.ok);
  assert(sres.hits.size() == 1);
  assert(sres.hits[0].entry.id == "boss-margit");
  assert(sres.filtered_by_spoiler == 1);  // "Margit's Shackle" (mid spoiler) filtered out

  // Duplicate game registration rejected when allow_update=false.
  auto dup_res = importer.import_pack(vreq);
  assert(!dup_res.ok);
  assert(dup_res.primary_error == orbit::KnowledgeImportErrorCode::DuplicateGame);
  assert(!dup_res.index_invalidated);

  // Bad expected_sha256 rejected.
  vreq.allow_update = true;
  vreq.expected_sha256 = std::string(64, '0');
  auto bad_sha = importer.import_pack(vreq);
  assert(!bad_sha.ok);
  assert(bad_sha.primary_error == orbit::KnowledgeImportErrorCode::HashMismatch);

  pass("valid JSON pack validate-only, import, SHA-256 check, and duplicate game rejection");
}

void test_jsonl_and_markdown_deterministic_chunking() {
  ScopedTempDir tmp("jsonl_md");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(kroot).ok);
  orbit::Bm25KnowledgeRetriever retriever(store);
  orbit::KnowledgeImporter importer(store, &retriever);

  // JSONL pack import.
  const std::string jsonl_path = inbox + "/weapons.jsonl";
  const std::string jsonl =
      "{\"id\":\"wpn-01\",\"title\":\"Moonveil\",\"content\":\"Scales with Intelligence and Dexterity.\",\"category\":\"build\",\"tags\":[\"katana\"],\"spoiler_level\":0}\n"
      "\n"
      "{\"id\":\"wpn-02\",\"title\":\"Uchigatana\",\"content\":\"Reliable bleed katana available from early game.\",\"category\":\"item\",\"tags\":[\"katana\",\"bleed\"],\"spoiler_level\":\"none\"}\n";
  write_file(jsonl_path, jsonl);

  orbit::KnowledgeImportRequest jreq;
  jreq.input_path = "weapons.jsonl";  // relative to allowed_root_dir
  jreq.allowed_root_dir = inbox;
  jreq.game_id = "dark-souls-notes";
  jreq.display_name = "Dark Souls Notes";
  jreq.content_version = "0.2.0";
  auto jres = importer.import_pack(jreq);
  assert(jres.ok);
  assert(jres.entries_imported == 2);
  assert(!has_leftover_staging_dirs(kroot));

  // Markdown import with nested headings, code fence with '# comment', and multi-byte UTF-8.
  const std::string md_path = inbox + "/field_guide.md";
  const std::string md =
      "# Exploration Guide\n\n"
      "Intro paragraph about Caf\xC3\xA9 routes and shrines.\n\n"
      "## Combat Tips\n\n"
      "```sh\n"
      "# this comment must not become a heading\n"
      "echo stamina\n"
      "```\n\n"
      "Manage stamina carefully during boss combos. Dodging late avoids sweeping attacks. "
      "Use light attacks after punishable recovery windows. Keep healing flasks topped up. "
      "Watch elemental resistance values when swapping armor sets for frost zones \xE2\x9C\x93.\n\n"
      "### Parrying\n\n"
      "Parry right as the weapon swings downward toward your character.\n";
  write_file(md_path, md);

  orbit::KnowledgeImportRequest mreq;
  mreq.input_path = md_path;
  mreq.allowed_root_dir = inbox;
  mreq.game_id = "guide-md";
  mreq.display_name = "Guide MD";
  mreq.content_version = "1.0.0";
  mreq.max_chunk_bytes = 140;
  mreq.default_category = orbit::KnowledgeCategory::Mechanic;
  mreq.default_tags = {"guide"};
  auto mres = importer.import_pack(mreq);
  assert(mres.ok);
  assert(mres.chunks_created >= 4);
  assert(mres.entries_imported == mres.chunks_created);

  auto read_md = store.read_entries("guide-md", {64, 0, true});
  assert(read_md.result.ok);
  assert(read_md.entries.size() == mres.entries_imported);
  bool saw_fence_comment = false;
  bool saw_nested_heading = false;
  bool saw_utf8_word = false;
  std::vector<std::string> first_ids;
  for (const auto& e : read_md.entries) {
    assert(orbit::is_valid_utf8(e.content, true));
    assert(e.source.find("field_guide.md") != std::string::npos);
    if (e.content.find("must not become a heading") != std::string::npos) saw_fence_comment = true;
    if (e.title == "Exploration Guide > Combat Tips > Parrying") saw_nested_heading = true;
    if (e.content.find("Caf\xC3\xA9") != std::string::npos) saw_utf8_word = true;
    first_ids.push_back(e.id);
  }
  assert(saw_fence_comment);
  assert(saw_nested_heading);
  assert(saw_utf8_word);

  // Re-import with allow_update=true must produce identical deterministic entry IDs.
  mreq.allow_update = true;
  auto mres2 = importer.import_pack(mreq);
  assert(mres2.ok);
  assert(mres2.updated_existing);
  auto read_md2 = store.read_entries("guide-md", {64, 0, true});
  assert(read_md2.result.ok);
  assert(read_md2.entries.size() == first_ids.size());
  for (std::size_t i = 0; i < first_ids.size(); ++i) {
    assert(read_md2.entries[i].id == first_ids[i]);
  }

  // Plain-text import with UTF-8 multi-byte character stress splitting.
  const std::string txt_path = inbox + "/notes.txt";
  std::string utf8_txt;
  for (int i = 0; i < 40; ++i) utf8_txt += "\xC3\xA9\xE2\x82\xAC";  // 5-byte repeating UTF-8 pairs
  write_file(txt_path, utf8_txt);
  orbit::KnowledgeImportRequest treq;
  treq.input_path = txt_path;
  treq.allowed_root_dir = inbox;
  treq.game_id = "utf8-txt";
  treq.display_name = "UTF-8 Notes";
  treq.max_chunk_bytes = 64;
  auto tres = importer.import_pack(treq);
  assert(tres.ok);
  assert(tres.chunks_created >= 3);
  auto read_txt = store.read_entries("utf8-txt", {64, 0, true});
  assert(read_txt.result.ok);
  std::string reassembled;
  for (const auto& e : read_txt.entries) {
    assert(orbit::is_valid_utf8(e.content, true));
    reassembled += e.content;
  }
  assert(reassembled == utf8_txt);  // Zero bytes silently dropped!

  pass("JSONL, Markdown heading/fence chunking, deterministic IDs, and UTF-8 safe plain text");
}

void test_validation_rejections_and_security() {
  ScopedTempDir tmp("validate");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(kroot).ok);
  orbit::KnowledgeImportLimits tight;
  tight.max_pack_file_bytes = 4096;
  tight.max_json_pack_bytes = 4096;
  tight.max_entry_content_bytes = 128;
  tight.max_jsonl_line_bytes = 512;
  orbit::KnowledgeImporter importer(store, nullptr, nullptr, tight);

  // Invalid game_id.
  const std::string bad_gid = inbox + "/bad_gid.json";
  write_file(bad_gid, R"({"game_id":"../Escape!","display_name":"X","content_version":"1.0","entries":[{"id":"e1","title":"T","content":"C"}]})");
  orbit::KnowledgeImportRequest req;
  req.input_path = bad_gid;
  req.allowed_root_dir = inbox;
  auto r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::InvalidGameId);

  // Duplicate entry IDs.
  const std::string dup_id = inbox + "/dup_id.json";
  write_file(dup_id, R"({"game_id":"dup-game","display_name":"X","content_version":"1.0","entries":[{"id":"e1","title":"A","content":"One"},{"id":"e1","title":"B","content":"Two"}]})");
  req.input_path = dup_id;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::DuplicateEntryId);

  // Malformed JSON and truncated input.
  const std::string bad_json = inbox + "/bad.json";
  write_file(bad_json, R"({"game_id":"g1","entries":[{)");
  req.input_path = bad_json;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::MalformedJson);

  // Truncated JSONL line.
  const std::string trunc_jsonl = inbox + "/trunc.jsonl";
  write_file(trunc_jsonl, "{\"id\":\"e1\",\"title\":\"Ok\",\"content\":\"Fine\"}\n{\"id\":\"e2\",\"title\":\"Cut");
  req.input_path = trunc_jsonl;
  req.game_id = "trunc-game";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::MalformedJson);

  // Invalid UTF-8 bytes.
  const std::string bad_utf8 = inbox + "/bad_utf8.txt";
  write_file(bad_utf8, std::string("Hello ") + "\xFF\xFE" + " World");
  req.input_path = bad_utf8;
  req.game_id = "utf8-bad";
  req.max_chunk_bytes = 128;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::InvalidUtf8);

  // Invalid category.
  const std::string bad_cat = inbox + "/bad_cat.jsonl";
  write_file(bad_cat, R"({"id":"e1","title":"T","content":"C","category":"super_secret"})");
  req.input_path = bad_cat;
  req.game_id = "cat-bad";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::InvalidCategory);

  // Invalid spoiler level.
  const std::string bad_sp = inbox + "/bad_sp.jsonl";
  write_file(bad_sp, R"({"id":"e1","title":"T","content":"C","spoiler_level":9})");
  req.input_path = bad_sp;
  req.game_id = "sp-bad";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::InvalidSpoilerLevel);

  // Oversized entry.
  const std::string big_entry = inbox + "/big_entry.jsonl";
  write_file(big_entry, "{\"id\":\"e1\",\"title\":\"T\",\"content\":\"" + std::string(200, 'A') + "\"}");
  req.input_path = big_entry;
  req.game_id = "entry-big";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::EntryTooLarge);

  // Oversized pack.
  const std::string big_pack = inbox + "/big_pack.txt";
  write_file(big_pack, std::string(5000, 'B'));
  req.input_path = big_pack;
  req.game_id = "pack-big";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::FileTooLarge);

  // Path traversal and escape outside allowed_root_dir.
  req.input_path = inbox + "/../outside.txt";
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::PathUnsafe);

  const std::string outside = tmp.path + "/outside.txt";
  write_file(outside, "Outside secret file");
  req.input_path = outside;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::PathUnsafe);

  // Symlink rejection.
  const std::string link_path = inbox + "/evil_link.txt";
  assert(::symlink(outside.c_str(), link_path.c_str()) == 0);
  req.input_path = link_path;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::PathUnsafe);

  // Unsupported format rejection.
  const std::string exe_path = inbox + "/payload.elf";
  write_file(exe_path, "not a knowledge pack");
  req.input_path = exe_path;
  r = importer.import_pack(req);
  assert(!r.ok && r.primary_error == orbit::KnowledgeImportErrorCode::UnsupportedFormat);

  assert(!has_leftover_staging_dirs(kroot));
  pass("strict validation rejections, traversal/escape defense, and symlink rejection");
}

void test_preservation_rollback_and_index_invalidation() {
  ScopedTempDir tmp("rollback");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore real_store;
  assert(real_store.init(kroot).ok);
  FailingCommitStore store(real_store);
  orbit::Bm25KnowledgeRetriever retriever(store);
  orbit::KnowledgeImporter importer(store, &retriever);

  // Initial valid v1 import.
  const std::string v1_path = inbox + "/v1.json";
  write_file(v1_path, R"({
    "schema_version": 1,
    "game_id": "hollow-knight",
    "display_name": "Hollow Knight",
    "content_version": "1.0.0",
    "entries": [
      {"id":"boss-hornet","title":"Hornet Protector","content":"Greenpath sentinel. Dash through lunge attacks.","category":"boss","tags":["greenpath"],"spoiler_level":"none"}
    ]
  })");
  orbit::KnowledgeImportRequest req;
  req.input_path = v1_path;
  req.allowed_root_dir = inbox;
  assert(importer.import_pack(req).ok);

  // Build active index for v1.
  assert(retriever.init_game("hollow-knight").ok);
  assert(retriever.status().index_loaded);
  assert(!retriever.status().index_stale);

  // Failed v2 validation must NOT disturb v1 or mark index stale.
  const std::string bad_v2 = inbox + "/bad_v2.json";
  write_file(bad_v2, R"({
    "schema_version": 1,
    "game_id": "hollow-knight",
    "display_name": "Hollow Knight",
    "content_version": "2.0.0",
    "entries": [
      {"id":"boss-hornet","title":"Corrupt","content":"bad","category":"invalid_cat"}
    ]
  })");
  req.input_path = bad_v2;
  req.allow_update = true;
  auto bad_res = importer.import_pack(req);
  assert(!bad_res.ok);
  assert(!bad_res.index_invalidated);
  assert(retriever.status().index_loaded);
  assert(!retriever.status().index_stale);

  // Simulated commit I/O failure must preserve v1 AND keep active index intact.
  const std::string v2_path = inbox + "/v2.json";
  write_file(v2_path, R"({
    "schema_version": 1,
    "game_id": "hollow-knight",
    "display_name": "Hollow Knight",
    "content_version": "2.0.0",
    "entries": [
      {"id":"boss-mantis","title":"Mantis Lords","content":"Fungal Wastes trio duel. Respect the rhythm.","category":"boss","tags":["fungal"],"spoiler_level":"none"}
    ]
  })");
  store.fail_next_commit = true;
  req.input_path = v2_path;
  auto fail_commit = importer.import_pack(req);
  assert(!fail_commit.ok);
  assert(fail_commit.primary_error == orbit::KnowledgeImportErrorCode::StorageError);
  assert(!fail_commit.index_invalidated);
  assert(retriever.status().index_loaded);
  assert(!retriever.status().index_stale);

  orbit::GameKnowledgeManifest m1;
  assert(real_store.get_manifest("hollow-knight", m1).ok);
  assert(m1.content_version == "1.0.0");

  // Successful v2 update commits, marks index stale, and rebuild serves v2.
  auto ok_v2 = importer.import_pack(req);
  assert(ok_v2.ok);
  assert(ok_v2.updated_existing);
  assert(ok_v2.index_invalidated);
  assert(retriever.status().index_stale);
  assert(!retriever.status().index_loaded);

  assert(retriever.build_or_load_index("hollow-knight").ok);
  assert(!retriever.status().index_stale);
  assert(retriever.status().index_loaded);
  orbit::KnowledgeSearchOptions sopts;
  sopts.game_id = "hollow-knight";
  auto sres = retriever.search("Mantis rhythm", sopts);
  assert(sres.result.ok && sres.hits.size() == 1);
  assert(sres.hits[0].entry.id == "boss-mantis");

  assert(!has_leftover_staging_dirs(kroot));
  pass("existing knowledge preservation, failed commit rollback, and selective index invalidation");
}

void test_cancellation_and_resource_pressure() {
  ScopedTempDir tmp("pressure");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(kroot).ok);
  orbit::ResourceManager rm;
  orbit::KnowledgeImporter importer(store, nullptr, &rm);

  const std::string pack_path = inbox + "/cancel.jsonl";
  std::string body;
  for (int i = 0; i < 120; ++i) {
    body += "{\"id\":\"e" + std::to_string(i) + "\",\"title\":\"Tip " + std::to_string(i) +
            "\",\"content\":\"Stamina management advice number " + std::to_string(i) + ".\"}\n";
  }
  write_file(pack_path, body);

  // Cooperative pre-cancelled flag.
  auto cancel = std::make_shared<std::atomic<bool>>(true);
  orbit::KnowledgeImportRequest req;
  req.input_path = pack_path;
  req.allowed_root_dir = inbox;
  req.game_id = "cancel-game";
  req.cancel_flag = cancel;
  auto cres = importer.import_pack(req);
  assert(!cres.ok && cres.cancelled);
  assert(cres.primary_error == orbit::KnowledgeImportErrorCode::Cancelled);
  assert(!has_leftover_staging_dirs(kroot));

  // Mid-import cancellation via progress callback.
  auto mid_cancel = std::make_shared<std::atomic<bool>>(false);
  req.cancel_flag = mid_cancel;
  req.on_progress = [&](const orbit::KnowledgeImportProgress& p) {
    if (p.entries_processed >= 1) mid_cancel->store(true, std::memory_order_release);
  };
  cres = importer.import_pack(req);
  assert(!cres.ok && cres.cancelled);
  assert(!has_leftover_staging_dirs(kroot));

  // Critical memory pressure aborts cleanly.
  orbit::MemorySnapshot crit;
  crit.direct_pool_total = orbit::MeasuredBytes::from_measured(MiB(12480));
  crit.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(256));  // < 512 MiB Critical
  crit.flexible_total = orbit::MeasuredBytes::from_measured(MiB(256));
  crit.flexible_free = orbit::MeasuredBytes::from_measured(MiB(12));
  assert(rm.update_memory_snapshot(crit) == orbit::PressureLevel::Critical);

  req.cancel_flag.reset();
  req.on_progress = nullptr;
  auto pres = importer.import_pack(req);
  assert(!pres.ok && pres.aborted_memory_pressure);
  assert(pres.primary_error == orbit::KnowledgeImportErrorCode::MemoryPressure);
  assert(!has_leftover_staging_dirs(kroot));

  // Elevated pressure defers large monolithic JSON (> 512 KiB) while allowing streaming JSONL.
  orbit::MemorySnapshot elev;
  elev.direct_pool_total = orbit::MeasuredBytes::from_measured(MiB(12480));
  elev.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1024));  // Elevated
  elev.flexible_total = orbit::MeasuredBytes::from_measured(MiB(256));
  elev.flexible_free = orbit::MeasuredBytes::from_measured(MiB(40));
  assert(rm.update_memory_snapshot(elev) == orbit::PressureLevel::Elevated);

  const std::string big_json = inbox + "/big_mono.json";
  write_file(big_json, std::string("{\"game_id\":\"g\",\"display_name\":\"G\",\"content_version\":\"1\",\"entries\":[") +
                           "{\"id\":\"a\",\"title\":\"t\",\"content\":\"" + std::string(600000, 'x') + "\"}]}");
  req.input_path = big_json;
  auto eres = importer.import_pack(req);
  assert(!eres.ok && eres.aborted_memory_pressure);
  assert(eres.primary_error == orbit::KnowledgeImportErrorCode::MemoryPressure);

  req.input_path = pack_path;
  auto sres = importer.import_pack(req);
  assert(sres.ok);  // Streaming JSONL still succeeds under Elevated pressure!
  assert(!has_leftover_staging_dirs(kroot));

  pass("cooperative cancellation, temp cleanup, and ResourceManager pressure handling");
}

void test_large_streaming_import_and_repeated_updates() {
  ScopedTempDir tmp("stream");
  const std::string kroot = tmp.path + "/knowledge";
  const std::string inbox = kroot + "/inbox";
  fs::create_directories(inbox);

  orbit::FilesystemKnowledgeStore store;
  assert(store.init(kroot).ok);
  orbit::Bm25KnowledgeRetriever retriever(store);
  orbit::KnowledgeImporter importer(store, &retriever);

  const std::string path = inbox + "/large_2000.jsonl";
  std::ostringstream oss;
  for (int i = 0; i < 2000; ++i) {
    oss << "{\"id\":\"entry-" << i << "\",\"title\":\"Encounter " << i
        << "\",\"content\":\"Tactical guidance for encounter " << i
        << " with dodge timing, parry window, and stamina recovery notes.\""
        << ",\"category\":\"boss\",\"tags\":[\"tactics\"],\"spoiler_level\":0}\n";
  }
  write_file(path, oss.str());

  orbit::KnowledgeImportRequest req;
  req.input_path = path;
  req.allowed_root_dir = inbox;
  req.game_id = "large-game";
  req.display_name = "Large Game";
  req.content_version = "1.0.0";
  auto res1 = importer.import_pack(req);
  assert(res1.ok);
  assert(res1.entries_imported == 2000);
  assert(!res1.updated_existing);

  req.allow_update = true;
  req.content_version = "1.0.1";
  auto res2 = importer.import_pack(req);
  assert(res2.ok);
  assert(res2.updated_existing);
  assert(res2.entries_imported == 2000);
  assert(res2.input_sha256 == res1.input_sha256);

  orbit::GameKnowledgeManifest lm;
  assert(store.get_manifest("large-game", lm).ok);
  assert(lm.content_version == "1.0.1");
  assert(lm.entries_sha256 == res2.entries_sha256);

  auto health = store.health_check(true);
  assert(health.healthy);
  assert(health.healthy_games == 1);
  assert(!has_leftover_staging_dirs(kroot));

  assert(retriever.init_game("large-game").ok);
  orbit::KnowledgeSearchOptions sopts;
  sopts.game_id = "large-game";
  auto sres = retriever.search("encounter 1742 parry", sopts);
  assert(sres.result.ok && !sres.hits.empty());
  assert(sres.hits[0].entry.id == "entry-1742");

  pass("large 2000-entry streaming JSONL import, repeated update, health check & retrieval");
}

}  // namespace

int main() {
  test_valid_json_pack_validate_and_import();
  test_jsonl_and_markdown_deterministic_chunking();
  test_validation_rejections_and_security();
  test_preservation_rollback_and_index_invalidation();
  test_cancellation_and_resource_pressure();
  test_large_streaming_import_and_repeated_updates();
  std::cout << "All " << g_passed << " knowledge importer tests passed.\n";
  return 0;
}
