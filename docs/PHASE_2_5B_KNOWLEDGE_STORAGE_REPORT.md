# Phase 2.5B — Knowledge Storage & Game Profiles Report

> **Status:** Implemented & Host-Tested (**0 warnings with `-Wall -Wextra -Wpedantic -Werror`**) · **PS5 Cross-Build: Pending Manual CI Rerun** · **PS5 FW 14.42 Hardware: NOT YET VERIFIED**  
> **Phase 2.5C Status:** **NOT STARTED** (no BM25 retrieval, no importer, no inference/prompt changes, no UI changes)  
> **Project Identity (unchanged):** `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`

---

## 1. Pre-Implementation Audit Notes (Differences vs. Phase 2.5A Report)

Direct inspection of the repository before writing code surfaced three concrete constraints:

1. **PS5 `lstat()` restriction (`source/ps5lm/PS5LM-main/ps5/app/fleet_worker.cpp:99`):** Real PS5 titles receive `EPERM` from `lstat()`. `FilesystemKnowledgeStore` therefore avoids `lstat()` completely and opens files/directories with `O_NOFOLLOW | O_NONBLOCK` (+ `O_DIRECTORY` when available) followed by `fstat()`, rejecting symlinks with `ELOOP` (`PathUnsafe`).
2. **PS5 atomic replacement (`source/ps5lm/PS5LM-main/ps5/app/settings.cpp:140–160`):** `settings.cpp` writes to `.tmp`, `fsync()`s, and calls `std::rename()`. Unlike `settings.cpp`'s in-place fallback, `FilesystemKnowledgeStore` **refuses to truncate or delete an existing valid file** if `rename()` fails — returning `IoError` and preserving prior valid data (with `.bak` rollback during multi-file updates).
3. **Scoped Phase 2.5B layout:** Per Phase 2.5B requirements, on-disk storage uses `registry.json` and `games/<game_id>/{manifest.json, entries.jsonl, metadata.json}` (no `index.bin` or `inbox/` yet — those belong to `2.5C` and `2.5D`).
4. **No existing SHA-256 or UTF-8 validator in `orbit-ps5/`:** A compact, zero-dependency FIPS 180-4 SHA-256 implementation and strict UTF-8 validator were added directly inside `knowledge_store.cpp`.

---

## 2. Implemented Components

| File | Purpose |
| :--- | :--- |
| `orbit-ps5/src/core/knowledge_types.hpp` | Pure C++17 data structures, conservative size caps, enums (`KnowledgeCategory`, `SpoilerLevel`, `KnowledgeStoreStatus`, `ManifestStatus`), `KnowledgeResult`, `KnowledgeEntry`, `KnowledgeEntryOffset`, `GameKnowledgeManifest`, `KnowledgeStorageMetadata`, `KnowledgeRegistry`, `KnowledgeReadOptions/Result`, `KnowledgeStorageUsage`, `KnowledgeHealthReport`, and validation declarations. |
| `orbit-ps5/src/core/knowledge_store.hpp` | Abstract `IKnowledgeStore` interface, `FilesystemKnowledgeStore` class, and `register_knowledge_cache_cleanup(ResourceManager&, IKnowledgeStore&)` helper. |
| `orbit-ps5/src/core/knowledge_store.cpp` | PS5-safe filesystem storage implementation: strict canonical `game_id` & `entry_id` validation, strict UTF-8 validation, pure C++17 SHA-256, `O_NOFOLLOW`+`fstat()` symlink/FIFO rejection, exclusive temp files + `fsync()` + `std::rename()` + `.bak` rollback, streaming bounded JSONL reads, direct byte-offset reads (`pread()`), atomic `registry.json` management, orphaned `.tmp` cleanup, health verification, storage usage reporting, and bounded pressure-aware cache eviction. |
| `orbit-ps5/src/core/resource_manager.{hpp,cpp}` | Extended `ModelBudget` with explicitly budgeted `knowledge_cache_bytes` and `knowledge_search_buffer_bytes` (included in `total_planned_bytes()` and logged with `(budgeted)` suffix in `diagnostics_report()`). |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.{hpp,cpp}` | Added `Ps5StoragePaths::knowledge_root() const` returning `<root>/knowledge` while keeping all existing config/memory/game-notes/capture/token paths unchanged. |
| `orbit-ps5/tests/knowledge_store_tests.cpp` | 9 host unit test groups covering all Phase 2.5B functional, security, failure-safety, and ResourceManager requirements. |
| `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh`, `source/ps5lm/PS5LM-main/scripts/build-app.sh` | Added `src/core/knowledge_store.cpp` and `knowledge_store_tests` (Target B only; Target A untouched). |

---

## 3. Storage Layout

Under `<data_root>/knowledge/` (`/data/ORBIT/knowledge/` when full storage is open, fallback `/download0/ORBIT/knowledge/` via `Ps5StoragePaths::knowledge_root()`):

```text
<data_root>/knowledge/
├── registry.json                    # Unique canonical game index (schema_version=1)
└── games/
    └── <canonical_game_id>/         # Strict ^[a-z0-9][a-z0-9_-]{0,63}$
        ├── manifest.json            # Game profile metadata, categories, tags, license, SHA-256, status
        ├── entries.jsonl            # One bounded JSON entry per line (<= 8 KiB/line, <= 4 KiB content)
        └── metadata.json            # Aggregate stats, health status, and compact byte-offset table
