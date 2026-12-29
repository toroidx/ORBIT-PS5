// Host integration tests for ORBIT Phase 2.6D.4: Native Memory UI.
//
// Covers all 24 required cases against the real OrbitApp,
// FilesystemPersistentMemoryStore, MemoryRetriever, EpisodicConsolidator,
// ConversationManager, ResourceManager, and MemoryUiCursorState:
//   1. Memory page navigation
//   2. General listing
//   3. Game isolation
//   4. Episodic summary listing
//   5. Episodic archive pagination
//   6. Search behavior
//   7. Category filtering
//   8. Pinned presentation
//   9. Pin/unpin
//  10. General editing
//  11. Game editing
//  12. UTF-8 validation
//  13. Explicit deletion confirmation
//  14. Deletion scope validation
//  15. Summary deletion without source-message deletion
//  16. Source-message deletion and dependent-summary invalidation
//  17. Empty states
//  18. Storage-unavailable states
//  19. Corrupt-record handling
//  20. Resource-pressure behavior
//  21. DualSense navigation
//  22. No cross-conversation exposure
//  23. No cross-game exposure
//  24. No regression to /remember, /memories, /forget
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
#include <vector>

#include "core/episodic_consolidator.hpp"
#include "core/knowledge_store.hpp"
#include "core/memory_store_v2.hpp"
#include "core/memory_types.hpp"
#include "core/resource_manager.hpp"
#include "orbit_app.hpp"
#include "orbit_ui_state.hpp"

