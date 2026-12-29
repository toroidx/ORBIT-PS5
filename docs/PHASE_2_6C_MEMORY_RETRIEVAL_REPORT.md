# ORBIT — Phase 2.6C Implementation Report: Memory Retrieval, Lifecycle & Prompt Integration

- **Project:** ORBIT-PS5 (`toroidx/ORBIT-PS5`, branch `main`)
- **Version:** `ORBIT_VERSION "0.2.3"` / `param.json` `contentVersion "01.002.003"` *(unchanged per Phase 2.6 versioning policy)*
- **Title ID / Content ID:** `PPSA94700` / `UP9000-PPSA94700_00-ORBITCOMPANION01`
- **Target A (`PPSA99575`) & PS5LM patches:** Untouched (**75** `.patch` files, **0** `.gguf` files)
- **Sync / Deployment:** Local workspace only (**not pushed or synced to GitHub; not deployed to PS5**)
- **Date:** 2026-12-29

---

## 1. Executive Summary

Phase 2.6C builds the deterministic persistent-memory retrieval engine, fenced untrusted-data context builder, `ResourceManager` memory-pressure lifecycle hooks, static KV-prefix-safe system prompt invariance, background-observation isolation, and additive integration across `ConversationManager`, `OfflineFallbackProvider`, `MultimodalInferenceAdapter`, and `OrbitApp` on top of the Phase 2.6B safe storage backend.

All **11** `orbit-ps5` host suites (including the new **6/6** `memory_retrieval_tests` compiled with `-Werror`), all **3** `OrbitApp` / UI / Game Library host suites (**11/11**, **8/8**, **16/16**), C++20 `-Werror` syntax checks, and all script/invariant checks **PASS**.

**Validation Boundary:** Host-tested with mock providers and mock HTTP transports. **PS5 cross-compilation (CI)** for Phases 2.5B–2.5F and 2.6B–2.6C remains **pending manual CI rerun**; **PS5 FW 14.42 hardware execution** of Phase 2.6C is **NOT YET VERIFIED**.

---

## 2. Files Created & Modified

### Created
- `orbit-ps5/src/core/memory_retriever.hpp` / `orbit-ps5/src/core/memory_retriever.cpp`
- `orbit-ps5/src/core/memory_context.hpp` / `orbit-ps5/src/core/memory_context.cpp`
- `orbit-ps5/tests/memory_retrieval_tests.cpp`
- `docs/PHASE_2_6C_MEMORY_RETRIEVAL_REPORT.md`

### Modified
- `orbit-ps5/src/core/resource_manager.hpp` / `.cpp` (`memory_cache_bytes`, `memory_search_buffer_bytes` budgeted fields & diagnostics)
- `orbit-ps5/src/core/personality.hpp` / `.cpp` (strictly static `build_system_prompt()` preserving `0104-sys-cache-mtmd` KV prefix caching)
- `orbit-ps5/src/providers/inference_provider.hpp` (`MemoryReferenceExcerpt`, `memory_context_block`, `memory_references`, `memory_status_note`)
- `orbit-ps5/src/providers/offline_fallback_provider.hpp` (renders `memory_references` separately from `knowledge_references`, falling back to legacy `req.memories` if empty)
- `orbit-ps5/src/core/conversation_manager.hpp` / `.cpp` (optional `const MemoryContextResult*`, clean stored `history_`, fenced trailing user turn composition, `SendTurnResult` memory counters)
- `orbit-ps5/src/providers/multimodal_adapter.hpp` / `.cpp` (optional `memory_context_block` coexisting with `knowledge_context_block` and `image_url` on trailing user turn)
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` / `.cpp` (owns `memory_store_v2_`, `memory_retriever_`, `memory_ctx_builder_`, `memory_config_`; non-fatal init + idempotent legacy migration; unlocked `"persistent_memory"` cleanup callback; authoritative `active_game_id_` scoping; observation path isolation; default `2 MiB` / `512 KiB` budgeted allocations)
- `orbit-ps5/tests/orbit_core_tests.cpp` (updated assertion confirming `build_system_prompt()` excludes dynamic memories and active-game notes)
- `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `source/ps5lm/PS5LM-main/scripts/build-app.sh` (Target B only; Target A untouched), `scripts/test-orbit-app-host.sh`
- `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`, `source/ps5lm/PS5LM-main/CHANGELOG.md`

