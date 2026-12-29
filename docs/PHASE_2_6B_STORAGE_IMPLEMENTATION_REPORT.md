# ORBIT Phase 2.6B — Core Types & Safe Storage Layer Report

- **Date:** 2026-12-29
- **Project:** ORBIT (`ORBIT-PS5`)
- **Branch:** `main` (local only — **NOT pushed or synced to GitHub**)
- **Version:** `ORBIT_VERSION "0.2.3"` · `contentVersion "01.002.003"` *(unchanged per Phase 2.6 policy)*
- **Identity:** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
- **Target Baseline:** Target A (`PPSA99575`) untouched · **75** PS5LM `.patch` files untouched · **0** `.gguf` files bundled
- **Verification Scope:** Desktop host C++17/C++20 compilation & tests **PASSED (0 warnings, `-Werror`)** · **PS5 cross-build pending CI rerun** · **PS5 FW 14.42 hardware unverified**

---

## 1. Files Created and Modified

### Created
| File | Lines | Purpose |
| :--- | ---: | :--- |
| `orbit-ps5/src/core/memory_types.hpp` | 257 | Core persistent-memory enums, bounds, structs, and validation declarations. |
| `orbit-ps5/src/core/memory_store_v2.hpp` | 178 | `IPersistentMemoryStore` interface and `FilesystemPersistentMemoryStore` class declaration. |
| `orbit-ps5/src/core/memory_store_v2.cpp` | 2,374 | Validation helpers, PS5-safe POSIX I/O, JSONL serialization, `.bak`/quarantine recovery, memory-only fallback, and idempotent legacy v1 migration. |
| `orbit-ps5/tests/memory_store_v2_tests.cpp` | 492 | 6 standalone host test groups covering storage layout, CRUD, validation, security, recovery, legacy migration, and fallback/isolation. |
| `docs/PHASE_2_6B_STORAGE_IMPLEMENTATION_REPORT.md` | — | This implementation and verification report. |

### Modified (Additive Only)
| File | Change |
| :--- | :--- |
| `orbit-ps5/Makefile` | Added `src/core/memory_store_v2.cpp` and `memory_store_v2_tests` build/test target. |
| `orbit-ps5/CMakeLists.txt` | Added `src/core/memory_store_v2.cpp` and `memory_store_v2_tests` target. |
| `source/ps5lm/PS5LM-main/scripts/build-app.sh` | Added `src/core/memory_store_v2.cpp` to Target B (Target A untouched). |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.hpp` | Added `Ps5StoragePaths::memory_root()` declaration. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp` | Implemented `Ps5StoragePaths::memory_root()` returning `join_path(root, "memory")`. |
| `scripts/test-orbit-app-host.sh` | Added `memory_store_v2_tests` compiled with `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`. |
| `docs/ROADMAP.md` | Updated Phase 2.6B status to host-tested (CI & FW 14.42 pending). |
| `docs/BUILD_STATUS.md` | Added Phase 2.6B row and updated summary line. |
| `source/ps5lm/PS5LM-main/CHANGELOG.md` | Added Phase 2.6B entry under `## [0.2.3]` (no version bump). |

### Deliberately Untouched (Out of Scope for Phase 2.6B)
- Legacy `orbit-ps5/src/core/memory_store.{hpp,cpp}` (`FileMemoryStore`) remains intact and operational.
- `ConversationManager`, `build_system_prompt()`, `MemoryContextBuilder` (not yet created), retrieval/BM25 ranking, episodic consolidation, LLM summarisation, and the native `Memory` UI page were **not** modified.
- Target A (`PPSA99575`), all 75 PS5LM patches, `version.hpp`, `param.json`, and `release-app.sh` were **not** modified.
- Zero SQLite, embedding, or external library dependencies were introduced.

---

## 2. Data Structures Implemented

`orbit-ps5/src/core/memory_types.hpp` defines `kPersistentMemorySchemaVersion = 2` (distinct from legacy monolithic `orbit_memory.json` v1) and reuses `core/knowledge_types.hpp` (`is_valid_game_id`, `is_valid_entry_id`, `is_valid_utf8`, `compute_sha256_hex`) without duplicating cryptographic or UTF-8 logic.

