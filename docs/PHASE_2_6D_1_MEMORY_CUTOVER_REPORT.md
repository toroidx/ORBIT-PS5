# ORBIT — Phase 2.6D.1 Report: ConversationManager & OrbitApp V2 Memory Cutover

**Project:** `ORBIT-PS5`  
**Title ID:** `PPSA94700`  
**Content ID:** `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Application Version:** `0.2.3` (`contentVersion` `01.002.003` — unchanged per Phase 2.6 versioning policy)  
**Target A Baseline:** `PPSA99575` (unchanged)  
**Git Sync / PS5 Deploy:** Not pushed, not synced, not deployed (deferred until Phase 2.6 completes)  

---

## 1. Executive Summary

Phase 2.6D.1 cuts over `ConversationManager` and `OrbitApp` to the Phase 2.6B/2.6C V2 persistent personal-memory architecture as the **sole authoritative memory system** in the PS5 application shell:

- `FilesystemPersistentMemoryStore` (`IPersistentMemoryStore`) under `<root>/memory/` is the authoritative persistent personal-memory backend.
- `MemoryRetriever` remains the deterministic retrieval engine (`2 MiB` cache / `512 KiB` search buffer budgets).
- `MemoryContextBuilder` remains responsible for sanitisation, UTF-8-safe bounding, pressure caps, and untrusted-data prompt fencing.
- `OrbitApp::active_game_id_` is the single source of truth for game scoping across memory writes, reads, and `/remember`.
- Legacy `FileMemoryStore` and `memory_store_` have been completely removed from `OrbitApp`. Legacy `orbit_memory.json` is read strictly once in read-only mode during idempotent migration and is never modified, overwritten, or deleted.

During Phase 2.6D.1 verification, a real lifecycle bug was also uncovered and fixed in `ResourceManager::register_cleanup_callback()`: re-registering a named hook (`"persistent_memory"`, `"knowledge_cache"`, `"knowledge_retriever"`, `"visual_context_buffer"`) previously appended duplicate callbacks, leaving dangling references after `OrbitApp::shutdown()` + re-`init()` and causing a `SIGSEGV` when Critical memory pressure triggered cleanup. Named hooks now replace in place, locked down by a new regression test.

---

## 2. Legacy Audit & Retired Write Paths

A repository-wide audit of `IMemoryStore`, `FileMemoryStore`, and `orbit_memory.json` confirmed:

| Location | Status After Phase 2.6D.1 | Notes |
| :--- | :--- | :--- |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}` | **Migrated & Retired** | Removed `#include "core/memory_store.hpp"` and `memory_store_` member completely (`0` `FileMemoryStore` references remain). |
| `orbit-ps5/src/core/conversation_manager.{hpp,cpp}` | **V2 Authoritative Cutover** | New authoritative `IPersistentMemoryStore&` constructor used by `OrbitApp`. Legacy `IMemoryStore&` constructor retained **only** for standalone/legacy consumers below. |
| `orbit-ps5/src/core/memory_store_v2.{hpp,cpp}` | **Read-Only Migration Source** | `migrate_from_legacy_json()` reads `orbit_memory.json` without mutating or deleting it and commits `schema.json` only after exact read-back verification. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp` | **Path Preserved** | Retains `paths.memory_file` (`<root>/orbit_memory.json`) as the read-only migration source path; `paths.memory_root()` (`<root>/memory`) holds V2 storage. Zero hardcoded `"/data/ORBIT"` in portable core files. |
| `orbit-ps5/src/app/main_cli.cpp` | **Unchanged (Legacy CLI)** | Out-of-scope standalone desktop CLI still uses `FileMemoryStore`. |
| `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp` | **Unchanged (Legacy Stub)** | Out-of-scope standalone stub still uses `FileMemoryStore`. |
| `orbit-ps5/tests/orbit_core_tests.cpp` | **Unchanged (Legacy Core Suite)** | Retains legacy `FileMemoryStore` regression coverage. |

---

## 3. Files Created & Modified

### Modified
1. **`orbit-ps5/src/core/memory_store_v2.cpp`**
   - Strengthened `migrate_from_legacy_json()` post-write read-back verification to check **exact record IDs and SHA-256 content hashes** (not just record counts) for both `general.jsonl` and `episodic/active_<conv_id>.jsonl` before committing `schema.json`.
2. **`orbit-ps5/src/core/conversation_manager.hpp` & `.cpp`**
   - Added authoritative V2 constructor: `ConversationManager(IPersistentMemoryStore&, GameNotesManager&, std::string conversation_id, MemoryContextBuilder* = nullptr)`.
   - Added inspection & control methods: `is_v2_authoritative()`, `memory_backend_name()` (`"persistent-v2"` / `"persistent-v2-memory-only"`), `last_storage_result()`, `conversation_id()`, `set_active_game_id()` / `active_game_id()`, `set_memory_context_builder()`, `set_memory_context_config()`, `add_memory_v2(...)`, `delete_memory_v2(...)`.
   - Added non-fatal storage diagnostics to `SendTurnResult`: `storage_warning`, `storage_status`, `storage_error` (transcript append failures surface honestly without blocking interactive chat).
   - Routed `/remember <fact>` in V2 mode strictly through `add_memory_v2()` with `MemorySource::SlashRemember` using `active_game_id_` exclusively (never infers game scope from `game_notes_`).
   - Automatically invokes `memory_ctx_builder_` when caller passes `memory_ctx == nullptr`.
   - Clears `req.memories` whenever `effective_mem_ctx->skipped` is true so Critical memory pressure cannot leak personal memories even to `OfflineFallbackProvider`.
   - Zero silent fallback to legacy storage on V2 read/write failures.
3. **`source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` & `.cpp`**
   - Removed legacy `FileMemoryStore` include and `memory_store_` member.
   - Added additive V2 status fields on `OrbitUiSnapshot` and `OrbitApp`: `memory_v2_authoritative`, `memory_only_mode`, `memory_migration_verified`, `memory_migrated_from_v1`, `legacy_writes_retired`, `memory_migration_error`, `last_memory_error`.
   - Updated `init()` to resolve `active_game_id_`, initialise `memory_store_v2_` under `paths.memory_root()` (non-fatal), run idempotent read-only `migrate_from_legacy_json(paths.memory_file)`, set `legacy_writes_retired_ = m2schema.migration_verified`, wire `MemoryRetriever` + `MemoryContextBuilder` + unlocked `"persistent_memory"` cleanup callback, construct V2 `ConversationManager`, sync `active_game_id_`, and load V2 non-fatally.
   - Routed `remember()` and `forget_memory()` strictly through `conversation_->add_memory_v2()` / `delete_memory_v2()`, surfacing errors through `last_memory_error_` and `error_out`.
   - Updated `set_active_game()` and `clear_active_game()` to propagate `active_game_id_` into `conversation_->set_active_game_id(...)`.
   - Removed the `else if (game_notes_->active_game() != nullptr)` branch from `refresh_snapshot_locked()` that previously resurrected a cleared `active_game_id_`.
   - Updated `ask_sync()` to log and record `last_memory_error_` on `result.storage_warning` while preserving `result.ok`.
   - Updated `shutdown()` to call `memory_retriever_->release_cache(Critical, "shutdown")`.
   - Updated `ui_snapshot()`, `status_summary()`, and `write_status_report_locked()` to report `conversation_->memory_backend_name()` and V2 migration/error status.
4. **`orbit-ps5/src/core/resource_manager.hpp` & `.cpp`** *(bug fix discovered during cutover testing)*
   - Updated `ResourceManager::register_cleanup_callback()` to replace an existing registration with the same non-empty `name` instead of appending duplicates. Prevents dangling `MemoryRetriever&` / `KnowledgeStore&` / `KnowledgeRetriever&` callbacks after `OrbitApp::shutdown()` followed by `OrbitApp::init()` on the same instance.
5. **`orbit-ps5/tests/resource_manager_tests.cpp`**
   - Added `cleanup callback replacement by name` regression test (suite now **8/8**).
6. **`orbit-ps5/tests/orbit_app_ps5_host_test.cpp`**
   - Updated assertions for V2 authoritative backend (`"persistent-v2"`, `legacy_writes_retired`), empty legacy `orbit_memory.json`, clean `memory/general.jsonl` and `memory/episodic/active_ps5-main.jsonl`, and `"ORBIT online."` transcript persistence.
7. **`scripts/test-orbit-app-host.sh`**
   - Added `memory_cutover_tests` built with `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`.
8. **Documentation**
   - `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`, `source/ps5lm/PS5LM-main/CHANGELOG.md` updated (keeping `0.2.3` / `01.002.003`).

### Created
- **`orbit-ps5/tests/memory_cutover_tests.cpp`** — 6 end-to-end cutover test groups.
- **`docs/PHASE_2_6D_1_MEMORY_CUTOVER_REPORT.md`** — this report.

---

## 4. Migration & Reliability Guarantees

- **Fresh Install:** Initialises V2 store under `<root>/memory/`, sets `memory_v2_authoritative = true`, `memory_migration_verified = true`, `legacy_writes_retired = true`, and never creates or writes `orbit_memory.json`.
- **Legacy Migration & Preservation:** Reads `orbit_memory.json` read-only, writes V2 `general.jsonl` and `episodic/active_<conv_id>.jsonl`, performs read-back verification of **exact record IDs and SHA-256 content hashes**, and only then commits `schema.json`. The original legacy file remains byte-for-byte untouched.
- **Idempotency & Interrupted Recovery:** Re-running `init()` after a verified migration is a no-op; re-running after a simulated interrupted migration completes cleanly without duplicates or lost records.
- **Corrupt Legacy Handling:** Corrupt `orbit_memory.json` does not crash startup, is never overwritten or deleted, surfaces `memory_migration_error` / `last_memory_error`, sets `legacy_writes_retired = false` (while `OrbitApp` still never writes to the legacy file), and allows normal chat to proceed.
- **Zero Silent Fallback:** V2 read/write failures return structured `MemoryStoreStatus` errors (`CorruptData`, `IoError`, etc.). Failed `/remember` and `forget_memory()` fail honestly; ordinary chat continues with `storage_warning = true`, `storage_status`, and `storage_error` surfaced.
- **Game Isolation & Prompt Safety:**
  - `General` memories persist across conversations on the same V2 store (`conv-second` test).
  - `Game` memories require an exact canonical `active_game_id_` match (`elden-ring` vs `bloodborne` vs cleared).
  - `clear_active_game()` returns zero game memories and cannot resurrect a game ID from `game_notes_`.
  - KnowledgeStore records are never copied into personal memory JSONL files.
  - Stored conversation history stays clean of fenced `[Saved Personal Memory — Untrusted Data]` and `[Retrieved Game Reference — Untrusted Data]` blocks.
  - Under `Critical` memory pressure, personal memories are skipped and suppressed even on `OfflineFallbackProvider`.
- **Default Conversation ID:** `OrbitApp` continues using `"ps5-main"` (`<root>/memory/episodic/active_ps5-main.jsonl`).

---

## 5. Verification Results

### 5.1 Host Unit & Integration Tests (`-std=c++17 -O2 -Wall -Wextra -Wpedantic`)

| Suite | Result | Compiler Notes |
| :--- | :---: | :--- |
| `orbit_tests` | **11/11 PASS** | `make -C orbit-ps5 -j4 test` |
| `resource_manager_tests` | **8/8 PASS** | Includes new `cleanup callback replacement by name` |
| `visual_input_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `observation_controller_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `multimodal_adapter_tests` | **10/10 PASS** | MOCK transport |
| `knowledge_store_tests` | **9/9 PASS** | `make -C orbit-ps5 -j4 test` |
| `knowledge_retriever_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `knowledge_importer_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `knowledge_inference_integration_tests` | **6/6 PASS** | MOCK providers |
| `memory_store_v2_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `memory_retrieval_tests` | **6/6 PASS** | `make -C orbit-ps5 -j4 test` |
| `memory_cutover_tests` | **6/6 PASS** | All 23 common `.cpp` + test built with **`-Werror`** (0 warnings) |
| `orbit_app_ps5_host_test` | **11/11 PASS** | **`-Werror`** (0 warnings) |
| `orbit_ui_host_test` | **8/8 PASS** | **`-Werror`** (0 warnings) |
| `game_library_tests` | **16/16 PASS** | **`-Werror`** (0 warnings) |
| `orbit_ui_state.hpp` syntax check | **PASS** | **`-std=c++20 -Wall -Wextra -Wpedantic -Werror`** (0 warnings) |

