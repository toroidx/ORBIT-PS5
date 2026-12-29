# ORBIT — Phase 2.5C Offline Knowledge Retrieval Engine Report

**Repository:** `toroidx/ORBIT-PS5` (`main`)  
**Phase:** 2.5C — Offline Knowledge Retrieval Engine (BM25 + Compact Inverted Index)  
**Application Identity (unchanged):** `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Status:** **Implemented and Host-Tested** *(0 warnings under `-Wall -Wextra -Wpedantic -Werror`, C++17 & C++20 header syntax)*  
**PS5 Cross-Build:** **Pending manual CI rerun** *(Target A `PPSA99575` and all 75 PS5LM patches untouched)*  
**PS5 FW 14.42 Hardware Verification:** **NOT YET VERIFIED**  
**Phase 2.5D Status:** **NOT STARTED**

---

## 1. Scope & Non-Goals

Phase 2.5C delivers an entirely offline, zero-dependency lexical retrieval engine built on top of Phase 2.5B's `IKnowledgeStore`:

- **Included:** `IKnowledgeRetriever`, `Bm25KnowledgeRetriever`, deterministic UTF-8-safe tokenizer, BM25 + transparent field/entity/tag/category boosts, strict `game_id` isolation, strict spoiler filtering before returning hits, bounded context-byte capping, persistent `"ORBX"` v1 binary inverted index (`index.dat` + `index.meta.json`) with CRC-32/SHA-256 verification and atomic rebuild recovery, `ResourceManager` pressure eviction hook + low-memory streaming scan fallback, unit/safety/scale host tests, and build script wiring.
- **Explicitly Excluded:** No SQLite/FTS5, no embeddings/vector DB, no extra inference server, no GGUF files, no changes to `personality.{hpp,cpp}`, `conversation_manager.{hpp,cpp}`, `orbit_app.{hpp,cpp}`, `dashboard.{hpp,cpp}`, inference pipeline, importer, or UI.

---

## 2. Architecture & Files

| File | Role |
| :--- | :--- |
| `orbit-ps5/src/core/knowledge_store.hpp` | Added defaulted `virtual std::string knowledge_root() const` on `IKnowledgeStore` and override on `FilesystemKnowledgeStore` so the retriever resolves `<knowledge_root>/games/<game_id>/index.{dat,meta.json}` without duplicating storage logic. |
| `orbit-ps5/src/core/knowledge_retriever.hpp` | Defines `Bm25Config`, `KnowledgeSearchOptions`, `KnowledgeSearchHit`, `KnowledgeSearchResult`, `KnowledgeRetrieverStatus`, `tokenize_knowledge_text()`, `normalize_knowledge_phrase()`, `IKnowledgeRetriever`, `Bm25KnowledgeRetriever`, and `register_knowledge_retriever_cleanup()`. |
| `orbit-ps5/src/core/knowledge_retriever.cpp` | Implements tokenizer, compact inverted index, BM25 scorer, `"ORBX"` v1 binary persistence & atomic recovery, `ResourceManager` pressure eviction, and streaming low-memory scan fallback. |
| `orbit-ps5/tests/knowledge_retriever_tests.cpp` | 6 host test groups covering tokenizer, BM25 ranking/boosts/filters/determinism, game isolation/single active index, persistence/stale/corrupt recovery, `ResourceManager` pressure/reentrancy/low-memory fallback, and a 2,500-document scale benchmark. |
| `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh`, `source/ps5lm/PS5LM-main/scripts/build-app.sh` | Wired `knowledge_retriever.cpp` and `knowledge_retriever_tests` into host build/test pipelines and Target B only (`PPSA99575` Target A untouched). |

### Key Invariants

1. **Single active game index in RAM:** Switching games via `init_game()` or `build_or_load_index()` releases the prior game's resident index and shrinks search scratch buffers before loading the new game.
2. **Hard `game_id` isolation:** `search()` rejects invalid IDs and refuses to search any `game_id` other than the active initialized game.
3. **Zero full-text duplication:** The inverted index stores compact metadata (`id`, `normalized_title`, lowercase tags, `category`, `spoiler_level`, `byte_offset`, `byte_length`, `doc_len`) and fetches entry text on demand via `IKnowledgeStore::read_entry_at_offset()`.
4. **PS5-safe file access:** Exclusively uses `open(..., O_NOFOLLOW | O_NONBLOCK)` (+ `O_DIRECTORY` for parent `fsync`) followed by `fstat()`, avoiding `lstat()` (`EPERM` on PS5).
5. **Safe defaults:** `KnowledgeSearchOptions::max_spoiler_level` defaults to `SpoilerLevel::None`; `max_results` defaults to `5` (capped at `20`); `max_context_bytes` defaults to `1,600` (~400 tokens, capped at `4,096`).

---

## 3. Tokenizer Design

`tokenize_knowledge_text(text, max_tokens, filter_stop_words)` provides deterministic, UTF-8-safe lexical tokenization:

- **ASCII case folding:** Uppercase `A–Z` lowercased cleanly without locale dependence.
- **Possessive stripping:** Strips ASCII `'s` and UTF-8 right-single-quote `’s` suffixes so `"Ranni's"` indexes as `"ranni"`.
- **Short game-term preservation:** Intentionally preserves short gaming identifiers and codes such as `hp`, `mp`, `xp`, `ak`, `47`, `l1`, `r1`, `mk`, `ii`, `iv`, `ix`, `v`, `q`.
- **Compact explicit stop-word list:** Filters only 49 high-frequency English function words (`a`, `an`, `and`, `the`, `of`, `to`, `in`, etc.).
- **UTF-8 safety:** Multi-byte code points (e.g., accented characters) stay intact inside tokens; UTF-8 punctuation such as em dash (`—`) splits tokens cleanly.
- **Hard bounds:** `kMaxTokenLength = 48`, `kMaxQueryTokens = 64`, `kMaxDocTokens = 1024`.