### Enums
- `MemoryScope`: `General`, `Game`, `Episodic` (with `to_string()` / `parse_memory_scope()`).
- `MemorySource`: `UserExplicit`, `SlashRemember`, `MigratedLegacy`, `EpisodicConsolidation` (with `to_string()` / `parse_memory_source()`).
- `MemoryStoreStatus`: `Ok`, `NotInitialized`, `MemoryOnlyFallback`, `NotFound`, `AlreadyExists`, `DuplicateContent`, `InvalidArgument`, `InvalidGameId`, `InvalidUtf8`, `SizeLimitExceeded`, `CorruptData`, `PathUnsafe`, `IoError`, `MigrationFailed`.

### Core Structs
- `MemoryResult`: `{ ok, status, error }` with `success()` / `failure()` helpers.
- `MemoryRecord`: stable `id`, `scope`, `game_id` (empty for `General`, canonical for `Game`), `conversation_id`, `category`, `text`, `created_at_ms`, `updated_at_ms`, `last_accessed_ms`, `importance`, `access_count`, `pinned`, `content_hash` (SHA-256 hex of exact UTF-8 `text`), `source`, `provenance`.
- `EpisodicSummary`: stable `id`, `conversation_id`, optional canonical `game_id`, `text`, `turn_range_start`, `turn_range_end`, `message_count`, timestamps, `importance`, `access_count`, `pinned`, `content_hash`, `source`, `provenance`.
- `EpisodicMessageRecord`: `conversation_id`, optional canonical `game_id`, `ChatMessage message`, `content_hash`, `source`, `provenance`.
- `MemoryQuery` & `MemorySearchHit`: reserved contracts for Phase 2.6C retrieval (no ranking logic implemented in 2.6B).
- `MemoryPolicy`: configurable byte/record caps, `reject_duplicate_content`, and reserved decay parameters (`decay_enabled`, half-life fields) for Phase 2.6C.
- `MemoryHealthReport`: `healthy`, `writable`, `memory_only_mode`, `migration_completed`, `recovered_from_backup`, `status`, record/file counts, `quarantined_files`, `orphaned_temp_files`, `corrupt_files_detected`, and `issues`.
- `MemoryStorageUsage`: per-area byte counts (`schema_bytes`, `general_bytes`, `games_bytes`, `episodic_bytes`, `quarantine_bytes`, `total_bytes`), record/file counts, and **explicitly budgeted** caps (`cache_budget_bytes = 2 MiB`, `search_buffer_budget_bytes = 512 KiB`) clearly marked as NOT measured OS RSS.
- `MemorySchemaMetadata`: `schema_version`, `created_at_ms`, `updated_at_ms`, `migrated_from_v1`, `migration_verified`, `legacy_file_sha256`, `migrated_memories_count`, `migrated_messages_count`, `last_compaction_ms`.

### Conservative Bounds (Sized for PS5 Flexible Memory Headroom)
- `kMaxMemoryIdLength = 64`, `kMaxConversationIdLength = 64`, `kMaxMemoryCategoryLength = 32`, `kMaxMemoryProvenanceLength = 160`
- `kMaxMemoryTextBytes = 512`, `kMaxEpisodicSummaryBytes = 1024`, `kMaxEpisodicMessageBytes = 8192`, `kMaxMemoryJsonlLineBytes = 16384`
- `kMaxMemorySchemaFileBytes = 64 KiB`, `kMaxMemoryStoreFileBytes = 2 MiB`, `kMaxLegacyMemoryFileBytes = 16 MiB`
- Defaults: `250` general records, `250` per-game records, `100` episodic summaries, `100` active episodic messages.

### Validation Helpers
- `is_valid_conversation_id()`, `is_valid_memory_category()`, `is_valid_sha256_hex()`, `default_importance_for_source()`
- `validate_memory_record()`, `validate_episodic_summary()`, `validate_episodic_message_record()` (strict scope invariants, canonical `game_id` enforcement, strict UTF-8 validation, size caps, optional required SHA-256 content-hash verification).

