# ORBIT — Phase 2.6D.4: Native Memory UI Report

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Identity (unchanged):** `ORBIT_VERSION 0.2.3` · `contentVersion 01.002.003` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target Console:** PS5 Digital Edition · Firmware `14.42`  
**Status:** Host-tested (`18/18` test suites · `180/180` checks · `0` warnings under `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`) · **PS5 cross-build & FW 14.42 hardware validation pending**

---

## 1. Architecture Audit Summary

Prior to Phase 2.6D.4, persistent memory management already existed in the portable C++17 core:
- **Storage (`MemoryStoreV2`):** `FilesystemPersistentMemoryStore` managing `general.jsonl`, `games/<game_id>.jsonl`, `episodic/active_<conv_id>.jsonl`, immutable `episodic/archive_<conv_id>_<NNNNNN>.jsonl`, and `episodic/summaries.jsonl` under `<data_root>/memory/`.
- **Retrieval (`MemoryRetriever`):** BM25-lite + importance/recency/pin scoring with strict General/Game/Episodic isolation and `ResourceManager` pressure caps (`Normal`: 6, `Elevated`: 3, `Critical`: paused/limited).
- **Consolidation (`EpisodicConsolidator`):** Offline deterministic extraction of structured episodic summaries with provenance (`source_message_ids`, `source_timestamps_ms`), versioned `supersedes_id` links, and source-message deletion invalidation.
- **UI Gap:** The native `Memory` dock page (`kMemoryPage = 4`) exposed only a flat list of `OrbitUiSnapshot::memories` with legacy `memory_cursor_` / `memory_confirm_` state.

Key architectural constraints preserved:
- No storage redesign, no duplicate memory state manager, no direct JSONL reads/writes from `Dashboard` or `main.cpp`.
- No LLM summarization, embeddings, SQLite, voice/audio, LAN client, background consolidation worker, or inference pipeline changes.
- All edits recompute SHA-256 `content_hash` inside `FilesystemPersistentMemoryStore::put_record_locked()`.
- Full conversation deletion does **not** exist on `IPersistentMemoryStore`, so the UI surfaces it honestly as `"Unavailable"` rather than performing unsafe raw filesystem deletes.
- Target A (`PPSA99575`) and all **75** PS5LM `.patch` files remain untouched; zero `.gguf` files added.

---

## 2. Native Memory Page Design (4 Sections)

All UI models and DualSense navigation live in pure, EGL-free headers (`orbit_ui_state.hpp`, `orbit_app.hpp`) consumed by `Dashboard` (`dashboard.{hpp,cpp}`) and dispatched strictly through `OrbitApp` in `main.cpp`:

1. **Overview:** Active conversation/game context, counts for General, active Game, pinned General/Game, active/archived episodic messages, archive segments, episodic summaries, measured storage bytes (or `"Unavailable"`), last consolidation timestamp, `ResourceManager` pressure level, retrieval availability/limit, and on-demand **Consolidate** / **Refresh** actions.
2. **Personal (`General` | `Game`):** Strictly isolated paginated lists (`kDefaultMemoryPageSize = 7`). When no active game is selected, `Game` shows an honest empty state and **never** falls back to `General`. Supports pin/unpin, UTF-8-validated editing (preserving ID, scope, canonical `game_id`, pin state, `created_at_ms`, and provenance), and confirmed scope-checked deletion.
3. **Episodic (`Active` | `Archive` | `Summaries`):**
   - `Active` & `Archive`: Bounded range-sliced pagination via `list_episodic_messages_range()` (oldest archive segments first, never loading the full archive into RAM), segment metadata viewer, and confirmed source-message deletion with dependent-summary invalidation via `EpisodicConsolidator`.
   - `Summaries`: Paginated list with category filter (`All` + all 9 `EpisodicSummaryCategory` values), `current` vs `superseded` (`superseded_by_id` / `supersedes_id`) display, consolidation version, source message IDs/timestamps, bounded supporting-message excerpts, and confirmed summary-only deletion (preserving source messages).
