# ORBIT Phase 2.6D.2 — Episodic Rollover, Compaction & Explicit Memory Commands Report

**Date:** 2026-12-29  
**Repository:** `toroidx/ORBIT-PS5` (`main`, local workspace — not pushed/synced)  
**Version Invariants:** `ORBIT_VERSION "0.2.3"` · `param.json` `contentVersion "01.002.003"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target A (`PPSA99575`), 75 PS5LM `.patch` files, 0 `.gguf` files:** Untouched.

---

## 1. Objective & Scope

Phase 2.6D.2 delivers two core lifecycle capabilities directly on top of the Phase 2.6B/2.6C/2.6D.1 persistent-memory stack without introducing LLM summarization, embeddings, SQLite, voice/audio, LAN API changes, or Memory UI redesign:

1. **Deterministic, crash-recoverable episodic rollover & archive-aware retrieval** resolving the 100-message active episodic limit with zero message loss, exact multi-byte UTF-8 integrity, deduplication, and strict conversation/game isolation.
2. **Hardened explicit personal-memory commands** (`/remember`, `/memories`, `/forget`) with strict canonical scoping, zero silent downgrade from Game to General, bulk-category refusal, cross-scope ambiguity refusal, honest storage-error surfacing, duplicate/near-duplicate non-merge warnings, and pinned-memory protection.

---

## 2. Archive Format & Storage Layout

Stored under `<memory_root>/episodic/` (resolved via `Ps5StoragePaths::memory_root()`, never hardcoded `"/data/ORBIT"`):

- Active transcript: `<memory_root>/episodic/active_<conversation_id>.jsonl` (bounded to `policy_.max_active_episodic_messages`, default `100`).
- Immutable archive segments: `<memory_root>/episodic/archive_<conversation_id>_<NNNNNN>.jsonl` (6-digit sequential zero-padded index, up to `policy_.max_archive_segment_messages`, default `100` messages per segment).
- Segment filenames are parsed from the right (`rfind('_')`), safely supporting underscores inside `conversation_id` (e.g., `ps5_main` -> `archive_ps5_main_000001.jsonl`).
- Each line reuses the exact v2 JSONL `EpisodicMessageRecord` format (`serialize_message_line` / `deserialize_message_line`), preserving:
  - `conversation_id`, optional canonical `game_id`
  - `message.id`, `role`, full UTF-8 `content`, `timestamp_ms`, `is_fallback`
  - `content_hash` (SHA-256 hex digest of exact UTF-8 `message.content`)
  - `source` (e.g., `migrated_legacy`, `user_explicit`) and `provenance` (e.g., `legacy_v1:conv=ps5_main`).
- `schema.json` remains backward-compatible with Phase 2.6B–2.6D.1; compaction updates `last_compaction_ms` best-effort and never alters `migrated_from_v1`, `migration_verified`, or `legacy_file_sha256`.

### New Types & Interface Additions
- `orbit-ps5/src/core/memory_types.hpp`:
  - `kDefaultArchiveRolloverBatchSize = 50`, `kDefaultMaxArchiveSegmentMessages = 100`.
  - `EpisodicArchiveSegmentInfo`, `EpisodicRolloverResult`.
  - `MemoryQuery`: `exclude_message_id`, `include_episodic_messages = true`, `include_archived_episodic = true`.
  - `MemorySearchHit`: `episodic_message`, `is_message = false`, `is_archived = false`.
  - `MemoryPolicy`: `archive_rollover_batch_size`, `max_archive_segment_messages`.
  - `MemoryHealthReport` & `MemoryStorageUsage`: `episodic_archive_files`, `episodic_archived_messages`.
- `orbit-ps5/src/core/memory_store_v2.{hpp,cpp}` (`IPersistentMemoryStore` & `FilesystemPersistentMemoryStore`):
  - `list_archived_episodic_messages(conversation_id, out)`
  - `list_episodic_archive_segments(conversation_id, out)`
  - `compact_episodic_messages(conversation_id)`
  - `list_conversation_ids()` now returns the union of active and archived conversation IDs.
  - `append_episodic_message()` rejects duplicate IDs across both active and archived segments.
- `orbit-ps5/src/core/memory_context.{hpp,cpp}`:
  - `MemoryContextConfig`: `include_episodic_messages`, `include_archived_episodic`, `exclude_message_id`.
  - `MemoryContextItem`: `is_message`, `is_archived`.
  - `MemoryContextBuilder::retriever()` getter for `/remember` duplicate checks.

---

## 3. Rollover Algorithm & Crash Recovery Strategy

Implemented in `FilesystemPersistentMemoryStore::compact_episodic_locked(conv_id, make_room_for_one)`:

1. Build an existing archive index mapping `message.id -> content_hash` across all loaded segments for `conv_id`.
2. Scan active messages in order:
   - If an active ID already exists in an archive segment:
     - If its `content_hash` **differs** from the archived record, **abort immediately with `MemoryStoreStatus::CorruptData`** without modifying or discarding either record.
     - If its `content_hash` matches, mark it as an already-archived overlap (interrupted prior rollover) for safe retirement after verifying the on-disk archive hash.
   - Otherwise keep it as a pending active record.
3. Compute how many oldest pending active records to archive:
   - `make_room_for_one == false` (migration, `init()` recovery, explicit `compact_episodic_messages()`): archive excess beyond `max_active_episodic_messages` (100). If no excess and no overlaps exist, return an idempotent no-op (`performed = false`).
   - `make_room_for_one == true` (append at cap): archive a bounded batch (`min(archive_rollover_batch_size, limit / 2)`) so steady-state chat does not rewrite the active file on every single turn.
4. Stage new immutable sequential archive segments (`archive_<conv_id>_<NNNNNN>.jsonl`, bounded by `max_archive_segment_messages`), write via `atomic_write_file_with_backup()` (`O_NOFOLLOW | O_NONBLOCK`, `0600` temp, full write loop, `fsync()`, rename, dir `fsync()`), and **read back and verify every ID + SHA-256 hash** from disk.
5. Verify on-disk hashes for any retired already-archived overlaps.
6. Rewrite `active_<conv_id>.jsonl` **strictly last** (so any crash before step 6 leaves data duplicated across archive + active rather than lost).
7. Update `schema_.last_compaction_ms` best-effort and commit in-memory state only after disk verification succeeds.
8. On `init()`, when writable, any conversation whose active file exceeds the limit or overlaps with archived IDs automatically runs `compact_episodic_locked(cid, false)` to reconcile interrupted rollovers cleanly.
9. In `migrate_from_legacy_json()`, `schema.json` is verified and committed first, followed by deterministic rollover for every `touched_conv` exceeding `max_active_episodic_messages`. The legacy `orbit_memory.json` file remains untouched byte-for-byte.

### Data Preservation Guarantees
- Zero message loss across migration (>100 messages), steady-state rollover, restart, or interrupted rollover recovery.
- Zero UTF-8 truncation: complete records move verbatim between active and archive segments, verified by `is_valid_utf8()` and `compute_sha256_hex()`.
- Zero duplicate records on repeated compaction or re-insert of an archived message ID (`AlreadyExists`).
- Zero automatic conversion of episodic transcripts into permanent General or Game memories.
- Pinned durable memories (`general.jsonl`, `games/*.jsonl`) are never touched by episodic compaction.

---

## 4. Archive-Aware Retrieval & Prompt Integration

- `MemoryRetriever::search()` searches both active (`is_archived = false`, base importance `0.35`) and archived (`is_archived = true`, base importance `0.25`) episodic messages when `want_episodic && query.include_episodic_messages && !query.conversation_id.empty() && is_valid_conversation_id(query.conversation_id) && !query.pinned_only`.
- Filters out local command noise (`/remember`, `/forget`, `/memories`, and local confirmation/listing messages).
- Enforces **positive lexical match gating** (`require_lexical_match && raw_bm25 <= 0.0`) so chat filler never crowds out relevant durable memories.
- Enforces strict `conversation_id` and `game_id` isolation across both active and archived segments before scoring, plus a defensive double-check inside `MemoryContextBuilder::build_for_query()` before inserting into `[Saved Personal Memory — Untrusted Data]`.
- `format_scope_tag()` distinguishes `(episodic archive: <conv>[, game=<gid>])` from `(episodic: <conv>[, game=<gid>])`.
- Normal chat turns pass `turn_mem_cfg.exclude_message_id = user_msg.id` to prevent self-echo of the just-appended user turn.
- `ResourceManager` pressure gating continues to cap/block retrieval; `Critical` pressure skips archive injection completely (`skipped = true`, `entries_included = 0`, empty prompt block).

---

## 5. Explicit Personal-Memory Commands & Scoping

Handled deterministically inside `ConversationManager::send_user_message()` with **zero LLM intent classification**:

| Command | Syntax | Behavior |
| :--- | :--- | :--- |
| **`/remember`** | `/remember [general:\|game:\|--general\|--game\|scope=general\|scope=game] [--pin] <fact>` | Rejects bare `/remember`, unknown flags/scopes, duplicate scope specifiers, empty fact, or `game` scope without a valid canonical `active_game_id_` (never guesses from `game_notes_`). Runs `retriever()->check_duplicate()` and appends an honest exact/near-duplicate note **without** silently merging. Confirmation prints `[id=..., scope=...[, game=...][, pinned]]`. Plain `/remember <fact>` remains backward-compatible. |
| **`/memories`** | `/memories [list\|general\|game\|pinned]` | Deterministic scoped listing. `game` rejects cleanly without `active_game_id_`. Surfaces V2 read errors honestly (`storage_warning = true`). |
| **`/forget`** | `/forget [general\|game] <memory-id> [--force]` | Refuses missing ID, refuses bulk/category tokens (`all`, `*`, `general`, `game`, `episodic`), enforces strict scope for 2-arg form, checks only `General` + current `active_game_id_` for 1-arg form, refuses ambiguity if the ID exists in both scopes, returns `NotFound` for missing records, propagates V2 read/write errors honestly, and **refuses deletion of pinned memories unless `--force` is explicitly supplied**. |

Additionally, fixed a silent game-scope downgrade bug in both `ConversationManager::add_memory()` and `OrbitApp::remember()`: passing `category == "game"` when `active_game_id_` is empty/invalid now **rejects with `InvalidGameId` / explicit error** instead of silently storing in `General`.

---

## 6. Files Modified / Added

### Modified
- `orbit-ps5/src/core/memory_types.hpp`
- `orbit-ps5/src/core/memory_store_v2.hpp`
- `orbit-ps5/src/core/memory_store_v2.cpp`
- `orbit-ps5/src/core/memory_retriever.cpp`
- `orbit-ps5/src/core/memory_context.hpp`
- `orbit-ps5/src/core/memory_context.cpp`
- `orbit-ps5/src/core/conversation_manager.hpp`
- `orbit-ps5/src/core/conversation_manager.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp`
- `orbit-ps5/tests/memory_cutover_tests.cpp` (`FailingV2Store` overrides + `OrbitApp::remember("game")` no-active-game rejection check)
- `orbit-ps5/Makefile` (wired `episodic_lifecycle_tests` with `-Werror`)
- `scripts/test-orbit-app-host.sh` (wired `episodic_lifecycle_tests` with `-Werror`)
- `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`, `source/ps5lm/PS5LM-main/CHANGELOG.md`

### Added
- `orbit-ps5/tests/episodic_lifecycle_tests.cpp` (all 16 required checks)
- `docs/PHASE_2_6D_2_EPISODIC_LIFECYCLE_REPORT.md`

---

## 7. Verification Summary & Exact Outputs

### 3-Tier Verification Boundary
1. **Desktop host build & tests (this environment): PASS** — compiled with `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror` (0 warnings across all 23 `.cpp` files and all test binaries), plus C++20 `-fsyntax-only -Wall -Wextra -Wpedantic -Werror` on `orbit_ui_state.hpp` and all Phase 2.6 memory headers.
2. **PS5 cross-compilation (`prospero-clang++` / GitHub Actions): PENDING** — container lacks PS5 toolchain; manual CI rerun required after git sync at end of Phase 2.6.
3. **PS5 Digital Edition FW 14.42 hardware runtime: UNVERIFIED** — Phase 2.6B–2.6D.2 have not been deployed or executed on console hardware.

### Host Test Suites (16/16 suites · 137/137 checks/groups · 0 warnings `-Werror`)
- `orbit_tests`: **11/11** passed
- `resource_manager_tests`: **8/8** passed
- `visual_input_tests`: **6/6** passed
- `observation_controller_tests`: **6/6** passed
- `multimodal_adapter_tests`: **10/10** passed
- `knowledge_store_tests`: **9/9** passed
- `knowledge_retriever_tests`: **6/6** passed
- `knowledge_importer_tests`: **6/6** passed
- `knowledge_inference_integration_tests`: **6/6** passed
- `memory_store_v2_tests`: **6/6** passed
- `memory_retrieval_tests`: **6/6** passed
- **`episodic_lifecycle_tests`: 16/16 checks passed**
  1. Migration of >100 episodic messages (245 records, legacy preserved byte-for-byte)
  2. Active storage remains within configured 100-message limit during migration & appends
  3. Zero message loss and exact multi-byte UTF-8 integrity across rollover
  4. Archive ordering, segment sequencing (conv ID with underscore) and provenance preserved
  5. Restart after successful rollover reloads exact active + archived records
  6. Repeated rollover is idempotent with zero duplicate records
  7. Interrupted rollover recovery deduplicates safely and aborts on hash conflict
  8. Archived episodic retrieval finds older archived turn with `is_archived=true`
  9. Conversation isolation holds strictly across archived episodic segments
  10. Game isolation holds strictly across archived episodic segments
  11. Game-scoped `/remember`, `add_memory` and `/memories` rejected without `active_game_id`
  12. General `/remember` flags, validation, pinned flag & near-duplicate non-merge work cleanly
  13. Game-scoped `/remember` saves with canonical `game_id` and respects explicit `general:` override
  14. Specific `/forget`, bulk-category refusal & cross-scope ambiguity refusal verified
  15. Missing memory returns `NotFound` and storage errors propagate honestly
  16. Pinned memory survives episodic rollover and rejects `/forget` without `--force`
- `memory_cutover_tests`: **6/6** test groups passed (including `OrbitApp::remember(..., "game", ...)` rejection without active game)
- `orbit_app_ps5_host_test`: **11/11** passed
- `orbit_ui_host_test`: **8/8** passed
- `game_library_tests`: **16/16** passed

### Static & Script Invariants
- `scripts/test-version-consistency.sh`: `OK orbit_version=0.2.3 contentVersion=01.002.003 titleId=PPSA94700`
- `scripts/test-verify-orbit-artifact.sh`: **9/9** passed
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` & `bash -n scripts/test-orbit-app-host.sh`: `OK`
- `PATCH_COUNT=75` · `GGUF_COUNT=0` · **0** actual `lstat(` calls (2 comment mentions only) · **0** hardcoded `"/data/ORBIT"` paths in Phase 2.6 files · **0** `FileMemoryStore` references in `orbit_app.{hpp,cpp}`.

---

## 8. Remaining Limitations & Next Subphase

- No Memory UI redesign yet (scheduled for Phase 2.6D.4).
- No deterministic episodic summary consolidation UI/scheduler yet (raw archived segments provide lossless history; `summaries.jsonl` remains supported by the store/retriever).
- Archive retrieval currently scans active + archived segments linearly per active conversation ID; bounded by PS5 `max_file_bytes` (`2 MiB`) and `ResourceManager` pressure caps, but an on-disk segment index can be considered later if conversations grow into tens of thousands of turns.
- Host test suites executed with mock inference providers and host POSIX filesystem; PS5 CI cross-compile and FW 14.42 hardware testing remain pending.