---

## 3. Storage Architecture

`FilesystemPersistentMemoryStore` implements `IPersistentMemoryStore` behind a caller-supplied `<memory_root>` (typically `Ps5StoragePaths::memory_root()`, which resolves to `<root>/memory` — **no hardcoded `/data/ORBIT/` paths exist in code**; the single occurrence in `memory_store_v2.cpp` is an explanatory comment on line 1573).

```text
<memory_root>/
  schema.json
  general.jsonl
  games/<canonical_game_id>.jsonl
  episodic/active_<conversation_id>.jsonl
  episodic/summaries.jsonl
  quarantine/<file>.corrupt.<timestamp>.<seq>
```

### PS5-Safe POSIX I/O & Durability
- Zero `lstat()` calls anywhere in `memory_types.hpp` or `memory_store_v2.{hpp,cpp}` (avoids PS5 `lstat` `EPERM`).
- All opens use `O_NOFOLLOW | O_NONBLOCK` followed by `fstat()` regular-file/directory verification.
- Atomic writes create exclusive temp files (`0600`, `O_CREAT | O_EXCL | O_NOFOLLOW`), use full `write()`/`pread()` loops handling `EINTR`, call `fsync()` on the temp file before renaming, maintain a rolling `.bak` copy, perform atomic `rename()`, and issue a best-effort directory `fsync()`.
- First-launch initialization creates required directories and executes a **real writability probe**. If storage is unavailable or unwritable, the store degrades cleanly into `memory_only_mode_` (`MemoryStoreStatus::MemoryOnlyFallback`) so startup is never blocked.
- Strict scope isolation:
  - `MemoryScope::General` rejects any non-empty `game_id` and persists solely to `general.jsonl`.
  - `MemoryScope::Game` requires a canonical `game_id` and persists solely to `games/<game_id>.jsonl`.
  - Removing a `KnowledgeStore` game pack does not touch or delete `games/<game_id>.jsonl`.
- `put_record_locked()` captures `target_scope`, `target_game_id`, and `target_id` prior to moving into local vectors and commits to in-memory maps only after the disk write succeeds (preventing stray empty buckets or moved-from reads on error paths).

---

## 4. Migration and Recovery Design

### Corrupt File Recovery & Quarantine
1. On load, every JSONL file (`general.jsonl`, `games/*.jsonl`, `episodic/active_*.jsonl`, `episodic/summaries.jsonl`) and `schema.json` is validated line-by-line for JSON integrity, UTF-8 validity, scope invariant, ID uniqueness, byte limits, and SHA-256 `content_hash` consistency.
2. When corruption, truncation, hash tampering, or duplicate IDs are detected:
   - First, recovery is attempted from the sibling `.bak` copy (validating the backup before trusting it).
   - If no valid backup exists, the damaged file is moved into `quarantine/<leaf>.corrupt.<timestamp>.<seq>` and recorded in `MemoryHealthReport` (`corrupt_files_detected`, `quarantined_files`, `issues`).
   - Startup continues cleanly without crashing or discarding unrelated files.

### Non-Destructive, Idempotent Legacy Migration
- `migrate_from_legacy_json(legacy_json_path)` runs **only** when `schema.json` does not yet exist on disk.
- The legacy `orbit_memory.json` (v1) file is opened read-only, capped at `kMaxLegacyMemoryFileBytes` (16 MiB), hashed (SHA-256), and **never modified or deleted**.
- Deterministic record IDs make re-running migration after an interrupted attempt idempotent without creating duplicate records.
- Because legacy `orbit_memory.json` has no `game_id` field, migration **never invents game IDs**: legacy entries (including those with `category == "game"`) are placed in `general.jsonl` with `source = MemorySource::MigratedLegacy` and original category/provenance preserved (e.g., `legacy_v1:category=game`).
- Destination files are re-read and verified before committing `schema.json` strictly last.

---

## 5. Security Measures