namespace {

int g_passed = 0;

void pass(const char* name) {
  ++g_passed;
  std::cout << "  [PASS] " << name << "\n";
}

std::string make_temp_dir() {
  char tmpl[] = "/tmp/orbit_mem_ui_XXXXXX";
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

orbit::MemorySnapshot make_mem_snapshot(std::uint64_t direct_free_mib) {
  orbit::MemorySnapshot snap;
  snap.direct_pool_total = orbit::MeasuredBytes::from_measured(12190ull * 1024ull * 1024ull);
  snap.direct_pool_free = orbit::MeasuredBytes::from_measured(direct_free_mib * 1024ull * 1024ull);
  snap.flexible_free = orbit::MeasuredBytes::from_measured(256ull * 1024ull * 1024ull);
  snap.source = "memory-ui-test";
  return snap;
}

orbit::ps5::Ps5HostCallbacks make_callbacks(bool /*serving*/ = false) {
  orbit::ps5::Ps5HostCallbacks cb;
  cb.log = [](const std::string&) {};
  cb.notify = [](const std::string&) {};
  return cb;
}

void register_game(orbit::ps5::OrbitApp& app, const std::string& game_id, const std::string& title) {
  assert(app.knowledge_store() != nullptr);
  orbit::GameKnowledgeManifest manifest;
  manifest.game_id = game_id;
  manifest.display_name = title;
  manifest.schema_version = 1;
  manifest.entry_count = 0;
  assert(app.knowledge_store()->register_game(manifest).ok);
}

bool contains_text(const std::vector<orbit::ps5::MemoryRecordView>& items, const std::string& needle) {
  for (const auto& item : items) {
    if (item.text.find(needle) != std::string::npos) return true;
  }
  return false;
}

bool contains_hit_text(const std::vector<orbit::ps5::MemorySearchHitView>& hits,
                       const std::string& needle) {
  for (const auto& h : hits) {
    if (h.text.find(needle) != std::string::npos) return true;
  }
  return false;
}

void init_app(orbit::ps5::OrbitApp& app, const std::string& root) {
  std::string err;
  const bool ok = app.init(root, 0, make_callbacks(false), err);
  if (!ok) {
    std::cerr << "init failed: " << err << "\n";
  }
  assert(ok);
}

orbit::MemoryRecord make_record(const std::string& id,
                                orbit::MemoryScope scope,
                                const std::string& game_id,
                                const std::string& conv_id,
                                const std::string& category,
                                const std::string& text,
                                bool pinned,
                                float importance,
                                std::int64_t ts_ms) {
  orbit::MemoryRecord e;
  e.id = id;
  e.scope = scope;
  e.game_id = game_id;
  e.conversation_id = conv_id;
  e.category = category;
  e.text = text;
  e.pinned = pinned;
  e.importance = importance;
  e.created_at_ms = ts_ms;
  e.updated_at_ms = ts_ms;
  e.source = orbit::MemorySource::UserExplicit;
  e.provenance = "test-suite";
  return e;
}

orbit::EpisodicMessageRecord make_ep_msg(const std::string& conv_id,
                                         const std::string& game_id,
                                         const std::string& msg_id,
                                         orbit::MessageRole role,
                                         const std::string& content,
                                         std::int64_t ts_ms) {
  orbit::EpisodicMessageRecord m;
  m.conversation_id = conv_id;
  m.game_id = game_id;
  m.message.id = msg_id;
  m.message.role = role;
  m.message.content = content;
  m.message.timestamp_ms = ts_ms;
  m.source = orbit::MemorySource::UserExplicit;
  m.provenance = "test-suite";
  return m;
}

orbit::EpisodicSummary make_summary(const std::string& id,
                                    const std::string& conv_id,
                                    const std::string& game_id,
                                    orbit::EpisodicSummaryCategory cat,
                                    const std::string& text,
                                    const std::vector<std::string>& src_ids,
                                    const std::vector<std::int64_t>& src_ts,
                                    std::uint32_t version,
                                    std::int64_t ts_ms,
                                    const std::string& supersedes_id = {}) {
  orbit::EpisodicSummary s;
  s.id = id;
  s.conversation_id = conv_id;
  s.game_id = game_id;
  s.category = cat;
  s.text = text;
  s.turn_range_start = 1;
  s.turn_range_end = src_ids.empty() ? 1ULL : static_cast<std::uint64_t>(src_ids.size());
  s.message_count = src_ids.empty() ? 1U : static_cast<std::uint32_t>(src_ids.size());
  s.created_at_ms = ts_ms;
  s.updated_at_ms = ts_ms;
  s.importance = 0.7f;
  s.consolidation_version = version;
  s.supersedes_id = supersedes_id;
  s.source_message_ids = src_ids;
  s.source_timestamps_ms = src_ts;
  s.source = orbit::MemorySource::EpisodicConsolidation;
  s.provenance = "test-consolidator";
  return s;
}

}  // namespace

int main() {
  namespace ui = orbit::ps5::ui_state;
  std::cout << "Running ORBIT Phase 2.6D.4 Native Memory UI tests...\n";

  // 1. Memory page navigation
  {
    ui::MemoryUiCursorState st;
    assert(st.section == static_cast<int>(ui::MemorySection::Overview));
    assert(std::string(ui::memory_section_label(st.section)) == "Overview");
    st.set_section(static_cast<int>(ui::MemorySection::Personal));
    assert(st.section == 1 && std::string(ui::memory_section_label(st.section)) == "Personal");
    assert(st.cycle_subtab(1));
    assert(st.personal_tab == static_cast<int>(ui::PersonalSubTab::Game));
    assert(std::string(ui::personal_subtab_label(st.personal_tab)) == "Game");
    st.set_section(static_cast<int>(ui::MemorySection::Episodic));
    assert(st.episodic_tab == static_cast<int>(ui::EpisodicSubTab::Active));
    assert(st.cycle_subtab(1));
    assert(st.episodic_tab == static_cast<int>(ui::EpisodicSubTab::Archive));
    assert(st.cycle_subtab(1));
    assert(st.episodic_tab == static_cast<int>(ui::EpisodicSubTab::Summaries));
    assert(st.cycle_subtab(-1));
    assert(st.episodic_tab == static_cast<int>(ui::EpisodicSubTab::Archive));
    st.set_section(99);
    assert(st.section == static_cast<int>(ui::MemorySection::Diagnostics));
    st.set_section(-5);
    assert(st.section == static_cast<int>(ui::MemorySection::Overview));
    pass("1. Memory page navigation");
  }

  // 2. General listing & pagination
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      std::string err;
      for (int i = 0; i < 12; ++i) {
        assert(app.remember("General preference item " + std::to_string(i), "general", (i == 0), err));
      }
      const auto p0 = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(p0.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(p0.total_count == 12);
      assert(p0.items.size() == 5);
      const auto p1 = app.list_personal_memories_page(orbit::MemoryScope::General, 5, 5);
      assert(p1.items.size() == 5);
      const auto p2 = app.list_personal_memories_page(orbit::MemoryScope::General, 10, 5);
      assert(p2.items.size() == 2);
      const auto ov = app.memory_overview();
      assert(ov.general_count == 12);
      assert(ov.pinned_general_count == 1);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("2. General listing");
  }

  // 3. Game isolation (empty active game never falls back to General)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "elden-ring", "Elden Ring");
      std::string err;
      assert(app.remember("General note stays general", "general", false, err));

      // No active game selected.
      const auto empty_game_page = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 10);
      assert(empty_game_page.status == orbit::ps5::MemoryUiStatus::Empty);
      assert(empty_game_page.items.empty());
      assert(empty_game_page.total_count == 0);
      assert(!contains_text(empty_game_page.items, "General note stays general"));