`normalize_knowledge_phrase()` lowercases ASCII and collapses punctuation/whitespace to single spaces for exact title and entity matching.

---

## 4. BM25 Scoring & Ranking

Default `Bm25Config` parameters:

| Parameter | Default | Purpose |
| :--- | :---: | :--- |
| `k1` | `1.5` | Term-frequency saturation |
| `b` | `0.75` | Document-length normalization |
| `title_exact_boost` | `2.0` | Exact normalized query == normalized title |
| `entity_exact_boost` | `0.8` | Multi-term bounded phrase match in title, or exact normalized tag match |
| `title_term_boost` | `0.6` | Scaled by fraction of unique query terms matching title |
| `tag_match_boost` | `0.45` | Scaled by fraction of unique query terms matching tags |
| `category_match_boost` | `0.35` | Query explicitly contains the entry's category string |

Per-term score contribution uses smooth non-negative IDF:

```text
idf(t)  = ln(1 + (N - df(t) + 0.5) / (df(t) + 0.5))
bm25(d) = sum_{t in Q} idf(t) * (tf(t,d) * (k1 + 1)) / (tf(t,d) + k1 * (1 - b + b * (dl / avgdl)))
```

- **Filtering order:** Strict `spoiler_level <= max_spoiler_level`, optional `categories`, and optional `required_tags` execute **before** ranking/returning. Filtered spoilers are counted in `filtered_by_spoiler`.
- **Explainability:** Each `KnowledgeSearchHit` carries `score`, `matched_terms`, and a compact `match_reason` string.
- **Context budget:** Hits are packed until `max_results` or `max_context_bytes` (`1,600` bytes default) would be exceeded.
- **Deterministic tie-breaking:** Scores compared with deterministic `byte_offset` tie-breaking.

---

## 5. Compact Inverted Index & Persistence (`index.dat` + `index.meta.json`)

### In-Memory Layout

- `Posting`: 8 bytes (`uint32_t doc_idx`, `uint16_t tf`, `uint8_t flags` with `kPostingTitle`/`kPostingTag` bits, `uint8_t reserved`).
- Reused per-retriever scratch buffers (`score_buf_`, `bm25_buf_`, `title_hits_buf_`, `tag_hits_buf_`, `seen_stamp_buf_`, `touched_docs_buf_`) with generation stamping (`current_stamp_`) eliminate per-query full-array clears and heap churn.

### On-Disk Layout (`<knowledge_root>/games/<game_id>/`)

- **`index.dat` (`"ORBX"` v1, little-endian, hard cap `16 MiB`):**
  - 40-byte header: magic `"ORBX"` (4 B), `format_version` (u32), `doc_count` (u32), `term_count` (u32), `total_doc_len` (u64), `source_entries_bytes` (u64), IEEE 802.3 CRC-32 of payload (u32), reserved flags (u32).
  - Payload: document metadata + byte-offset table, followed by length-prefixed terms and packed 8-byte postings lists.
- **`index.meta.json` (hard cap `64 KiB`):**
  - Records `schema_version`, `index_format_version`, `game_id`, `source_entries_sha256`, `source_entries_bytes`, `source_entry_count`, `source_content_version`, `index_dat_bytes`, `index_dat_sha256`, `doc_count`, `term_count`, `avg_doc_length`, `built_at_ms`, and `offsets_validated`.

### Validation & Atomic Recovery

On warm load (`try_load_persisted_index_locked()`):
1. Checks `index.meta.json` UTF-8 validity, `index_format_version`, `game_id`, and freshness against `manifest.entries_sha256`, `manifest.entry_count`, `manifest.content_version`, and actual `entries.jsonl` file size.
2. Verifies `index.dat` exact size, SHA-256 against `index.meta.json`, `"ORBX"` magic, header fields, and payload CRC-32.
3. Validates enum ranges, tag counts, `sum(doc_len) == total_doc_len`, posting bounds (`doc_idx < doc_count`, `tf > 0`), no trailing bytes, byte-offset bounds against `entries.jsonl`, and cross-checks against `metadata.json` offsets when present.
4. On **any** mismatch, missing file, or corruption, rebuilds cleanly from `entries.jsonl` and commits both `index.dat` and `index.meta.json` atomically via temp files + `fsync()` + `std::rename()` + best-effort parent directory `fsync()`.

