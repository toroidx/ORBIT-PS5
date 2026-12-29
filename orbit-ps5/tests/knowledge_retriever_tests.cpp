// Host unit, safety, and performance tests for Phase 2.5C BM25 retrieval engine.
//
// SPDX-License-Identifier: GPL-3.0-or-later

#include <unistd.h>

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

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
    std::string tmpl = std::string("/tmp/orbit_kr_") + tag + "_XXXXXX";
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
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

orbit::GameKnowledgeManifest make_manifest(const std::string& id, const std::string& name) {
  orbit::GameKnowledgeManifest m;
  m.game_id = id;
  m.display_name = name;
  m.platform = "PS5";
  m.content_version = "1.0.0";
  m.categories = {orbit::KnowledgeCategory::Boss, orbit::KnowledgeCategory::Item,
                  orbit::KnowledgeCategory::Build, orbit::KnowledgeCategory::Lore,
                  orbit::KnowledgeCategory::Quest};
  m.tags = {"test"};
  m.source = "Host test fixture";
  m.license = "CC0-1.0";
  return m;
}

orbit::KnowledgeEntry make_entry(const std::string& game_id,
                                 const std::string& id,
                                 const std::string& title,
                                 const std::string& content,
                                 orbit::KnowledgeCategory cat = orbit::KnowledgeCategory::General,
                                 orbit::SpoilerLevel spoiler = orbit::SpoilerLevel::None,
                                 std::vector<std::string> tags = {}) {
  orbit::KnowledgeEntry e;
  e.game_id = game_id;
  e.id = id;
  e.title = title;
  e.content = content;
  e.category = cat;
  e.spoiler_level = spoiler;
  e.tags = std::move(tags);
  e.source = "Test Fixture";
  return e;
}

void test_tokenizer_case_punctuation_utf8_and_short_terms() {
  // Case normalization, punctuation, possessive stripping, and short gaming terms.
  auto t1 = orbit::tokenize_knowledge_text("Ranni's Dark-Moon Greatsword Mk-II: +10% HP, MP & XP!");
  assert((t1 == std::vector<std::string>{"ranni", "dark", "moon", "greatsword",
                                         "mk", "ii", "10", "hp", "mp", "xp"}));

  // Weapon codes and single-char/short terms preserved.
  auto t2 = orbit::tokenize_knowledge_text("Use AK-47 with L1/R1 dodge & Q skill on Boss V");
  assert((t2 == std::vector<std::string>{"use", "ak", "47", "l1", "r1", "dodge", "q", "skill", "boss", "v"}));

  // UTF-8 safe (em dash splits cleanly, accented word preserved intact).
  auto t3 = orbit::tokenize_knowledge_text("Caf\xC3\xA9\xE2\x80\x94" "Katanas \xF0\x9F\x97\xA1");
  assert(t3.size() == 3);
  assert(t3[0] == "caf\xC3\xA9");
  assert(t3[1] == "katanas");

  // Determinism across repeated calls.
  assert(orbit::tokenize_knowledge_text("Malenia, Blade of Miquella") ==
         orbit::tokenize_knowledge_text("malenia blade miquella"));

  // Token count bound honored.
  std::string many;
  for (int i = 0; i < 200; ++i) many += "sword ";
  assert(orbit::tokenize_knowledge_text(many, 16, true).size() == 16);

  // Stop-word-only query produces empty tokens.
  assert(orbit::tokenize_knowledge_text("the and of to is it").empty());

  // Phrase normalization.
  assert(orbit::normalize_knowledge_phrase("  Malenia,  Blade  of  Miquella! ") ==
         "malenia blade of miquella");
  pass("tokenizer case, punctuation, UTF-8, short game terms & bounds");
}