      assert(app.set_active_game("elden-ring", err));
      assert(app.remember("Use lightning grease on boss", "game", false, err));
      const auto game_page = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 10);
      assert(game_page.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(game_page.total_count == 1);
      assert(contains_text(game_page.items, "lightning grease"));
      assert(!contains_text(game_page.items, "General note stays general"));

      const auto gen_page = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 10);
      assert(gen_page.total_count == 1);
      assert(!contains_text(gen_page.items, "lightning grease"));
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("3. Game isolation");
  }

  // 4. Episodic summary listing (current vs superseded, provenance, version)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      const auto m1 = make_ep_msg(conv, "", "m-1", orbit::MessageRole::User,
                                  "I decided to build a dex bleed setup.", 1700000001000LL);
      const auto m2 = make_ep_msg(conv, "", "m-2", orbit::MessageRole::Assistant,
                                  "Acknowledged, dex bleed setup selected.", 1700000002000LL);
      assert(store->append_episodic_message(m1).ok);
      assert(store->append_episodic_message(m2).ok);

      const auto s1 = make_summary("sum-v1", conv, "", orbit::EpisodicSummaryCategory::Decision,
                                   "Earlier decision v1: dex setup.", {"m-1"}, {1700000001000LL},
                                   1, 1700000003000LL);
      const auto s2 = make_summary("sum-v2", conv, "", orbit::EpisodicSummaryCategory::Decision,
                                   "Updated decision v2: dex bleed setup.", {"m-1", "m-2"},
                                   {1700000001000LL, 1700000002000LL}, 2, 1700000004000LL,
                                   "sum-v1");
      assert(store->upsert_episodic_summary(s1).ok);
      assert(store->upsert_episodic_summary(s2).ok);

      const auto page = app.list_episodic_summaries_page("", 0, 10, true);
      assert(page.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(page.total_count == 2);
      bool saw_v1 = false;
      bool saw_v2 = false;
      for (const auto& sv : page.items) {
        if (sv.id == "sum-v1") {
          saw_v1 = true;
          assert(sv.is_superseded);
          assert(sv.superseded_by_id == "sum-v2");
          assert(sv.consolidation_version == 1);
        } else if (sv.id == "sum-v2") {
          saw_v2 = true;
          assert(!sv.is_superseded);
          assert(sv.supersedes_id == "sum-v1");
          assert(sv.consolidation_version == 2);
          assert(sv.source_message_ids.size() == 2);
          assert(sv.supporting_messages.size() == 2);
          assert(sv.supporting_messages[0].found);
        }
      }
      assert(saw_v1 && saw_v2);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("4. Episodic summary listing");
  }

  // 5. Episodic archive pagination (>100 archived messages, bounded slices)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      for (int i = 0; i < 210; ++i) {
        const auto m = make_ep_msg(conv, "", "arch-" + std::to_string(i),
                                   (i % 2 == 0) ? orbit::MessageRole::User : orbit::MessageRole::Assistant,
                                   "Historical turn payload #" + std::to_string(i),
                                   1700001000000LL + i * 1000LL);
        assert(store->append_episodic_message(m).ok);
      }
      const auto rollover = store->compact_episodic_messages(conv);
      assert(rollover.result.ok);

      const auto segs = app.list_episodic_archive_segments();
      assert(!segs.empty());

      const auto p0 = app.list_episodic_messages_page(true, 0, 7);
      assert(p0.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(p0.total_count > 100);
      assert(p0.items.size() == 7);
      assert(p0.items[0].is_archived);
      assert(!p0.items[0].segment_file.empty());

      const auto p10 = app.list_episodic_messages_page(true, 70, 7);
      assert(p10.items.size() == 7);
      assert(p10.items[0].message_id != p0.items[0].message_id);

      const auto active_only = app.list_episodic_messages_page(false, 0, 20);
      assert(active_only.total_count > 0 && active_only.total_count <= orbit::kDefaultMaxActiveEpisodicMessages);
      assert(!active_only.items[0].is_archived);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("5. Episodic archive pagination");
  }

  // 6. Search behavior (General, Game, Summaries, Messages, no-results, bounded limit)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "returnal", "Returnal");
      std::string err;
      assert(app.set_active_game("returnal", err));
      assert(app.remember("Prefer crisp tactical callouts for obsidian UI", "general", false, err));
      assert(app.remember("Hollowseeker serrated rounds shred Phrike", "game", false, err));

      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      assert(store->append_episodic_message(
          make_ep_msg(conv, "returnal", "sm-1", orbit::MessageRole::User,
                      "Checked biome three grapple shortcut", 1700002001000LL)).ok);
      assert(store->upsert_episodic_summary(
          make_summary("ss-1", conv, "returnal", orbit::EpisodicSummaryCategory::Progress,
                       "Reached biome three Citadel bridge", {"sm-1"}, {1700002001000LL},
                       1, 1700002002000LL)).ok);

      const auto r_gen = app.search_memories("obsidian", orbit::ps5::MemorySearchScopeFilter::General);
      assert(r_gen.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(contains_hit_text(r_gen.hits, "obsidian"));
      assert(!contains_hit_text(r_gen.hits, "Hollowseeker"));

      const auto r_game = app.search_memories("Hollowseeker", orbit::ps5::MemorySearchScopeFilter::Game);
      assert(r_game.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(contains_hit_text(r_game.hits, "Hollowseeker"));

      const auto r_sum = app.search_memories("Citadel", orbit::ps5::MemorySearchScopeFilter::EpisodicSummaries);
      assert(r_sum.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(contains_hit_text(r_sum.hits, "Citadel"));

      const auto r_msg = app.search_memories("grapple", orbit::ps5::MemorySearchScopeFilter::EpisodicMessages, "", true, 4);
      assert(r_msg.status == orbit::ps5::MemoryUiStatus::Loaded);
      assert(contains_hit_text(r_msg.hits, "grapple"));
      assert(r_msg.hits.size() <= 4);

      const auto r_none = app.search_memories("zzznonexistenttoken999");
      assert(r_none.status == orbit::ps5::MemoryUiStatus::SearchNoResults);
      assert(r_none.hits.empty());
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("6. Search behavior");
  }

  // 7. Category filtering (all EpisodicSummaryCategory filters)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      const orbit::EpisodicSummaryCategory cats[] = {
          orbit::EpisodicSummaryCategory::General,
          orbit::EpisodicSummaryCategory::Event,
          orbit::EpisodicSummaryCategory::Decision,
          orbit::EpisodicSummaryCategory::Preference,
          orbit::EpisodicSummaryCategory::Progress,
          orbit::EpisodicSummaryCategory::Entity,
          orbit::EpisodicSummaryCategory::PendingAction,
          orbit::EpisodicSummaryCategory::PlanChange,
          orbit::EpisodicSummaryCategory::Outcome,
      };
      for (int i = 0; i < 9; ++i) {
        assert(store->upsert_episodic_summary(
            make_summary("cat-" + std::to_string(i), conv, "", cats[i],
                         std::string("Summary for ") + ui::summary_category_filter_key(i + 1),
                         {}, {}, 1, 1700003000000LL + i * 1000LL)).ok);
      }
      for (int idx = 1; idx < ui::kMemorySummaryFilterCount; ++idx) {
        const std::string key = ui::summary_category_filter_key(idx);
        const auto res = app.list_episodic_summaries_page(key, 0, 20, false);
        assert(res.status == orbit::ps5::MemoryUiStatus::Loaded);
        assert(res.total_count == 1);
        assert(res.items[0].text.find(key) != std::string::npos);
      }
      const auto all = app.list_episodic_summaries_page("", 0, 20, false);
      assert(all.total_count == 9);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("7. Category filtering");
  }

  // 8. Pinned presentation
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "hades", "Hades");
      std::string err;
      assert(app.remember("Always concise", "general", true, err));
      assert(app.remember("Secondary note", "general", false, err));
      assert(app.set_active_game("hades", err));
      assert(app.remember("Unlock aspect of Chiron", "game", true, err));

      const auto ov = app.memory_overview();
      assert(ov.pinned_general_count == 1);
      assert(ov.pinned_game_count_active == 1);

      const auto gp = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 10);
      assert(gp.items.size() == 2);
      assert(gp.items[0].pinned);
      assert(gp.items[0].text == "Always concise");
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("8. Pinned presentation");
  }

  // 9. Pin/unpin operations (authoritative reload & lifecycle preservation)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      std::string err;
      assert(app.remember("Keep audio cues quiet", "general", false, err));
      const auto p0 = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(p0.items.size() == 1);
      const std::string id = p0.items[0].id;
      const auto created_at = p0.items[0].created_at_ms;
      const std::string orig_hash = p0.items[0].content_hash;
      assert(!p0.items[0].pinned);

      const auto pin_op = app.set_personal_memory_pinned(orbit::MemoryScope::General, "", id, true);
      assert(pin_op.ok);
      const auto p1 = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(p1.items[0].pinned);
      assert(p1.items[0].created_at_ms == created_at);
      assert(p1.items[0].text == "Keep audio cues quiet");
      assert(p1.items[0].content_hash == orig_hash);

      const auto unpin_op = app.set_personal_memory_pinned(orbit::MemoryScope::General, "", id, false);
      assert(unpin_op.ok);
      const auto p2 = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(!p2.items[0].pinned);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("9. Pin/unpin");
  }

  // 10. General editing (preserves id/scope/pin/created_at/provenance, recalculates SHA-256)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      auto rec = make_record("gen-edit-1", orbit::MemoryScope::General, "", "",
                             "general", "Original general text", true, 0.85f, 1700004000000LL);
      assert(store->upsert_record(rec).ok);
      const auto before = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(before.items.size() == 1);
      const std::string old_hash = before.items[0].content_hash;
      const std::string old_prov = before.items[0].provenance;

      const auto op = app.edit_personal_memory(
          orbit::MemoryScope::General, "", "gen-edit-1", "Updated general memory text");
      assert(op.ok);
      const auto after = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(after.items.size() == 1);
      assert(after.items[0].id == "gen-edit-1");
      assert(after.items[0].scope == orbit::MemoryScope::General);
      assert(after.items[0].pinned);
      assert(after.items[0].created_at_ms == 1700004000000LL);
      assert(after.items[0].provenance == old_prov);
      assert(after.items[0].text == "Updated general memory text");
      assert(!after.items[0].content_hash.empty());
      assert(after.items[0].content_hash != old_hash);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("10. General editing");
  }

  // 11. Game editing (preserves canonical game_id, rejects mismatched game_id)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "bloodborne", "Bloodborne");
      register_game(app, "sekiro", "Sekiro");
      std::string err;
      assert(app.set_active_game("bloodborne", err));
      assert(app.remember("Visceral attacks scale with Skill", "game", true, err));
      const auto before = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5);
      const std::string id = before.items[0].id;

      // Reject mismatched game_id.
      const auto bad = app.edit_personal_memory(
          orbit::MemoryScope::Game, "sekiro", id, "Should fail");
      assert(!bad.ok);
      const auto still = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5);
      assert(still.items[0].text == "Visceral attacks scale with Skill");

      // Valid edit preserves canonical game_id.
      const auto ok = app.edit_personal_memory(
          orbit::MemoryScope::Game, "bloodborne", id, "Parry with blunderbuss before visceral");
      assert(ok.ok);
      const auto after = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5);
      assert(after.items[0].game_id == "bloodborne");
      assert(after.items[0].pinned);
      assert(after.items[0].text == "Parry with blunderbuss before visceral");
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("11. Game editing");
  }

  // 12. UTF-8 validation (rejects empty, whitespace, invalid UTF-8 without mutating)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      std::string err;
      assert(app.remember("Keep valid text intact", "general", false, err));
      const auto before = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      const std::string id = before.items[0].id;

      assert(!app.edit_personal_memory(orbit::MemoryScope::General, "", id, "").ok);
      assert(!app.edit_personal_memory(orbit::MemoryScope::General, "", id, "   \t\n  ").ok);
      const std::string bad_utf8("\xFF\xFE\x80", 3);
      assert(!app.edit_personal_memory(orbit::MemoryScope::General, "", id, bad_utf8).ok);
      const std::string truncated_utf8("Valid prefix \xE2\x82", 15);
      assert(!app.edit_personal_memory(orbit::MemoryScope::General, "", id, truncated_utf8).ok);

      // Valid multi-byte UTF-8 succeeds.
      const std::string good_utf8 = "Note: \xE2\x9C\x93 caf\xC3\xA9";
      assert(app.edit_personal_memory(orbit::MemoryScope::General, "", id, good_utf8).ok);
      const auto after = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      assert(after.items[0].text == good_utf8);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("12. UTF-8 validation");
  }

  // 13. Explicit deletion confirmation (rejects confirmed=false and stale ID)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      std::string err;
      assert(app.remember("Do not delete without confirm", "general", false, err));
      const auto page = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5);
      const std::string id = page.items[0].id;

      assert(!app.delete_personal_memory(orbit::MemoryScope::General, "", id, false).ok);
      assert(!app.delete_personal_memory(orbit::MemoryScope::General, "", "stale-id-999", true).ok);
      assert(app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5).total_count == 1);

      assert(app.delete_personal_memory(orbit::MemoryScope::General, "", id, true).ok);
      assert(app.list_personal_memories_page(orbit::MemoryScope::General, 0, 5).total_count == 0);

      // Full conversation deletion is explicitly unsupported (never raw FS delete).
      const auto conv_del = app.delete_conversation_unsupported();
      assert(!conv_del.ok);
      assert(conv_del.error.find("Unavailable") != std::string::npos ||
             conv_del.error.find("unavailable") != std::string::npos);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("13. Explicit deletion confirmation");
  }

  // 14. Deletion scope validation
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "game-a", "Game A");
      register_game(app, "game-b", "Game B");
      std::string err;
      assert(app.set_active_game("game-a", err));
      assert(app.remember("Secret A note", "game", false, err));
      const auto ga = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5);
      const std::string id_a = ga.items[0].id;

      // Reject deleting Game record via General scope.
      assert(!app.delete_personal_memory(orbit::MemoryScope::General, "", id_a, true).ok);
      // Reject deleting Game A record with wrong expected_game_id.
      assert(!app.delete_personal_memory(orbit::MemoryScope::Game, "game-b", id_a, true).ok);
      // Verify still present.
      assert(app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5).total_count == 1);
      // Correct scope + game_id deletes it.
      assert(app.delete_personal_memory(orbit::MemoryScope::Game, "game-a", id_a, true).ok);
      assert(app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 5).total_count == 0);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("14. Deletion scope validation");
  }

  // 15. Summary deletion without source-message deletion
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      assert(store->append_episodic_message(
          make_ep_msg(conv, "", "src-keep-1", orbit::MessageRole::User,
                      "Keep this original message", 1700005001000LL)).ok);
      assert(store->upsert_episodic_summary(
          make_summary("sum-del-1", conv, "", orbit::EpisodicSummaryCategory::Event,
                       "Event summary to remove", {"src-keep-1"}, {1700005001000LL},
                       1, 1700005002000LL)).ok);

      // Reject unconfirmed delete.
      assert(!app.delete_episodic_summary("sum-del-1", false).ok);
      // Confirm delete removes summary only.
      assert(app.delete_episodic_summary("sum-del-1", true).ok);
      assert(app.list_episodic_summaries_page("", 0, 10, false).total_count == 0);
      const auto msgs = app.list_episodic_messages_page(false, 0, 10);
      assert(msgs.total_count == 1);
      assert(msgs.items[0].message_id == "src-keep-1");
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("15. Summary deletion without source-message deletion");
  }

  // 16. Source-message deletion and dependent-summary invalidation
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      assert(store->append_episodic_message(
          make_ep_msg(conv, "", "dep-m1", orbit::MessageRole::User,
                      "I decided to focus on parry timing.", 1700006001000LL)).ok);
      assert(store->append_episodic_message(
          make_ep_msg(conv, "", "dep-m2", orbit::MessageRole::Assistant,
                      "Parry timing noted as your active goal.", 1700006002000LL)).ok);
      assert(store->upsert_episodic_summary(
          make_summary("dep-sum-1", conv, "", orbit::EpisodicSummaryCategory::Decision,
                       "Decided to focus on parry timing", {"dep-m1", "dep-m2"},
                       {1700006001000LL, 1700006002000LL}, 1, 1700006003000LL)).ok);

      assert(!app.delete_episodic_message_and_invalidate(conv, "dep-m1", false).ok);
      const auto op = app.delete_episodic_message_and_invalidate(conv, "dep-m1", true);
      assert(op.ok);

      const auto msgs = app.list_episodic_messages_page(false, 0, 10);
      for (const auto& m : msgs.items) {
        assert(m.message_id != "dep-m1");
      }
      // Dependent summary citing deleted dep-m1 must no longer cite it.
      const auto sums = app.list_episodic_summaries_page("", 0, 10, false);
      for (const auto& sv : sums.items) {
        for (const auto& sid : sv.source_message_ids) {
          assert(sid != "dep-m1");
        }
      }
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("16. Source-message deletion and dependent-summary invalidation");
  }

  // 17. Empty states
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      assert(app.list_personal_memories_page(orbit::MemoryScope::General, 0, 7).status ==
             orbit::ps5::MemoryUiStatus::Empty);
      assert(app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 7).status ==
             orbit::ps5::MemoryUiStatus::Empty);
      assert(app.list_episodic_messages_page(false, 0, 7).status ==
             orbit::ps5::MemoryUiStatus::Empty);
      assert(app.list_episodic_messages_page(true, 0, 7).status ==
             orbit::ps5::MemoryUiStatus::Empty);
      assert(app.list_episodic_summaries_page("", 0, 7, false).status ==
             orbit::ps5::MemoryUiStatus::Empty);
      const auto ov = app.memory_overview();
      assert(ov.general_count == 0 && ov.game_count_active == 0 &&
             ov.active_episodic_count == 0 && ov.episodic_summary_count == 0);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("17. Empty states");
  }

  // 18. Storage-unavailable states (memory-only / unwritable root)
  {
    const std::string root = make_temp_dir();
    {
      const std::string blocked_file = root + "/not_a_dir";
      write_file(blocked_file, "blocker");
      orbit::ps5::OrbitApp app;
      std::string err;
      const bool ok = app.init(blocked_file, 0, make_callbacks(false), err);
      if (ok) {
        const auto diag = app.memory_diagnostics();
        assert(diag.memory_only_mode || !diag.writable);
        assert(ui::format_memory_bytes_or_unavailable(diag.storage_bytes, diag.storage_bytes_measured) ==
                   "Unavailable" ||
               diag.storage_bytes_measured);
        app.shutdown();
      } else {
        assert(!err.empty());
      }

      orbit::ps5::OrbitApp uninit;
      assert(uninit.list_personal_memories_page(orbit::MemoryScope::General, 0, 7).status ==
             orbit::ps5::MemoryUiStatus::StorageUnavailable);
      assert(uninit.memory_diagnostics().conversation_deletion_status == "Unavailable");
      assert(ui::format_memory_bytes_or_unavailable(0, false) == "Unavailable");
    }
    remove_temp_dir(root);
    pass("18. Storage-unavailable states");
  }

  // 19. Corrupt-record handling (surfaced in diagnostics without crash)
  {
    const std::string root = make_temp_dir();
    {
      {
        orbit::ps5::OrbitApp app;
        init_app(app, root);
        std::string err;
        assert(app.remember("Healthy record survives", "general", false, err));
        app.shutdown();
      }
      const std::string gen_path = root + "/memory/general.jsonl";
      std::ofstream ofs(gen_path, std::ios::binary | std::ios::app);
      assert(ofs.is_open());
      ofs << "{corrupt json line without closing brace\n";
      ofs.close();
      {
        orbit::ps5::OrbitApp app;
        init_app(app, root);
        const auto diag = app.memory_diagnostics();
        const auto page = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 10);
        assert(page.status == orbit::ps5::MemoryUiStatus::Loaded ||
               page.status == orbit::ps5::MemoryUiStatus::CorruptRecord ||
               page.status == orbit::ps5::MemoryUiStatus::Empty);
        assert(diag.conversation_deletion_status == "Unavailable");
        assert(diag.corrupt_files_detected > 0 || diag.quarantined_files > 0 ||
               diag.recovered_from_backup || !diag.issues.empty());
        app.shutdown();
      }
    }
    remove_temp_dir(root);
    pass("19. Corrupt-record handling");
  }

  // 20. Resource-pressure behavior (Elevated reduced limits, Critical pressure-limited)
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      std::string err;
      for (int i = 0; i < 8; ++i) {
        assert(app.remember("Tactical alpha marker " + std::to_string(i), "general", false, err));
      }

      // Normal pressure.
      app.update_memory_snapshot(make_mem_snapshot(4096));
      const auto ov_norm = app.memory_overview();
      assert(ov_norm.pressure_level == orbit::PressureLevel::Normal);
      assert(ov_norm.effective_retrieval_limit == orbit::kMemoryMaxResultsNormal);

      // Elevated pressure reduces limit.
      app.update_memory_snapshot(make_mem_snapshot(1200));
      const auto ov_elev = app.memory_overview();
      assert(ov_elev.pressure_level == orbit::PressureLevel::Elevated);
      assert(ov_elev.effective_retrieval_limit <= orbit::kMemoryMaxResultsElevated);
      const auto sr_elev = app.search_memories("alpha", orbit::ps5::MemorySearchScopeFilter::General, "", false, 16);
      assert(sr_elev.hits.size() <= orbit::kMemoryMaxResultsElevated);

      // Critical pressure surfaces honest pressure-limited state.
      app.update_memory_snapshot(make_mem_snapshot(200));
      const auto ov_crit = app.memory_overview();
      assert(ov_crit.pressure_level == orbit::PressureLevel::Critical);
      assert(ov_crit.retrieval_pressure_limited);
      const auto sr_crit = app.search_memories("alpha", orbit::ps5::MemorySearchScopeFilter::General, "", false, 16);
      assert(sr_crit.pressure_limited || sr_crit.status == orbit::ps5::MemoryUiStatus::PressureLimited);
      assert(sr_crit.hits.size() <= orbit::kMemoryMaxResultsElevated);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("20. Resource-pressure behavior");
  }

  // 21. DualSense navigation (rail/list/sub-tab/detail/confirm/Circle unwind + op_in_progress guard)
  {
    ui::MemoryUiCursorState st;
    st.set_section(static_cast<int>(ui::MemorySection::Personal));
    st.in_list = true;
    st.clamp(3, 15);
    st.move_down(3);
    assert(st.cursor == 1);
    st.move_down(3);
    assert(st.cursor == 2);
    st.move_down(3);
    assert(st.cursor == 2);  // clamped
    assert(st.next_page(15));
    assert(st.page_offset == st.page_size);
    assert(st.cursor == 0);
    assert(st.prev_page());
    assert(st.page_offset == 0);

    st.detail_open = true;
    st.begin_confirm(ui::MemoryDeleteTargetKind::GeneralRecord, "rec-1",
                     orbit::MemoryScope::General, "", "", "Sample");
    assert(st.matches_confirm(ui::MemoryDeleteTargetKind::GeneralRecord, "rec-1",
                              orbit::MemoryScope::General, "", ""));
    assert(!st.matches_confirm(ui::MemoryDeleteTargetKind::GeneralRecord, "rec-2",
                               orbit::MemoryScope::General, "", ""));

    // Double-input guard blocks navigation/subtab/pagination during in-flight op.
    st.op_in_progress = true;
    assert(!st.cycle_subtab(1));
    assert(!st.next_page(15));
    st.move_up(3);
    st.op_in_progress = false;

    // Circle unwinds confirm -> detail -> search -> list -> false.
    assert(st.go_back());  // closes confirm
    assert(!st.confirm_delete);
    assert(st.go_back());  // closes detail
    assert(!st.detail_open);
    st.search_active = true;
    st.search_query = "foo";
    assert(st.go_back());  // clears search
    assert(!st.search_active && st.search_query.empty());
    assert(st.go_back());  // exits list to rail
    assert(!st.in_list);
    assert(!st.go_back()); // nothing left to unwind
    pass("21. DualSense navigation");
  }

  // 22. No cross-conversation exposure
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      auto* store = app.memory_store_v2();
      const std::string active_conv = app.active_conversation_id();
      const std::string other_conv = "other-private-conv-999";
      assert(store->append_episodic_message(
          make_ep_msg(other_conv, "", "oc-m1", orbit::MessageRole::User,
                      "Foreign conversation secret phrase", 1700007001000LL)).ok);
      assert(store->upsert_episodic_summary(
          make_summary("oc-s1", other_conv, "", orbit::EpisodicSummaryCategory::Event,
                       "Foreign conversation secret summary", {"oc-m1"}, {1700007001000LL},
                       1, 1700007002000LL)).ok);
      assert(store->append_episodic_message(
          make_ep_msg(active_conv, "", "ac-m1", orbit::MessageRole::User,
                      "Current conversation visible line", 1700007003000LL)).ok);

      const auto msgs = app.list_episodic_messages_page(false, 0, 20);
      assert(msgs.total_count == 1);
      assert(msgs.items[0].message_id == "ac-m1");
      const auto sums = app.list_episodic_summaries_page("", 0, 20, false);
      assert(sums.total_count == 0);
      const auto sr = app.search_memories("Foreign conversation secret");
      assert(sr.hits.empty());
      assert(!app.delete_episodic_summary("oc-s1", true).ok);
      assert(!app.delete_episodic_message_and_invalidate(other_conv, "oc-m1", true).ok);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("22. No cross-conversation exposure");
  }

  // 23. No cross-game exposure
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);
      register_game(app, "armored-core", "Armored Core VI");
      register_game(app, "cyberpunk", "Cyberpunk 2077");
      std::string err;

      assert(app.set_active_game("armored-core", err));
      assert(app.remember("Songbird stun build shreds Balteus", "game", false, err));

      assert(app.set_active_game("cyberpunk", err));
      assert(app.remember("Sandy blade netrunner build", "game", false, err));

      const auto cp_page = app.list_personal_memories_page(orbit::MemoryScope::Game, 0, 20);
      assert(cp_page.total_count == 1);
      assert(contains_text(cp_page.items, "Sandy blade"));
      assert(!contains_text(cp_page.items, "Balteus"));

      const auto sr = app.search_memories("Balteus", orbit::ps5::MemorySearchScopeFilter::AllInContext);
      assert(!contains_hit_text(sr.hits, "Balteus"));

      // Also verify summaries with a different game_id stay hidden.
      auto* store = app.memory_store_v2();
      const std::string conv = app.active_conversation_id();
      assert(store->upsert_episodic_summary(
          make_summary("ac-sum", conv, "armored-core", orbit::EpisodicSummaryCategory::Event,
                       "Armored Core Balteus summary", {}, {}, 1, 1700008001000LL)).ok);
      const auto sums = app.list_episodic_summaries_page("", 0, 20, false);
      for (const auto& sv : sums.items) {
        assert(sv.text.find("Balteus") == std::string::npos);
      }
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("23. No cross-game exposure");
  }

  // 24. No regression to /remember, /memories, /forget
  {
    const std::string root = make_temp_dir();
    {
      orbit::ps5::OrbitApp app;
      init_app(app, root);

      const auto r1 = app.ask_sync("/remember Keep hints short and crisp");
      assert(r1.ok);
      const auto r2 = app.ask_sync("/memories");
      assert(r2.ok);
      assert(r2.assistant_message.content.find("Keep hints short and crisp") != std::string::npos);

      const auto page = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 10);
      assert(page.total_count == 1);
      const std::string id = page.items[0].id;

      const auto r3 = app.ask_sync("/forget " + id);
      assert(r3.ok);
      const auto after = app.list_personal_memories_page(orbit::MemoryScope::General, 0, 10);
      assert(after.total_count == 0);
      app.shutdown();
    }
    remove_temp_dir(root);
    pass("24. No regression to /remember, /memories, /forget");
  }

  std::cout << "All " << g_passed << "/24 memory_ui_tests checks passed!\n";
  return 0;
}
