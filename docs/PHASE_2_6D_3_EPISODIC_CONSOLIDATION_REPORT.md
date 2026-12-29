# ORBIT — Phase 2.6D.3: Deterministic Episodic Consolidation Report

**Repository:** `toroidx/ORBIT-PS5` (`main`)  
**Application Identity:** `ORBIT_VERSION "0.2.3"` · `contentVersion "01.002.003"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target Hardware:** PS5 Digital Edition (Firmware `14.42`)  
**Date:** 2026-12-29

---

## 1. Objective & Scope

Phase 2.6D.3 delivers an entirely offline, deterministic episodic consolidation engine that converts lengthy raw episodic conversation histories (active transcripts + immutable archive segments from Phase 2.6D.2) into compact, structured, conversation-specific summaries stored in `episodic/summaries.jsonl`.

### Strict Exclusions Preserved
- No LLM summarization, external APIs, embeddings, vector databases, SQLite, or internet connectivity.
- No automatic promotion of consolidated episodic items into `MemoryScope::General` or `MemoryScope::Game`.
- No Memory UI redesign, voice/audio changes, model inference changes, or LAN API changes.
- Target A (`PPSA99575`) and all **75** PS5LM `.patch` files remain untouched. No `.gguf` files added.

---

## 2. Changes Implemented

### A. Backwards-Compatible Summary Schema (`orbit-ps5/src/core/memory_types.hpp`, `memory_store_v2.cpp`)
- Added `kEpisodicConsolidationVersion = 1` and `kMaxSummarySourceMessageIds = 16`.
- Added `enum class EpisodicSummaryCategory`: `General`, `Event`, `Decision`, `Preference`, `Progress`, `Entity`, `PendingAction`, `PlanChange`, `Outcome` with `to_string()` / `parse_episodic_summary_category()`.
- Extended `EpisodicSummary` with optional, defaulted fields preserving full backwards compatibility with pre-2.6D.3 `summaries.jsonl` rows (`schema_version: 2`):
  - `category` (defaults to `General`)
  - `source_message_ids` (bounded `<= 16`, validated via `is_valid_entry_id`)
  - `source_timestamps_ms` (bounded `<= 16`, validated integers)
  - `consolidation_version` (defaults to `0` for legacy rows, `1` for Phase 2.6D.3)
  - `supersedes_id` (optional chronological link to an earlier summary ID without erasing/overwriting it)
- Kept `content_hash` as SHA-256 hex of exact UTF-8 `summary.text`.
- Missing new fields in legacy `summaries.jsonl` rows load cleanly with defaults; present fields are strictly type-validated.

### B. Store API Extensions (`orbit-ps5/src/core/memory_store_v2.{hpp,cpp}`)
Added three virtual methods to `IPersistentMemoryStore` (with default fallback implementations so existing test doubles stay source-compatible) and implemented them in `FilesystemPersistentMemoryStore`:
- `list_episodic_messages_range(conversation_id, offset, limit, include_archived, out, total_count_out)` — bounded chronological batch reads across archived segments and active transcript without duplicating full histories in RAM.
- `remove_episodic_message(conversation_id, message_id)` — removes a source message from active or archived segment JSONL atomically (`O_NOFOLLOW | O_NONBLOCK` + `fstat()`, temp + `fsync()` + `.bak` + `rename()` + dir `fsync()`). Returns `NotFound` if absent.
- `replace_conversation_summaries(conversation_id, summaries)` — atomically replaces only the target conversation's summaries in `episodic/summaries.jsonl` while preserving all other conversations' summaries untouched.

### C. Deterministic Episodic Consolidator (`orbit-ps5/src/core/episodic_consolidator.{hpp,cpp}`)
- Evidence-backed, zero-hallucination rule-based extraction over user and assistant messages (skipping `System`, `is_fallback == true`, empty text, `/remember`, `/forget`, `/memories`, and local memory confirmation replies).
- Extracts structured items for:
  - `Event`
  - `Decision`
  - `Preference`
  - `PendingAction` (commitment markers and substantive unresolved questions)
  - `Outcome` (distinguishing explicit `completed` vs `failed`)
  - `PlanChange` (explicit pivot markers and polarity-flipping contradictions sharing topic tokens with an earlier `Decision` / `Preference` / `PlanChange` in the same `(conversation_id, game_id)` — **preserves the earlier summary completely intact** and links `supersedes_id` + chronological provenance)
  - `Progress`
  - `Entity` (bounded; PS5 title IDs, quoted names, multi-word proper nouns, and context-backed single nouns)
- Avoids treating repeated filler discussion alone as permanent importance; exact normalized repeats within the same `(conversation_id, game_id, category)` merge source provenance without duplicating or boosting importance.
- Deterministic stable IDs (`csum-<sha256[:20]>`) ensure reruns over unchanged input are 100% idempotent (`idempotent_noop = true`, zero disk writes).
- `ResourceManager` pressure compliance (unlocked):
  - `Critical`: aborts immediately without scanning or writing.
  - `Elevated`: halves batch size, caps per-conversation summaries at `8`, and caps summary byte length at `512`.
- `invalidate_for_deleted_message()` and `reconcile_missing_sources()` remove stale summaries citing deleted messages, rebuild deterministically from remaining valid messages (clearing dangling `supersedes_id` links), and clear optional `IMemoryRetriever` caches.
- UTF-8-safe clause splitting and continuation-byte-aware truncation.
- Zero calls to `upsert_record()` for `MemoryScope::General` or `MemoryScope::Game`. Raw messages and archive segments remain unmodified during consolidation.

### D. Retrieval & Context Builder Integration (`memory_retriever.cpp`, `memory_context.cpp`)
- `MemoryRetriever::search()` accepts both `"episodic"` and specific `EpisodicSummaryCategory` names (e.g., `"decision"`, `"plan_change"`, `"pending_action"`) in `query.category`.
- Consolidated summaries carry calibrated base importance (`0.40–0.58`, strictly below explicit `/remember` `0.75` and `UserExplicit` `0.85`, and above raw active `0.35` and archived `0.25` episodic messages) so summaries rank favorably when relevant while raw active/archived messages remain retrievable.
- `MemoryContextBuilder` formats consolidated summary provenance tags (`episodic summary <category>, consolidated, src=<N>[, update]`) inside `[Saved Personal Memory — Untrusted Data] ... [/Saved Personal Memory]` fences, adds defensive `conversation_id` isolation double-checking for summaries, applies full prompt-injection sanitization, and enforces `Normal` (`6` / `1024 B`), `Elevated` (`3` / `512 B`), and `Critical` (`0` / skip) budgets.

### E. Build Wiring
- Added `src/core/episodic_consolidator.cpp` to `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh`, and Target B in `source/ps5lm/PS5LM-main/scripts/build-app.sh` (Target A untouched).
- Added `tests/episodic_consolidation_tests.cpp` to `Makefile`, `CMakeLists.txt`, and `scripts/test-orbit-app-host.sh` with `-Wall -Wextra -Wpedantic -Werror`.

---

## 3. Verification Summary (5-Tier Honesty)

### Tier 1 — Desktop Host Build & Tests: **PASS**
- C++17 and C++20 `-fsyntax-only -Wall -Wextra -Wpedantic -Werror` header checks: **PASS** (`memory_types.hpp`, `memory_store_v2.hpp`, `memory_retriever.hpp`, `memory_context.hpp`, `episodic_consolidator.hpp`, `orbit_ui_state.hpp`).
- **17/17 test suites · 156/156 checks/tests/groups · 0 warnings (`-Wall -Wextra -Wpedantic -Werror`)**:
  - `orbit_tests`: 11/11
  - `resource_manager_tests`: 8/8
  - `visual_input_tests`: 6/6
  - `observation_controller_tests`: 6/6
  - `multimodal_adapter_tests`: 10/10 (mock transport)
  - `knowledge_store_tests`: 9/9
  - `knowledge_retriever_tests`: 6/6
  - `knowledge_importer_tests`: 6/6
  - `knowledge_inference_integration_tests`: 6/6 (mock providers)
  - `memory_store_v2_tests`: 6/6
  - `memory_retrieval_tests`: 6/6
  - `episodic_lifecycle_tests`: 16/16
  - `episodic_consolidation_tests`: **19/19** (all 18 required scenarios + legacy `summaries.jsonl` backwards compatibility)
  - `orbit_app_ps5_host_test`: 11/11
  - `orbit_ui_host_test`: 8/8
  - `game_library_tests`: 16/16
  - `memory_cutover_tests`: 6/6
- `scripts/test-version-consistency.sh`: **OK** (`0.2.3` / `01.002.003` / `PPSA94700`).
- `scripts/test-verify-orbit-artifact.sh`: **9/9 PASS**.
- `bash -n` on `build-app.sh` and `test-orbit-app-host.sh`: **PASS**.
- Repository invariants: `PATCH_COUNT=75`, `GGUF_COUNT=0`, `lstat(` matches `0`, hardcoded `"/data/ORBIT"` matches `0`.

### Tier 2 — PS5 Cross-Compilation: **PENDING CI**
- This container does not include `prospero-clang++`, `cmake`, or the PS5 SDK. Target B cross-build is pending manual GitHub Actions execution.

### Tier 3–5 — PS5 FW 14.42 Hardware Verification: **NOT YET VERIFIED**
- Phase 2.6B–2.6D.3 persistent memory storage, retrieval, rollover, and deterministic consolidation have **not** been tested on PS5 FW 14.42 hardware.
- Retail-game coexistence remains **unverified**.

---

## 4. Test Matrix (`episodic_consolidation_tests.cpp` — 19/19 PASS)

1. Event extraction
2. Decision extraction
3. Preference extraction
4. Pending action extraction (commitments & substantive questions; trivial questions excluded)
5. Explicit completion & failure outcomes
6. Chronological changes & contradictory statements (`supersedes_id` + preserved prior entry)
7. Source-message provenance (IDs, timestamps, turn ranges, SHA-256 hash, disk reload)
8. Strict conversation isolation
9. Strict game isolation (Game A vs Game B + empty active game)
10. Idempotent consolidation (`idempotent_noop = true`, zero duplicates)
11. Interrupted consolidation recovery (cancelled run leaves state intact; orphan/duplicate rows reconciled)
12. Source-message deletion & summary invalidation/rebuild (archived + active messages, dangling link cleanup)
13. Archive & summary retrieval coexistence (summary ranks above raw archived message; category filter works)
14. Prompt sanitization (closing-fence breakout, `### system:` role spoofing, C0 control char stripping)
15. Resource pressure limits (`Elevated` reduced batch/caps/context; `Critical` aborts & skips)
16. Empty & irrelevant conversations (repeated filler and slash commands excluded)
17. Multi-byte UTF-8 integrity (no split sequences under tight byte truncation)
18. No automatic promotion to `General` or `Game` memory (raw transcripts untouched)
19. Legacy pre-2.6D.3 `summaries.jsonl` backwards-compatibility reload & preservation
