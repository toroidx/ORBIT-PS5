# ORBIT — Phase 2.5D Knowledge Import & Validation Report

**Repository:** `toroidx/ORBIT-PS5` (`main`)  
**Phase:** 2.5D — Knowledge Import and Validation  
**Application Identity (unchanged):** `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Status:** **Implemented and Host-Tested** *(0 warnings under `-Wall -Wextra -Wpedantic -Werror`, C++17 & C++20 header syntax)*  
**PS5 Cross-Build:** **Pending manual CI rerun** *(Target A `PPSA99575` and all 75 PS5LM patches untouched)*  
**PS5 FW 14.42 Hardware Verification:** **NOT YET VERIFIED**  
**Phase 2.5E Status:** **NOT STARTED**

---

## 1. Scope & Files

Phase 2.5D implements a secure, offline-first knowledge importer integrating cleanly with existing `IKnowledgeStore`, `IKnowledgeRetriever`, `GameKnowledgeManifest`, `KnowledgeEntry`, `ResourceManager`, and `Ps5StoragePaths`:

| File | Role |
| :--- | :--- |
| `orbit-ps5/src/core/knowledge_importer.hpp` | Defines `IKnowledgeImporter`, `KnowledgeImporter`, `KnowledgeImportFormat`, `KnowledgeImportStage`, `KnowledgeImportErrorCode`, `KnowledgeImportError`, `KnowledgeImportProgress`, `KnowledgeImportLimits`, `KnowledgeImportRequest`, `KnowledgeImportResult`, and `make_deterministic_chunk_id()`. |
| `orbit-ps5/src/core/knowledge_importer.cpp` | Implements strict path/symlink checks (`O_NOFOLLOW`+`fstat`), streaming SHA-256, JSON pack parser, streaming JSONL parser, deterministic UTF-8-safe Markdown/plain-text chunker, staging writer with RAII cleanup, `ResourceManager` pressure checks, cooperative cancellation, atomic commit delegation, and post-commit index invalidation. |
| `orbit-ps5/src/core/knowledge_store.{hpp,cpp}` | Added defaulted `update_manifest()` and streaming rollback-safe `commit_staged_pack()` virtual methods on `IKnowledgeStore` / `FilesystemKnowledgeStore` (64 KiB streaming copy + SHA-256 + offset verification + `.bak` rollback). Existing `store_entries()` API unchanged. |
| `orbit-ps5/src/core/knowledge_retriever.{hpp,cpp}` | Added `index_stale` on `KnowledgeRetrieverStatus` and defaulted `mark_index_stale(game_id)` on `IKnowledgeRetriever` / `Bm25KnowledgeRetriever` (releases resident index and marks stale without deleting on-disk index files or rebuilding eagerly). |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.{hpp,cpp}` | Added `Ps5StoragePaths::knowledge_inbox_dir()` returning `<root>/knowledge/inbox`. |
| `orbit-ps5/tests/knowledge_importer_tests.cpp` | 6 comprehensive host test groups covering formats, chunking, strict validation/security, rollback/index invalidation, cancellation/pressure, and 2,000-entry streaming imports. |
| `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh`, `source/ps5lm/PS5LM-main/scripts/build-app.sh` | Wired `knowledge_importer.cpp` and `knowledge_importer_tests` (Target B only; Target A untouched). |

**Explicitly excluded:** No SQLite/FTS5, no embeddings/extra model, no system prompt changes, no `ConversationManager` changes, no inference integration, no new UI pages, and no second network server.

---

## 2. Supported Import Formats

1. **Structured JSON Knowledge Pack (`.json`):**
   ```json
   {
     "schema_version": 1,
     "game_id": "elden-ring",
     "display_name": "Elden Ring",
     "platform": "PS5",
     "content_version": "1.0.0",
     "description": "Optional short description",
     "source": "User notes",
     "license": "CC0-1.0",
     "categories": ["boss", "item"],
     "tags": ["souls", "ps5"],
     "expected_entries_sha256": "<optional 64-hex SHA-256>",
     "entries": [
       {
         "id": "boss-margit",
         "title": "Margit the Fell Omen",
         "content": "...",
         "category": "boss",
         "tags": ["limgrave"],
         "spoiler_level": "none",
         "source": "Boss Notes §1",
         "content_hash": "<optional 64-hex SHA-256>"
       }
     ]
   }
   ```
   `spoiler_level` accepts `"none"`/`"mid"`/`"late"` or integers `0`/`1`/`2`.