void test_bm25_ranking_boosts_filters_and_limits() {
  ScopedTempDir dir("bm25");
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(dir.path + "/knowledge").ok);
  assert(store.register_game(make_manifest("elden-ring", "Elden Ring")).ok);

  const std::vector<orbit::KnowledgeEntry> entries = {
      make_entry("elden-ring", "b1", "Malenia Boss Guide",
                 "Malenia uses Waterfowl Dance. Dodge left into the flurry and use frost pots.",
                 orbit::KnowledgeCategory::Boss, orbit::SpoilerLevel::None, {"malenia", "boss", "frost"}),
      make_entry("elden-ring", "b2", "Frost Build Setup",
                 "Frost status resets with fire damage. Useful against many late bosses including Malenia.",
                 orbit::KnowledgeCategory::Build, orbit::SpoilerLevel::None, {"frost", "build"}),
      make_entry("elden-ring", "b3", "General Combat Tips",
                 "Medium roll grants solid invulnerability frames. Upgrade flasks at Sites of Grace.",
                 orbit::KnowledgeCategory::Mechanic, orbit::SpoilerLevel::None, {"dodge", "combat"}),
      make_entry("elden-ring", "b4", "Secret Ending Lore",
                 "Malenia ending secret lore revelation for the Age of Stars and final boss twist.",
                 orbit::KnowledgeCategory::Lore, orbit::SpoilerLevel::Late, {"ending", "lore"}),
      make_entry("elden-ring", "b5", "Mid Game Quest Note",
                 "Malenia prosthetic questline advances in the Haligtree zone.",
                 orbit::KnowledgeCategory::Quest, orbit::SpoilerLevel::Mid, {"quest", "haligtree"}),
  };
  assert(store.store_entries("elden-ring", entries).ok);

  orbit::Bm25KnowledgeRetriever retriever(store);
  assert(retriever.init_game("elden-ring").ok);
  auto st = retriever.status();
  assert(st.index_loaded && st.index_rebuilt && !st.index_loaded_from_disk);
  assert(st.doc_count == 5);

  // Deterministic exact-title/entity ranking: b1 must rank #1 for "Malenia Boss Guide".
  orbit::KnowledgeSearchOptions opts;
  opts.game_id = "elden-ring";
  opts.max_spoiler_level = orbit::SpoilerLevel::None;
  auto r1 = retriever.search("Malenia Boss Guide", opts);
  assert(r1.result.ok);
  assert(r1.hits.size() >= 2);
  assert(r1.hits[0].entry.id == "b1");
  assert(r1.hits[0].score > r1.hits[1].score);
  assert(r1.hits[0].match_reason.find("title_exact") != std::string::npos);
  // Spoiler filtering must block b4 (Late) and b5 (Mid) when max_spoiler_level=None!
  assert(r1.filtered_by_spoiler == 2);
  for (const auto& h : r1.hits) {
    assert(h.entry.spoiler_level == orbit::SpoilerLevel::None);
  }

  // Raising spoiler allowance explicitly returns Mid/Late entries.
  opts.max_spoiler_level = orbit::SpoilerLevel::Late;
  auto r_all = retriever.search("Malenia", opts);
  assert(r_all.result.ok);
  assert(r_all.filtered_by_spoiler == 0);
  assert(r_all.hits.size() == 4);

  // Category filter.
  opts.categories = {orbit::KnowledgeCategory::Build};
  auto r_cat = retriever.search("frost", opts);
  assert(r_cat.result.ok && r_cat.hits.size() == 1);
  assert(r_cat.hits[0].entry.id == "b2");

  // Tag filter (case-insensitive).
  opts.categories.clear();
  opts.required_tags = {"HALIGTREE"};
  auto r_tag = retriever.search("Malenia", opts);
  assert(r_tag.result.ok && r_tag.hits.size() == 1);
  assert(r_tag.hits[0].entry.id == "b5");

  // Empty & unknown-term queries return zero hits cleanly.
  opts.required_tags.clear();
  assert(retriever.search("", opts).hits.empty());
  assert(retriever.search("the and of", opts).hits.empty());
  assert(retriever.search("nonexistent_zxq_token", opts).hits.empty());

  // Result count & strict context-byte budget limits.
  opts.max_results = 1;
  auto r_one = retriever.search("Malenia", opts);
  assert(r_one.hits.size() == 1);

  opts.max_results = 10;
  opts.max_context_bytes = 85;  // Fits at most 1 entry (~76-85 chars), never exceeds budget!
  auto r_ctx = retriever.search("Malenia", opts);
  assert(r_ctx.result.ok);
  assert(r_ctx.total_context_bytes <= 85);

  // Repeated searches produce identical deterministic order & scores.
  opts.max_context_bytes = 1600;
  auto r_a = retriever.search("frost dodge Malenia", opts);
  auto r_b = retriever.search("frost dodge Malenia", opts);
  assert(r_a.hits.size() == r_b.hits.size());
  for (std::size_t i = 0; i < r_a.hits.size(); ++i) {
    assert(r_a.hits[i].entry.id == r_b.hits[i].entry.id);
    assert(r_a.hits[i].score == r_b.hits[i].score);
  }
  pass("BM25 ranking, boosts, spoiler/category/tag filters, limits & determinism");
}