- **Symlink defense:** `O_NOFOLLOW | O_NONBLOCK` + `fstat()` on every file/directory access; symlinks rejected with `PathUnsafe`.
- **Path traversal defense:** Reused `is_valid_game_id()` / `is_valid_entry_id()` plus `is_valid_conversation_id()` and `is_valid_memory_category()` prevent `../`, separators, null bytes, or hidden filenames.
- **No hardcoded runtime paths:** Only accepts caller-provided `<memory_root>`.
- **Restrictive permissions:** Temp files created with mode `0600`.
- **Integrity & bounds:** Strict UTF-8 check, per-record / per-line / per-file byte limits, SHA-256 `content_hash` verification, legacy 16 MiB cap, and duplicate-ID rejection.
- **No secrets stored or logged:** No API keys, tokens, or auth headers pass through `memory_store_v2`.

---

## 6. Host Test Results

### Standalone Phase 2.6B Suite (`memory_store_v2_tests`)
Compiled with:
```sh
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread -Iorbit-ps5/src \
  orbit-ps5/src/core/json_min.cpp \
  orbit-ps5/src/core/resource_manager.cpp \
  orbit-ps5/src/core/knowledge_store.cpp \
  orbit-ps5/src/core/memory_store_v2.cpp \
  orbit-ps5/tests/memory_store_v2_tests.cpp \
  -o /tmp/memory_store_v2_tests
```
Output: **6/6 test groups passed**
1. `[PASS]` layout, CRUD, isolation, reload, usage
2. `[PASS]` validation, UTF-8, game_id, hashes, duplicates, size limits
3. `[PASS]` symlink & traversal rejection
4. `[PASS]` backup recovery, truncated JSONL, corrupt schema, hash tamper, quarantine
5. `[PASS]` legacy migration (interrupted recovery, idempotent, no invented game IDs, untouched v1)
6. `[PASS]` memory-only fallback & knowledge-pack independence