### Key Bug Caught & Fixed During Host Verification
- In `orbit-ps5/src/core/memory_retriever.cpp` (`ingest_record()`), durable `MemoryScope::General` and `MemoryScope::Game` records were initially filtered by originating `conversation_id`, which would have hidden saved preferences and game memories whenever a user opened a new conversation. The filter was removed from `ingest_record()` so durable `General` memories apply across all conversations and `Game` memories isolate strictly by canonical `active_game_id`, while `conversation_id` provenance isolation remains strictly enforced on `MemoryScope::Episodic` summaries.

---

## 3. Scoring, Deduplication, Isolation & Safety Design

### Scoring Model (`MemoryRetriever`)
- **Weights:** Lexical BM25-lite `0.55` (`k1 = 1.2`, `b = 0.75`), Effective Importance `0.30`, Recency `0.15`, Pin bonus `+0.05`.
- **Importance & Recency:** Pinned memories remain `1.0` with no decay; access boost capped at `0.15`; half-lives `90` days (`General`) and `45` days (`Game` / `Episodic`). Negative/future/zero wall-clock ages clamp safely to `1.0`.
- **Deterministic Tie-Breaking:** Score → pinned → `updated_at_ms` (if both > 0) → `created_at_ms` (if both > 0) → sequence index → stable ID. Timestamps alone never delete memories or break sequence ordering.
- **Deduplication:** Exact content duplicates within the same `(scope, game_id)` scope collapse to the highest-ranked hit. `check_duplicate()` flags Jaccard `>= 0.85` matches as `NearDuplicate` update suggestions and **never silently merges**.

### Strict Scope & Game Isolation
- `General`: retrievable across any conversation (must have empty `game_id`).
- `Game`: requires exact valid canonical `active_game_id` match; empty `active_game_id` retrieves **zero** game memories. In `OrbitApp::ask_sync()` and `OrbitApp::ask_with_visual_context_full()`, `auth_game_id = active_game_id_` is strictly authoritative (no fallback to `game_notes_->active_game()`).
- `Episodic`: game-tagged summaries require exact canonical `active_game_id` match; conversation-scoped summaries require matching `conversation_id`.
- Background `ObservationController` callbacks pass empty memories and `nullptr` game notes (`build_system_prompt()` is also static everywhere).

### Fencing, Sanitization & Prompt Placement
- Exact fence tags: `[Saved Personal Memory — Untrusted Data]` / `[/Saved Personal Memory]`.
- `sanitize_untrusted_memory_text()` reuses `sanitize_untrusted_knowledge_text()` and additionally neutralizes memory-fence breakouts (`[saved personal memory`, `[/saved personal memory]`) and prompt-boundary spoofing markers (`### system:`, `### instruction:`, `\nsystem:`, leading `system:`).
- UTF-8-safe byte truncation prevents split multi-byte sequences.
- Injected **strictly** on the outbound trailing user turn copy (coexisting with `[Retrieved Game Reference — Untrusted Data]` and multimodal `image_url` parts); `build_system_prompt()` remains static and `ConversationManager::history_` remains clean.
- `OfflineFallbackProvider` renders `memory_references` separately from `"Offline Game Reference Excerpts"` (`knowledge_references`).

### `ResourceManager` Budgets & Pressure Matrix
| Pressure Level | Max Results | Max Context Bytes | Cache Behavior |
| :--- | :---: | :---: | :--- |
| `Normal` / `Unknown` | `6` | `1,024 B` | Active (`memory_cache_bytes: 2.0 MiB (budgeted)`, `memory_search_buffer_bytes: 0.5 MiB (budgeted)`) |
| `Elevated` | `3` | `512 B` | Unlocked `"persistent_memory"` cleanup callback clears token cache on transition |
| `Critical` | `0` | `0 B` | Retrieval skipped (`SkippedMemoryPressure`), cache suspended, normal chat unaffected |

---

## 4. Verification Results (Exact Outputs)