void test_game_isolation_and_single_active_index() {
  ScopedTempDir dir("iso");
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(dir.path + "/knowledge").ok);
  assert(store.register_game(make_manifest("game-a", "Game A")).ok);
  assert(store.register_game(make_manifest("game-b", "Game B")).ok);
  assert(store.store_entries("game-a", {
      make_entry("game-a", "a1", "Plasma Rifle", "Unique weapon in Game A alpha sector.")
  }).ok);
  assert(store.store_entries("game-b", {
      make_entry("game-b", "b1", "Plasma Rifle", "Unique weapon in Game B beta sector.")
  }).ok);

  orbit::Bm25KnowledgeRetriever retriever(store);
  assert(retriever.init_game("game-a").ok);

  // Searching game-b while game-a is active MUST fail (never leak game-a results).
  orbit::KnowledgeSearchOptions opts;
  opts.game_id = "game-b";
  auto blocked = retriever.search("Plasma Rifle", opts);
  assert(!blocked.result.ok);
  assert(blocked.hits.empty());

  // Switching to game-b unloads game-a and returns only game-b results.
  assert(retriever.init_game("game-b").ok);
  auto ok_b = retriever.search("Plasma Rifle", opts);
  assert(ok_b.result.ok && ok_b.hits.size() == 1);
  assert(ok_b.hits[0].entry.game_id == "game-b");
  assert(ok_b.hits[0].entry.id == "b1");
  pass("strict game_id isolation and single active index residency");
}

void test_persistence_stale_corrupt_and_offset_recovery() {
  ScopedTempDir dir("persist");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("my-game", "My Game")).ok);
  assert(store.store_entries("my-game", {
      make_entry("my-game", "p1", "Valkyrie Blade", "Forged in the frozen citadel.",
                 orbit::KnowledgeCategory::Item, orbit::SpoilerLevel::None, {"blade", "ice"}),
      make_entry("my-game", "p2", "Shield Bash", "Interrupts heavy enemy combos quickly.",
                 orbit::KnowledgeCategory::Mechanic, orbit::SpoilerLevel::None, {"shield"}),
  }).ok);

  const std::string dat_path = root + "/games/my-game/index.dat";
  const std::string meta_path = root + "/games/my-game/index.meta.json";

  // 1) Initial build creates index.dat and index.meta.json.
  {
    orbit::Bm25KnowledgeRetriever r1(store);
    assert(r1.init_game("my-game").ok);
    assert(r1.status().index_rebuilt);
    assert(fs::is_regular_file(dat_path));
    assert(fs::is_regular_file(meta_path));
  }

  // 2) Reopening loads directly from disk without rebuilding.
  {
    orbit::Bm25KnowledgeRetriever r2(store);
    assert(r2.init_game("my-game").ok);
    assert(r2.status().index_loaded_from_disk);
    assert(!r2.status().index_rebuilt);
    assert(r2.status().rebuild_count == 0);
  }

  // 3) Corrupting index.dat triggers safe detection & automatic rebuild.
  {
    std::string dat = read_raw(dat_path);
    assert(dat.size() > 44);
    dat[dat.size() - 1] ^= 0xFF;  // Flip last payload byte -> fails CRC-32 + SHA-256
    write_raw(dat_path, dat);

    orbit::Bm25KnowledgeRetriever r3(store);
    assert(r3.init_game("my-game").ok);
    assert(r3.status().index_rebuilt);
    assert(!r3.status().index_loaded_from_disk);
  }

  // 4) Updating entries.jsonl makes old index stale -> triggers rebuild automatically.
  {
    assert(store.store_entries("my-game", {
        make_entry("my-game", "p1", "Valkyrie Blade", "Updated description with lightning damage."),
        make_entry("my-game", "p2", "Shield Bash", "Interrupts heavy enemy combos quickly."),
        make_entry("my-game", "p3", "Grapple Hook", "Reaches high ledges in chapter two."),
    }).ok);

    orbit::Bm25KnowledgeRetriever r4(store);
    assert(r4.init_game("my-game").ok);
    assert(r4.status().index_rebuilt);
    assert(r4.status().doc_count == 3);
    orbit::KnowledgeSearchOptions opts;
    opts.game_id = "my-game";
    auto res = r4.search("lightning", opts);
    assert(res.result.ok && res.hits.size() == 1 && res.hits[0].entry.id == "p1");
  }

  // 5) Tampered index.meta.json triggers safe recovery.
  {
    write_raw(meta_path, "{corrupt json");
    orbit::Bm25KnowledgeRetriever r5(store);
    assert(r5.init_game("my-game").ok);
    assert(r5.status().index_rebuilt);
  }
  pass("index persistence, warm reload, stale detection & corrupt recovery");
}