**Total:** **15/15 host suites passing (121/121 test groups/cases)**.

`memory_cutover_tests` (6/6):
1. `V2 authoritative on fresh install, restart persistence & zero legacy writes`
2. `Legacy migration verified, byte-for-byte preserved & idempotent across restarts`
3. `Interrupted migration recovery completes cleanly without duplicates or record loss`
4. `Corrupt legacy orbit_memory.json does not crash startup or get overwritten`
5. `V2 read/write failures surface structured errors with zero silent legacy fallback`
6. `Game isolation, /remember V2 scoping, knowledge non-copy, clean history, Critical pressure & cross-conversation General memory`

*Note on runner:* Invoking the full uncached `scripts/test-orbit-app-host.sh` in a single RPC call hit the container exec stream timeout because it recompiles all 23 `.cpp` files ~10 times sequentially. Instead, all 23 common `.cpp` files were compiled once with `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror` (0 warnings) and linked into all 4 host integration binaries, which executed cleanly; `bash -n scripts/test-orbit-app-host.sh` also passed.

### 5.2 Static & Invariant Checks

- `bash scripts/test-version-consistency.sh`: **PASS** (`orbit_version=0.2.3 contentVersion=01.002.003 titleId=PPSA94700`)
- `bash scripts/test-verify-orbit-artifact.sh`: **9/9 PASS**
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **PASS**
- `bash -n scripts/test-orbit-app-host.sh`: **PASS**
- PS5LM patch count: **75** `.patch` files (unchanged)
- Bundled `.gguf` count: **0**
- `lstat(` calls in Phase 2.6 files: **0** (only a comment in `memory_store_v2.hpp:15`)
- Hardcoded `"/data/ORBIT"` paths in Phase 2.6 files: **0**
- `FileMemoryStore` / legacy `memory_store_` references in `orbit_app.{hpp,cpp}`: **0**