4. **Diagnostics:** Storage root, schema version, healthy/writable/memory-only flags, recovery/migration verification status, corrupt/quarantined/orphaned temp counts, measured bytes (or `"Unavailable"`), pressure level, cache/search budgets, retriever cache suspension state, explicit `"Conversation deletion: Unavailable"` status, and store issue list.

### Search Behavior
`OrbitApp::search_memories()` reuses `MemoryRetriever::search()` with scope filters (`AllInContext`, `General`, `Game`, `EpisodicSummaries`, `EpisodicMessages`), enforces `ResourceManager` pressure caps (`Elevated` reduced, `Critical` paused as `PressureLimited`), and applies defensive isolation checks. For non-empty UI search queries, all normalized query tokens must match the hit's text or category (AND-token filter in `OrbitApp::search_memories()`) so unrelated recency-scored context candidates do not masquerade as UI search matches; `MemoryRetriever` itself remains unchanged for prompt context injection.

---

## 3. DualSense Navigation Map

- **Global dock navigation:** `L1` / `R1` switch the 8 top-level dock pages (`Home`, `Chat`, `Library`, `Models`, `Memory`, `Settings`, `Console`, `API`).
- **Memory left rail:** `Up` / `Down` select `Overview`, `Personal`, `Episodic`, `Diagnostics`; `Cross` / `Right` enter the active section pane.
- **Inner sub-tabs:** `L2` / `R2` (`Action::jump_prev` / `Action::jump_next`) switch `General` / `Game` on `Personal` and `Active` / `Archive` / `Summaries` on `Episodic` (matching `Console` and `Models` conventions).
- **Pagination, filters, actions & modals:** D-pad navigates rows and pages; `Circle` unwinds `confirm_delete` → `detail_open` → `search_active` → `in_list` → rail; `op_in_progress` guards against double input during in-flight operations.
- **Stale-selection safety:** `MemoryUiCursorState::begin_confirm()` binds exact target kind, ID, scope, `game_id`, and `conversation_id`, verified before dispatching any deletion.

---

## 4. Files Changed

- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp` — Added `MemorySection`, `PersonalSubTab`, `EpisodicSubTab`, `MemoryDeleteTargetKind`, formatting helpers, and pure host-testable `MemoryUiCursorState`.
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` / `orbit_app.cpp` — Added copyable Memory UI view models, `OrbitUiSnapshot` summary fields, `#include <unordered_map>`, all `OrbitApp` Memory UI query/mutation methods, AND-token UI search matching, and `op_in_progress` guards.
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.hpp` / `dashboard.cpp` — Replaced legacy flat Memory view with the 4-section Memory page; added `orbit_mem_*` requests (with trailing `Request::extra` preserving positional aggregate initializers) and `PromptTarget::memory_edit` / `memory_search`; removed unused `memory_cursor_` and `memory_confirm_` fields and the stale `memory_confirm_ = -1;` line in `go_to()`.
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp` — Wired `orbit_remember` game scope (`req.repo == 1`) and all 9 `orbit_mem_*` request handlers strictly through `OrbitApp`.
- `orbit-ps5/tests/memory_ui_tests.cpp` — Added dedicated 24-case host integration suite.
- `scripts/test-orbit-app-host.sh` — Wired `memory_ui_tests` with strict `-Werror`.
- `docs/PHASE_2_6D_4_NATIVE_MEMORY_UI_REPORT.md`, `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`, `source/ps5lm/PS5LM-main/CHANGELOG.md` — Updated documentation and changelog.

---

## 5. Verification Matrix (24/24 `memory_ui_tests`)