2. **Streaming JSONL (`.jsonl` / `.ndjson`):** One bounded `KnowledgeEntry` JSON object per line (blank lines skipped). Manifest metadata supplied via `KnowledgeImportRequest`.
3. **Markdown (`.md` / `.markdown`) & Plain Text (`.txt` / `.text`):** Streaming UTF-8 text chunked deterministically with heading hierarchy tracking, paragraph boundary preference, and source filename/section attribution.

No arbitrary/binary document formats are parsed.

---

## 3. Markdown Chunking & Deterministic Entry IDs

- Tracks Markdown ATX headings (`#` through `######`) as a section path (e.g., `"Exploration Guide > Combat Tips > Parrying"`). Lines starting with `#` inside fenced code blocks (`` ``` `` or `~~~`) are ignored as headings.
- Prefers paragraph boundaries (blank lines). When a paragraph exceeds `max_chunk_bytes` (default `1,024`, validated against `[min_chunk_bytes, max_entry_content_bytes]`), splits prefer newline, sentence (`. `/`! `/`? `), then whitespace boundaries, and fall back to strict **UTF-8 code-point boundaries** so multi-byte sequences are never torn.
- Zero content is silently dropped.
- Source attribution is preserved as `"<basename> — <section path>"` (capped safely at `kMaxSourceLength`).
- Deterministic IDs via `make_deterministic_chunk_id()`: `<sanitized_stem>-<4-digit_chunk_num>-<first_8_hex_sha256(stem + "\n" + section + "\n" + content)>`, guaranteeing uniqueness within the game and identical IDs across repeated imports of the same file.

---

## 4. Import Process, Transaction & Rollback

```text
Input pack
  -> Path & symlink checks (O_NOFOLLOW + fstat; optional allowed_root_dir confinement)
  -> Format detection, size cap, & Elevated/Critical pressure check
  -> Manifest validation
  -> Streaming parse & strict field/UTF-8 validation -> <knowledge_root>/inbox/.staging_<pid>_<seq>/entries.jsonl
  -> Duplicate ID detection, line/output caps, entries SHA-256 & optional expected_entries_sha256 check
  -> Duplicate game_id policy check (allow_update=false rejects with DuplicateGame)
  -> [if validate_only] RAII cleanup staging dir & return
  -> IKnowledgeStore::commit_staged_pack() (64 KiB streaming copy + SHA-256 + offset verification + .bak rollback)
  -> RAII cleanup staging dir
  -> IKnowledgeRetriever::mark_index_stale(game_id) (ONLY after commit succeeded)
```

- Existing valid game directories are never deleted before a replacement is ready.
- `commit_staged_pack()` stages `entries.jsonl`, `manifest.json`, and `metadata.json` temp files (`fsync()`ed), streams `.bak` backups of existing live files using a 64 KiB buffer, renames in sequence, updates `registry.json`, and rolls back all committed files from `.bak` (or removes newly created files if `!exists`) on any failure.
- Failed validation, cancellation, memory-pressure abort, or commit failure **never** calls `mark_index_stale()`, leaving both the existing knowledge pack and existing retrieval index usable.

---

## 5. Validation Rules, Security & Resource Limits

| Limit / Rule | Default | Enforcement |
| :--- | :---: | :--- |
| `max_pack_file_bytes` | `16 MiB` | Streaming JSONL / MD / TXT pre-read & read cap |
| `max_json_pack_bytes` | `4 MiB` | Monolithic `.json` AST cap (protects PS5 flexible RAM) |
| `max_jsonl_line_bytes` | `8 KiB` | Enforced before calling `json::parse()` |
| `max_entry_content_bytes` | `4 KiB` | Valid UTF-8 content cap per entry |
| `max_entries` | `10,000` | Per-game entry count cap |
| `max_entries_output_bytes` | `32 MiB` | Staged canonical `entries.jsonl` cap |
| `max_parse_buffer_bytes` | `64 KiB` | Bounded streaming read/copy buffer |
| `min_chunk_bytes` / `default_chunk_bytes` | `64 B` / `1,024 B` | Markdown/plain-text chunking bounds |
| Path & symlink defense | Strict | Rejects `..`, `\`, `\0`, `allowed_root_dir` escapes, non-regular files, and symlinks (`O_NOFOLLOW` + `fstat()`, no `lstat()`) |
| Malformed data policy | Strict reject | Invalid UTF-8, disallowed control chars, bad categories/spoilers, duplicate IDs, bad hashes, truncated JSON/JSONL are rejected — never silently mutated |
| Untrusted data posture | Enforced | Imported content is stored as inert data; never elevated to system instructions |

### `ResourceManager` Integration
- **`Critical` pressure:** Aborts safely before commit, deletes staging dir, returns `aborted_memory_pressure = true` (`MemoryPressure`).
- **`Elevated` pressure:** Caps text `max_chunk_bytes` to `512 B` and defers monolithic JSON packs `> 512 KiB` while allowing bounded streaming JSONL imports.
- **`is_import_active()`:** Exposed so future background indexing can yield priority to user-facing imports.
- **Cooperative cancellation:** `cancel_active_import()` or `request.cancel_flag` aborts safely at chunk/line/stage checkpoints and cleans up temp files via `ScopedTempDir` RAII.

---

## 6. Import Sources

Designed to accept files from:
- `Ps5StoragePaths::knowledge_inbox_dir()` (`<root>/knowledge/inbox`, i.e., `/data/ORBIT/knowledge/inbox/` on PS5 or `/download0/ORBIT/knowledge/inbox/` fallback)
- Local file transfer (e.g., existing `ftpsrv` / USB copy into inbox)
- Future native UI import flow (Phase 2.5F)

No new network server was added.

---

## 7. Verification Results

- **Strict Compiler Checks (`-Wall -Wextra -Wpedantic -Werror`):**
  - C++17 compile of `knowledge_store.cpp`, `knowledge_retriever.cpp`, `knowledge_importer.cpp`, `knowledge_importer_tests.cpp`, and `orbit_ps5_adapter.cpp`: **0 warnings, 0 errors**.
  - C++20 `-fsyntax-only` header check including `core/knowledge_importer.hpp` and `orbit_ps5_adapter.hpp`: **0 warnings, 0 errors**.
- **Full Regression Suite (`bash scripts/test-orbit-app-host.sh` + `bash -n build-app.sh` + standalone `knowledge_importer_tests`):**
  - `orbit_tests`: **11/11** passed
  - `resource_manager_tests`: **7/7** passed
  - `visual_input_tests`: **6/6** passed
  - `observation_controller_tests`: **6/6** passed
  - `multimodal_adapter_tests`: **10/10** passed (mock transport)
  - `knowledge_store_tests`: **9/9** passed
  - `knowledge_retriever_tests`: **6/6** passed (`[PERF host 2500 docs] build=54.99ms warm_load=21.48ms avg_query=0.05ms index_dat=531.11KiB est_ram=1769.55KiB terms=2527`)
  - `knowledge_importer_tests`: **6/6** passed (valid JSON/validate-only/SHA-256/duplicate game, JSONL/MD/TXT chunking & deterministic IDs, validation/traversal/symlink rejections, rollback preservation & selective index invalidation, cancellation & `ResourceManager` pressure, 2,000-entry streaming JSONL import & update)
  - `orbit_app_ps5_host_test`: **10/10** passed
  - `orbit_ui_host_test`: **6/6** passed
  - `test-version-consistency.sh`: **OK** (`orbit_version=0.2.2`, `contentVersion=01.002.002`, `titleId=PPSA94700`)
  - `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **OK**
- **PS5 Cross-Build (`prospero-clang++`):** **Pending manual CI rerun** (unavailable in this container).
- **PS5 FW 14.42 Hardware Verification:** **NOT YET VERIFIED** for Phases 2.5B, 2.5C, or 2.5D.

---

## 8. Unresolved Issues & Remaining Work for Phase 2.5E

1. **Unverified on PS5 FW 14.42 hardware:** Real PS5 cross-build, `fsync()`/`rename()` latency, and `O_NOFOLLOW | O_DIRECTORY` behavior under `/data/ORBIT/knowledge/inbox/` remain untested on console.
2. **No standalone `json::parse` streaming parser:** Monolithic `.json` packs are capped at `4 MiB` by default to protect PS5 flexible memory; large packs up to `16 MiB` should use streaming `.jsonl`.
3. **Optional `cover.png` import** is deferred to Phase 2.5F UI integration.
4. **Phase 2.5E — Inference Integration (NOT STARTED):** Wire `KnowledgeStore`/`KnowledgeRetriever`/`KnowledgeImporter` into `OrbitApp`, fenced trailing user-turn reference injection preserving `0104-sys-cache-mtmd` KV prefix cache, lightweight citation tracking outside `ConversationManager` history, and `OfflineFallbackProvider` recall mode.