### Strict Compiler Checks
- `g++ -std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror` on `memory_retriever.cpp` & `memory_context.cpp`: **PASS (0 warnings)**
- `g++ -std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror` on `orbit_ui_state.hpp`: **PASS (0 warnings)**
- `g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror` on `orbit_ps5_adapter.cpp`: **PASS (0 warnings)**
- `g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror` on all 21 core/provider `.cpp` files + `memory_retrieval_tests.cpp`: **PASS (0 warnings)**

### Host Test Suites
| Suite | Result |
| :--- | :---: |
| `memory_retrieval_tests` *(Phase 2.6C, `-Werror`)* | **6/6** groups passed |
| `memory_store_v2_tests` *(Phase 2.6B)* | **6/6** groups passed |
| `orbit_tests` *(updated static prompt assertion)* | **11/11** groups passed |
| `resource_manager_tests` | **7/7** passed |
| `visual_input_tests` *(Phase 2.4B.1)* | **6/6** passed |
| `observation_controller_tests` *(Phase 2.4C)* | **6/6** groups passed |
| `multimodal_adapter_tests` *(Phase 2.4D MOCK)* | **10/10** passed |
| `knowledge_store_tests` *(Phase 2.5B)* | **9/9** passed |
| `knowledge_retriever_tests` *(Phase 2.5C)* | **6/6** passed |
| `knowledge_importer_tests` *(Phase 2.5D)* | **6/6** passed |
| `knowledge_inference_integration_tests` *(Phase 2.5E MOCK)* | **6/6** groups passed |
| `orbit_app_ps5_host_test` *(OrbitApp host)* | **11/11** passed |
| `orbit_ui_host_test` *(UI state & snapshots)* | **8/8** passed |
| `game_library_tests` *(Phase 2.5F A–O/Q/R)* | **16/16** passed |

*Note:* `memory_retrieval_tests` includes a real minimal 1×1 RGBA PNG frame attachment verifying `data:image/png;base64,`, `[Saved Personal Memory — Untrusted Data]`, and `[Retrieved Game Reference — Untrusted Data]` coexist on the trailing user turn while keeping the static system prompt and stored history clean.

### Static & Script Invariant Checks
- `bash scripts/test-version-consistency.sh`: **OK** (`orbit_version=0.2.3`, `contentVersion=01.002.003`, `titleId=PPSA94700`)
- `bash scripts/test-verify-orbit-artifact.sh`: **PASS** (script prints `All 9 verify-orbit-artifact.sh self-tests passed!`)
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh && bash -n scripts/test-orbit-app-host.sh`: **OK**
- `find source/ps5lm -name '*.patch' | wc -l`: **75**
- `find . -name '*.gguf' | wc -l`: **0**
- `lstat(` in Phase 2.6B/2.6C files (`memory_types.hpp`, `memory_store_v2.cpp`, `memory_retriever.cpp`, `memory_context.cpp`): **0**
- Hardcoded `"/data/ORBIT"` in `memory_retriever.cpp`, `memory_context.cpp`, `memory_store_v2.cpp`: **0**

---

## 5. Remaining Risks, Limitations & Validation Boundaries

- **Not in scope for Phase 2.6C (deferred to 2.6D+):** Episodic consolidation, `Memory` page UI changes, optional LLM summarization, SQLite/embeddings, and full `/remember` game-scoping UI cutover.
- **Host-tested vs. Real Runtime:** Retrieval, multimodal coexistence, and fallback behavior were exercised with mock providers and mock HTTP transports (no real GGUF/mmproj inference).
- **CI Cross-Build Pending:** Target B cross-compilation for Phases 2.5B–2.5F and 2.6B–2.6C (including earlier `dashboard.{hpp,cpp}` fixes) awaits the next manual GitHub Actions run.
- **PS5 FW 14.42 Hardware Unverified:** On-console memory usage, token-cache eviction under real direct-memory pressure, and persistent memory survival across folder updates remain unverified on hardware.

---

## 6. Recommended Next Step — Phase 2.6D

1. Full `ConversationManager` / `OrbitApp` v2 cutover (retiring mirrored legacy writes cleanly once migration UX is ready) and explicit game-scoped `/remember` command support.
2. Deterministic episodic consolidation (without mandatory LLM summarization).
3. Native `Memory` page UI expansion (inspect, pin, scope badge, near-duplicate update prompt, delete/export).