| # | Test Case | Status |
| - | :--- | :---: |
| 1 | Memory page navigation | PASS |
| 2 | General listing & pagination | PASS |
| 3 | Game isolation (no fallback to General) | PASS |
| 4 | Episodic summary listing (current/superseded/provenance/version) | PASS |
| 5 | Episodic archive pagination (>100 archived messages, bounded slices) | PASS |
| 6 | Search behavior (all scopes, no-results, bounded limit) | PASS |
| 7 | Category filtering (all 9 `EpisodicSummaryCategory` filters) | PASS |
| 8 | Pinned presentation & overview pinned counts | PASS |
| 9 | Pin/unpin (authoritative reload & lifecycle preservation) | PASS |
| 10 | General editing (metadata preservation & SHA-256 recompute) | PASS |
| 11 | Game editing (canonical `game_id` preservation & mismatch rejection) | PASS |
| 12 | UTF-8 validation (empty/whitespace/invalid/truncated rejected; valid accepted) | PASS |
| 13 | Explicit deletion confirmation & honest `"Unavailable"` conversation delete | PASS |
| 14 | Deletion scope validation | PASS |
| 15 | Summary deletion without source-message deletion | PASS |
| 16 | Source-message deletion & dependent-summary invalidation | PASS |
| 17 | Empty states | PASS |
| 18 | Storage-unavailable states | PASS |
| 19 | Corrupt-record handling (diagnostics surfaced, no crash) | PASS |
| 20 | Resource-pressure behavior (`Normal` / `Elevated` / `Critical`) | PASS |
| 21 | DualSense navigation (`MemoryUiCursorState`, unwind & double-input guard) | PASS |
| 22 | No cross-conversation exposure | PASS |
| 23 | No cross-game exposure | PASS |
| 24 | No regression to `/remember`, `/memories`, `/forget` | PASS |

### Full Host Verification Summary
- C++17 & C++20 `-fsyntax-only -Wall -Wextra -Wpedantic -Werror` on `orbit_ui_state.hpp`, `orbit_app.hpp`, `memory_types.hpp`, `memory_store_v2.hpp`, `memory_retriever.hpp`, `memory_context.hpp`, `episodic_consolidator.hpp`: **PASS (0 warnings)**
- `orbit_app.cpp` + `orbit_ps5_adapter.cpp` (`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`): **PASS (0 warnings)**
- `memory_ui_tests`: **24/24 PASS**
- `orbit_app_ps5_host_test`: **11/11 PASS**
- `orbit_ui_host_test`: **8/8 PASS**
- `game_library_tests`: **16/16 PASS**
- `memory_cutover_tests`: **6/6 PASS**
- 13 core test suites (`orbit_tests` 11, `resource_manager_tests` 8, `visual_input_tests` 6, `observation_controller_tests` 6, `multimodal_adapter_tests` 10, `knowledge_store_tests` 9, `knowledge_retriever_tests` 6, `knowledge_importer_tests` 6, `knowledge_inference_integration_tests` 6, `memory_store_v2_tests` 6, `memory_retrieval_tests` 6, `episodic_lifecycle_tests` 16, `episodic_consolidation_tests` 19): **ALL PASS**
- `scripts/test-version-consistency.sh`: **OK** (`0.2.3` / `01.002.003` / `PPSA94700`)
- `scripts/test-verify-orbit-artifact.sh`: **PASS**
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` & `bash -n scripts/test-orbit-app-host.sh`: **OK**
- Invariants: `PATCH_COUNT=75`, `GGUF_COUNT=0`, `0` real `lstat(` calls (comment only), `0` hardcoded `"/data/ORBIT"` in new code.

---

## 6. Honest Validation Boundaries

- **Desktop host tests:** **VERIFIED** (`18/18` suites, `180/180` checks).
- **`dashboard.cpp` / `main.cpp` compilation:** **NOT EXECUTED HERE** — requires PS5 SDK / `ps5-homebrew-ui` / EGL headers via GitHub Actions cross-build (`prospero-clang++`).
- **PS5 cross-build:** **PENDING** manual CI rerun. *(Note: the earlier CI failure screenshots attached in history showed a pre-existing duplicate `stbi_zlib_decode_buffer` symbol between `visual_input.cpp` and `libmtmd.a`, which was intentionally left untouched during Phase 2.6D.4.)*
- **PS5 FW 14.42 hardware runtime & TV screenshots:** **NOT YET VERIFIED** (headless host container has no console or TV capture).