---

## 6. Memory Budget & Measured Host Performance

### Configured Budgets (Explicitly **Budgeted**, Not Measured PS5 RSS)

- `index_budget_bytes`: defaults to `kDefaultKnowledgeCacheBudgetBytes` (configured in `ResourceManager::ModelBudget::knowledge_cache_bytes`).
- `search_buffer_budget_bytes`: defaults to `kDefaultKnowledgeSearchBufferBudgetBytes` (configured in `ResourceManager::ModelBudget::knowledge_search_buffer_bytes`).
- `register_knowledge_retriever_cleanup()` registers `"knowledge_retriever_index"` with `ResourceManager`:
  - `Elevated`: shrinks search scratch buffers and releases the resident index if estimated RAM exceeds 50% of `index_budget_bytes`.
  - `Critical`: releases resident index and scratch buffers, sets `cache_suspended_ = true` and `low_memory_mode_ = true`, and preserves `index.dat` / `index.meta.json` on disk.
  - Queries during `low_memory_mode_` / `cache_suspended_` / over-budget index / over-budget scratch buffers automatically fall back to bounded streaming scan (`search_streaming_low_mem_locked()`).

### Measured **Host** Performance (`2,500` synthetic documents)

> **Important:** These numbers were measured on the Linux **desktop host** (2-core container, GCC 12.2 `-O2`). They are **NOT** PS5 FW 14.42 measurements. PS5 SSD/CPU/memory latency remains unmeasured until hardware validation.

Exact output from `knowledge_retriever_tests`:

- Initial `make -C orbit-ps5 all` run:
  `[PERF host 2500 docs] build=61.16ms warm_load=21.83ms avg_query=0.06ms index_dat=531.11KiB est_ram=1769.55KiB terms=2527`
- `scripts/test-orbit-app-host.sh` run:
  `[PERF host 2500 docs] build=60.20ms warm_load=22.62ms avg_query=0.05ms index_dat=531.11KiB est_ram=1769.55KiB terms=2527`

Note: `est_ram` (`1769.55 KiB` ≈ `1.73 MiB`) is the engine's **estimated** in-process heap footprint, not OS-measured RSS.

---

## 7. Verification Results

- **Clean Build & Unit/Integration Regression (`make -C orbit-ps5 clean && make -C orbit-ps5 all` + `bash scripts/test-orbit-app-host.sh`):**
  - `orbit_tests`: **11/11** passed
  - `resource_manager_tests`: **7/7** passed
  - `visual_input_tests`: **6/6** passed
  - `observation_controller_tests`: **6/6** passed
  - `multimodal_adapter_tests`: **10/10** passed (MOCK transport)
  - `knowledge_store_tests`: **9/9** passed
  - `knowledge_retriever_tests`: **6/6** passed
  - `orbit_app_ps5_host_test`: **10/10** passed
  - `orbit_ui_host_test`: **6/6** passed
  - `test-version-consistency.sh`: **OK** (`orbit_version=0.2.2`, `contentVersion=01.002.002`, `titleId=PPSA94700`)
  - `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **OK**
- **Strict Compiler Checks (`-Wall -Wextra -Wpedantic -Werror`):**
  - C++17 compile of `knowledge_store.cpp`, `knowledge_retriever.cpp`, and `knowledge_retriever_tests.cpp`: **0 warnings, 0 errors**.
  - C++20 `-fsyntax-only` header check including `core/knowledge_retriever.hpp`: **0 warnings, 0 errors**.
- **PS5 Cross-Build (`prospero-clang++`):** **Pending manual CI rerun** *(tool unavailable in this container; Target B `build-app.sh` updated, Target A untouched)*.
- **PS5 FW 14.42 Hardware:** **Not yet verified** for Phase 2.5B or 2.5C.

---

## 8. Known Limitations & Unresolved Issues

1. **No PS5 cross-build or FW 14.42 benchmark yet:** Container lacks `prospero-clang++`, `cmake`, and console access. Target B linking, `fsync()`/`rename()` latency, and real RAM headroom on FW 14.42 remain unverified.
2. **Low-memory streaming fallback uses simpler TF saturation scoring** (no corpus-wide IDF) because corpus statistics are unavailable without the resident index.
3. **Host `make` + `scripts/test-orbit-app-host.sh` runtime:** Running both sequentially in one command hit the shell exec-stream timeout right after `knowledge_retriever_tests` finished; running `scripts/test-orbit-app-host.sh` on its own succeeded cleanly (exit 0).
4. **No fuzzy/prefix stemming or CJK segmentation:** Intentional for Phase 2.5C's minimal, deterministic, zero-dependency design.

---

## 9. Next Phase (Not Started)

- **Phase 2.5D — Knowledge Import & Validation:** Safe staging inbox, JSON/JSONL/MD/TXT parsers, SHA-256 verification, security size caps, and atomic commit through `IKnowledgeStore`. **Phase 2.5D has NOT started.**