void test_resource_manager_pressure_and_budget_fallback() {
  ScopedTempDir dir("rm");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("res-game", "Res Game")).ok);
  assert(store.store_entries("res-game", {
      make_entry("res-game", "r1", "Omega Sword", "Legendary blade dropped by Omega."),
      make_entry("res-game", "r2", "Alpha Shield", "Blocks elemental fire attacks."),
  }).ok);

  // Tiny index budget forces low-memory streaming fallback cleanly without crashing.
  orbit::Bm25KnowledgeRetriever tiny(store, {}, /*index_budget_bytes=*/64, /*search_buf=*/MiB(1));
  assert(tiny.init_game("res-game").ok);
  assert(tiny.status().low_memory_mode);
  assert(!tiny.status().index_loaded);
  orbit::KnowledgeSearchOptions opts;
  opts.game_id = "res-game";
  auto low_res = tiny.search("Omega Sword", opts);
  assert(low_res.result.ok);
  assert(low_res.used_low_memory_scan);
  assert(low_res.hits.size() == 1 && low_res.hits[0].entry.id == "r1");

  // Normal retriever integrated with ResourceManager cleanup callback (unlocked/reentrant).
  orbit::Bm25KnowledgeRetriever retriever(store);
  assert(retriever.init_game("res-game").ok);
  assert(retriever.status().index_loaded);
  assert(retriever.status().index_ram_bytes > 0);
  // Warm up search scratch buffers.
  assert(retriever.search("Omega", opts).result.ok);

  orbit::ResourceManager rm;
  orbit::register_knowledge_retriever_cleanup(rm, retriever);
  bool reentrant_ok = false;
  rm.register_cleanup_callback("reentrant_check", [&](orbit::PressureLevel lvl, const std::string&) {
    assert(rm.pressure_level() == lvl);
    const auto st = retriever.status();
    if (lvl == orbit::PressureLevel::Critical) {
      assert(!st.index_loaded);
      assert(st.index_ram_bytes == 0);
      assert(st.search_buffer_ram_bytes == 0);
    }
    reentrant_ok = true;
    return std::uint64_t{0};
  });

  orbit::MemorySnapshot mem;
  mem.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(1000));  // Elevated
  assert(rm.update_memory_snapshot(mem) == orbit::PressureLevel::Elevated);
  assert(retriever.status().search_buffer_ram_bytes == 0);

  mem.direct_pool_free = orbit::MeasuredBytes::from_measured(MiB(256));   // Critical
  assert(rm.update_memory_snapshot(mem) == orbit::PressureLevel::Critical);
  assert(reentrant_ok);
  assert(!retriever.status().index_loaded);
  // Persistent index files MUST remain intact after pressure eviction.
  assert(fs::is_regular_file(root + "/games/res-game/index.dat"));
  assert(fs::is_regular_file(root + "/games/res-game/index.meta.json"));
  // Search still succeeds via low-memory streaming scan even under Critical suspension.
  auto post_crit = retriever.search("Alpha Shield", opts);
  assert(post_crit.result.ok && post_crit.used_low_memory_scan);
  assert(post_crit.hits.size() == 1 && post_crit.hits[0].entry.id == "r2");
  pass("ResourceManager pressure eviction, reentrancy & low-memory fallback");
}