```

- Existing `orbit_config.json`, `orbit_memory.json`, and `orbit_game_notes.json` paths are **completely unchanged**.
- Nothing is stored under `/app0` (replaceable installation directory).

---

## 4. Data Safety, Bounds & Memory Budget Assumptions

### Enforced Bounds (Compile-Time Constants in `knowledge_types.hpp`)
- `game_id`: `^[a-z0-9][a-z0-9_-]{0,63}$` (validated before any filesystem call)
- `entry_id`: `^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$` (no `..`)
- `entry.content`: `<= 4,096` bytes valid UTF-8
- JSONL line: `<= 8,192` bytes (checked before `json::parse()`)
- Per-game entry cap: `10,000` entries / `32 MiB` `entries.jsonl`
- File caps: `manifest.json <= 64 KiB`, `registry.json <= 256 KiB`, `metadata.json <= 2 MiB`
- Read batch cap: default `64`, max `512` entries per `read_entries()` call

### Memory Budget Assumptions *(BUDGETED — NOT MEASURED on PS5 FW 14.42)*
- `kDefaultKnowledgeCacheBudgetBytes = 8 MiB (budgeted)` — cap for cached manifests + entry offset tables (`FilesystemKnowledgeStore` drops offset tables first, then trims manifests if over cap).
- `kDefaultKnowledgeSearchBufferBudgetBytes = 1 MiB (budgeted)` — reserved placeholder in `ModelBudget` for Phase 2.5C retrieval scratch allocations.
- `Elevated` pressure cleanup callback releases offset tables while retaining tiny manifests.
- `Critical` pressure cleanup callback clears all cached manifests/offset tables and suspends caching without interrupting active operations or touching on-disk data.
- Callbacks always execute **unlocked** outside `ResourceManager::mutex_` (`invoke_cleanups_unlocked()`).

---

## 5. Host Test & Build Verification Results

- **Strict compiler check (`g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`):** **PASS — 0 warnings** (`knowledge_store.cpp`, `resource_manager.cpp`, `json_min.cpp`, `knowledge_store_tests.cpp`).
- **C++20 header compatibility (`-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror`):** **PASS — 0 warnings** (`knowledge_store.hpp`, `orbit_ps5_adapter.hpp`).
- **Full host test suite (`make -C orbit-ps5 all && bash scripts/test-orbit-app-host.sh`):**
  - `orbit_tests`: **11/11 PASS**
  - `resource_manager_tests`: **7/7 PASS**
  - `visual_input_tests`: **6/6 PASS**
  - `observation_controller_tests`: **6/6 PASS**
  - `multimodal_adapter_tests`: **10/10 PASS** *(mock transport)*
  - `knowledge_store_tests`: **9/9 PASS** *(SHA-256 vectors, canonical `game_id` & traversal rejection, UTF-8, registration/duplicate/manifest roundtrip/layout, JSONL bounded paginated reads & byte-offset lookup, corrupt/truncated/size limits/rollback preservation, orphaned temp cleanup & `remove_game`, symlink rejection, `ResourceManager` budget/pressure eviction/reentrancy)*
  - `orbit_app_ps5_host_test`: **10/10 PASS** *(includes `Ps5StoragePaths::knowledge_root()` check)*
  - `orbit_ui_host_test`: **6/6 PASS**
  - `test-version-consistency.sh`: **OK** (`0.2.2 / 01.002.002 / PPSA94700`)
- **`bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`:** **PASS**.
- **PS5 Cross-Build (GitHub Actions Target B):** **Pending manual CI rerun** (`workflow_dispatch:`).
- **PS5 FW 14.42 Hardware Validation:** **NOT YET VERIFIED** (host tests do not establish console filesystem or runtime validation).

---

## 6. Known Limitations & Unresolved Items

1. `metadata.json` stores compact offset arrays as JSON (sufficient up to 10k entries within `2 MiB`, though Phase 2.5C may pair it with a compact binary inverted index).
2. `store_entries()` currently writes the full entry batch atomically rather than supporting incremental single-entry append; sufficient for Phase 2.5B/2.5D pack installs.
3. `FilesystemKnowledgeStore` has not yet been tested on real PS5 FW 14.42 storage (specifically verifying `rename()` overwrite behavior and `O_DIRECTORY | O_NOFOLLOW` behavior on `/data/ORBIT/` and `/download0/ORBIT/`).
4. CMake (`CMakeLists.txt`) was updated but not executed locally (`cmake` absent in this container).
5. `knowledge_store.cpp` is linked into Target B in `build-app.sh` and ready to be wired into `OrbitApp` during Phase 2.5E (not wired into `OrbitApp` or inference yet).

---

## 7. Remaining Work for Phase 2.5C

**Phase 2.5C — Retrieval Engine (NOT STARTED):**
- Define `IKnowledgeRetriever` interface.
- Implement deterministic tokenizer, static stop-word filter, and lightweight stemmer.
- Build compact per-game inverted token index (`index.bin`) using tracked byte offsets from `metadata.json` for on-demand bounded chunk reads.
- Implement BM25 lexical scoring with title/tag/category boosts, spoiler-level filtering, hard `game_id` isolation, and bounded character/token context selection.
- Add retrieval accuracy, spoiler-filter, cross-game isolation, and latency/memory host tests.