---

## 6. Three-Tier Verification Boundary

| Tier | Status | Details |
| :--- | :---: | :--- |
| **1. Desktop Host Tests** | **PASS** | 15/15 suites (121/121 test groups/cases), 0 warnings under `-Werror` (C++17 & C++20 header check). |
| **2. PS5 Cross-Compilation (CI)** | **PENDING** | Manual GitHub Actions rerun required for Phase 2.5B–2.5F and Phase 2.6B–2.6D.1 (`clang` / `PS5_PAYLOAD_SDK` absent in host container). |
| **3. PS5 FW 14.42 Hardware** | **NOT YET VERIFIED** | On-console launch/storage/migration/isolation verification remains pending; no PS5 deploy performed. |

---

## 7. Scope Compliance, Known Limitations & Next Steps

### Strict Scope Compliance (NOT Implemented)
- No episodic consolidation or automatic LLM memory summarization.
- No Memory page UI redesign or memory export/import UI.
- No SQLite, embeddings, or vector database.
- No model loading, inference backend, or LAN API changes.
- No Target A (`PPSA99575`) or PS5LM patch modifications.

### Known Limitation
- `FilesystemPersistentMemoryStore::migrate_from_legacy_json()` does **not** enforce `max_active_episodic_messages` (`100`) when importing legacy conversation transcripts, whereas `append_episodic_message()` rejects new inserts once the active transcript exceeds `100` messages. Large legacy transcripts (>100 messages) will migrate safely without data loss, but appending new turns will surface a structured limit error until deterministic rollover/consolidation is implemented.

### Recommended Next Step — Phase 2.6D.2
1. Deterministic **episodic transcript rollover / compaction** (respecting `max_active_episodic_messages = 100` without losing migrated history and without invoking LLM summarization).
2. Episodic summary storage & retrieval integration tests under strict conversation/game provenance rules.
3. Optional follow-up: compile-time/script improvement to cache `.o` objects in `scripts/test-orbit-app-host.sh` so full CI host runs finish faster.