void test_large_collection_performance() {
  ScopedTempDir dir("perf");
  const std::string root = dir.path + "/knowledge";
  orbit::FilesystemKnowledgeStore store;
  assert(store.init(root).ok);
  assert(store.register_game(make_manifest("big-game", "Big Game")).ok);

  constexpr int kCount = 2500;
  std::vector<orbit::KnowledgeEntry> entries;
  entries.reserve(kCount);
  for (int i = 0; i < kCount; ++i) {
    const std::string id = "entry-" + std::to_string(i);
    if (i == 1777) {
      entries.push_back(make_entry(
          "big-game", id, "Crimson Halberd Location",
          "Found inside the sunken belltower behind the brass lever. Scales with strength.",
          orbit::KnowledgeCategory::Item, orbit::SpoilerLevel::None, {"halberd", "weapon"}));
    } else {
      entries.push_back(make_entry(
          "big-game", id, "Region Guide " + std::to_string(i),
          "Patrol route section " + std::to_string(i % 50) +
              " covers stamina recovery, parry timing, crafting herbs, and lantern oil.",
          static_cast<orbit::KnowledgeCategory>(i % 5),
          static_cast<orbit::SpoilerLevel>(i % 3),
          {"region", "zone_" + std::to_string(i % 20)}));
    }
  }
  assert(store.store_entries("big-game", entries).ok);

  orbit::Bm25KnowledgeRetriever retriever(store);
  assert(retriever.init_game("big-game").ok);
  const auto build_st = retriever.status();
  assert(build_st.index_loaded && build_st.index_rebuilt);
  assert(build_st.index_ram_bytes < MiB(8));

  // Warm disk reload timing.
  orbit::Bm25KnowledgeRetriever warm(store);
  assert(warm.init_game("big-game").ok);
  const auto warm_st = warm.status();
  assert(warm_st.index_loaded_from_disk);

  // Measure 50 repeated searches.
  orbit::KnowledgeSearchOptions opts;
  opts.game_id = "big-game";
  opts.max_results = 5;
  opts.max_context_bytes = 1600;
  const auto q0 = std::chrono::steady_clock::now();
  for (int q = 0; q < 50; ++q) {
    auto r = warm.search("Crimson Halberd belltower", opts);
    assert(r.result.ok);
    assert(!r.hits.empty());
    assert(r.hits[0].entry.id == "entry-1777");
    assert(r.total_context_bytes <= 1600);
  }
  const double total_q_ms =
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - q0).count();
  const double avg_q_ms = total_q_ms / 50.0;

  std::cout << std::fixed << std::setprecision(2)
            << "  [PERF host 2500 docs] build=" << build_st.last_build_ms
            << "ms warm_load=" << warm_st.last_build_ms
            << "ms avg_query=" << avg_q_ms
            << "ms index_dat=" << (build_st.index_disk_bytes / 1024.0)
            << "KiB est_ram=" << (build_st.index_ram_bytes / 1024.0)
            << "KiB terms=" << build_st.term_count << "\n";
  pass("large collection (2500 docs) build, warm load, accuracy & latency");
}

}  // namespace

int main() {
  test_tokenizer_case_punctuation_utf8_and_short_terms();
  test_bm25_ranking_boosts_filters_and_limits();
  test_game_isolation_and_single_active_index();
  test_persistence_stale_corrupt_and_offset_recovery();
  test_resource_manager_pressure_and_budget_fallback();
  test_large_collection_performance();
  std::cout << "All " << g_passed << " knowledge retriever tests passed.\n";
  return 0;
}