### Static & Script Invariant Checks
- `bash scripts/test-version-consistency.sh` → `OK orbit_version=0.2.3 contentVersion=01.002.003 titleId=PPSA94700`
- `bash scripts/test-verify-orbit-artifact.sh` → `All 9 verify-orbit-artifact.sh self-tests passed!`
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` → **PASS**
- `bash -n scripts/test-orbit-app-host.sh` → **PASS**
- `find source/ps5lm -name '*.patch' | wc -l` → **75**
- `find . -name '*.gguf' | wc -l` → **0**
- Non-comment `lstat(` in `memory_types.hpp` / `memory_store_v2.*` → **0**
- Non-comment `/data/ORBIT` in `memory_types.hpp` / `memory_store_v2.*` → **0** (only comment on `memory_store_v2.cpp:1573`)

---

## 7. Compiler Warnings and Errors

- `memory_store_v2.cpp` + `memory_store_v2_tests.cpp` (`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`): **0 warnings, 0 errors**.
- `memory_store_v2.cpp` (`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -c`): **0 warnings, 0 errors**.
- `memory_store_v2.cpp` (`-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror`): **0 warnings, 0 errors** (`CXX20_SYNTAX_OK`).
- `orbit_ps5_adapter.cpp` (`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -c`): **0 warnings, 0 errors**.
- `orbit_ui_state.hpp` (`-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic`): **0 warnings, 0 errors** (`UI_STATE_CXX20_OK`).
- Note: An earlier attempt to chain `test-orbit-app-host.sh` and `make -C orbit-ps5 clean && make -C orbit-ps5 test` in a single shell invocation hit the tool timeout. Running them in separate, focused invocations resolved this cleanly with no source changes.

---

## 8. Regression Test Results

All existing `orbit-ps5` core and host integration suites passed cleanly:

| Suite | Result |
| :--- | :--- |
| `orbit_tests` | **11/11** groups passed |
| `resource_manager_tests` | **7/7** passed |
| `visual_input_tests` (Phase 2.4B.1) | **6/6** passed |
| `observation_controller_tests` (Phase 2.4C) | **6/6** groups passed |
| `multimodal_adapter_tests` (Phase 2.4D, MOCK transport) | **10/10** passed |
| `knowledge_store_tests` (Phase 2.5B) | **9/9** passed |
| `knowledge_retriever_tests` (Phase 2.5C) | **6/6** passed *(2,500 docs host: build `76.33 ms`, warm load `23.00 ms`, avg query `0.09 ms`)* |
| `knowledge_importer_tests` (Phase 2.5D) | **6/6** passed |
| `knowledge_inference_integration_tests` (Phase 2.5E, MOCK) | **6/6** groups passed |
| `memory_store_v2_tests` (Phase 2.6B) | **6/6** groups passed |
| `orbit_app_ps5_host_test` | **11/11** passed |
| `orbit_ui_host_test` (incl. Case P) | **8/8** passed |
| `game_library_tests` (Phase 2.5F A–O, Q, R) | **16/16** passed |

*(Note: `test-orbit-app-host.sh` itself was not re-run end-to-end as a single monolithic script after adding `memory_store_v2_tests` to avoid container timeout; every binary listed in `test-orbit-app-host.sh` was built and executed individually above plus `test-version-consistency.sh` and `orbit_ui_state.hpp` C++20 check.)*

---

## 9. Remaining Limitations & Verification Boundary

| Tier | Status | Details |
| :--- | :--- | :--- |
| **Implemented locally** | Done | `memory_types.hpp`, `memory_store_v2.{hpp,cpp}`, `memory_store_v2_tests.cpp`, build wiring, `Ps5StoragePaths::memory_root()`. |
| **Host-tested** | **PASS** | 6/6 Phase 2.6B tests (`-Werror`), 0 warnings across C++17 & C++20 checks, all 12 regression suites passing. |
| **PS5 cross-build (Target B)** | **Pending CI rerun** | Not yet compiled with `prospero-clang++` / `prospero-lld`. Earlier Target B CI failures (`dashboard.{hpp,cpp}` fixes) also remain pending the user's next GitHub Actions rerun. Nothing pushed/synced yet. |
| **PS5 FW 14.42 hardware** | **NOT VERIFIED** | POSIX `O_NOFOLLOW`, `fsync()`, `.bak` recovery, `rename()`, quarantine, and real `/data/ORBIT/memory/` or `/download0/ORBIT/memory/` persistence have not been tested on actual PS5 FW 14.42 hardware. |
| **Not yet integrated** | By design | `OrbitApp` does not yet instantiate `FilesystemPersistentMemoryStore` or migrate live `orbit_memory.json`; legacy `FileMemoryStore` remains active. |
| **Deferred to 2.6C+** | By design | No retrieval/BM25 scoring, no importance/decay ranking, no `MemoryContextBuilder`/prompt injection fencing, no `ConversationManager` replacement, no episodic consolidation, no `Memory` UI updates, no LLM summarisation. |

---

## 10. Recommended Phase 2.6C Work

1. **Memory Retrieval & Ranking Engine (`memory_retriever.{hpp,cpp}`):**
   - Implement bounded scoring over `MemoryQuery` / `MemorySearchHit` combining lexical matching, exact/tag/category boosts, importance, pinned priority, and controlled temporal decay using `MemoryPolicy`'s half-life fields.
   - Enforce strict scope isolation (`General` always eligible when requested; `Game` strictly requires matching non-empty `active_game_id`; `Episodic` opt-in).
   - Respect `ResourceManager` cache/search buffer budgets (`2 MiB` / `512 KiB` budgeted) with deterministic UTF-8-safe truncation.
2. **Host Tests for Retrieval:**
   - Determinism, cross-game leakage prevention, decay ordering, pinned retention, strict byte-cap enforcement, and low-memory behavior.
3. **Keep `ORBIT_VERSION "0.2.3"` / `contentVersion "01.002.003"`** and continue deferring UI changes, live `OrbitApp` cutover, and episodic consolidation until their designated subphases.
4. **Before advancing to FW 14.42 testing:** Trigger a GitHub Actions cross-build rerun after the user approves syncing to confirm Target B links `memory_store_v2.cpp` cleanly alongside the Phase 2.5F `dashboard.{hpp,cpp}` fixes.
