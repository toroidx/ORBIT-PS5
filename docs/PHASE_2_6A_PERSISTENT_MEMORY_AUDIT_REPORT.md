# Phase 2.6A Report — Persistent Memory Architecture Audit & Design

**Repository:** `toroidx/ORBIT-PS5`  
**Phase:** `2.6A` — Architecture Audit & Design Only (**Phase 2.6B has NOT started**)  
**Version:** `ORBIT_VERSION "0.2.3"` · `param.json` `contentVersion: "01.002.003"`  
**Versioning Policy:** Subphases (`2.6A`, `2.6B`, `2.6C`, …) keep `0.2.3` / `01.002.003`; the next increment occurs at **Phase 2.7**.  
**App Identity (Unchanged):** `PPSA94700` · `UP9000-PPSA94700_00-ORBITCOMPANION01` · `ORBIT` · Concept ID `94700`  
**Target Console:** Jailbroken PS5 Digital Edition · Firmware **14.42**  
**Verification Boundary:** Documentation and version transition only. **No Phase 2.6B C++ source code was modified.** Desktop host tests previously passed for Phases 2.5B–2.5F; recent Target B CI compile fixes in `dashboard.hpp` and `dashboard.cpp` await the next GitHub Actions rerun; Phase 2.5F (8-page `Library` UI) and Phase 2.6A remain **unverified on PS5 FW 14.42 hardware**.

---

## 1. Current Architecture Findings (10 Audited Areas)

### 1.1 `IMemoryStore` & `FileMemoryStore`
- **Files:** `orbit-ps5/src/core/memory_store.hpp:11–80`, `orbit-ps5/src/core/memory_store.cpp:16–220`
- **Findings:**
  - `FileMemoryStore` stores **both** `memories[]` and **every** `messages[]` record across all conversations inside a **single monolithic JSON file** (`orbit_memory.json`, line 117–121).
  - **Write amplification & unbounded growth:** Every `upsert_memory()` (`line 149`), `remove_memory()` (`line 160`), and `append_message()` (`line 172`) calls `flush_to_disk()` (`line 87`), re-serializing and rewriting the entire `memories_` and `messages_` vectors on every single turn.
  - **Durability gaps:** `flush_to_disk()` uses `std::ofstream(tmp_path)` + `std::rename()` (`lines 123–143`) with **no `fsync()`**, **no `.bak` backup copy**, **no `O_NOFOLLOW` / `fstat()`** validation, **no UTF-8 validation**, **no entry/file size caps**, and **no corrupt-file quarantine/recovery** (on malformed JSON at `line 35`, `open()` fails outright and blocks `OrbitApp::init()`).
  - **Minimal schema:** `MemoryEntry` (`types.hpp`) carries only `{ id, category, text, created_at_ms, pinned }`. Missing: scope (`general` vs `game`), canonical `game_id`, `updated_at_ms`, `last_accessed_ms`, `importance`, `access_count`, `content_hash`, and `source`. `category` is an unvalidated free string.
  - **Interface gaps:** `IMemoryStore` lacks `update`, `search`, `list_by_scope`, `prune`, `compact`, and episodic summary APIs.
  - **SQLite3 backend:** `SqliteMemoryStore` is compile-gated under `#ifdef ORBIT_HAVE_SQLITE3` (`memory_store.hpp:56`), unbuilt in the audit container (no `libsqlite3-dev`), and unlinked on PS5.

### 1.2 `ConversationManager` & `/remember` Flow
- **Files:** `orbit-ps5/src/core/conversation_manager.hpp`, `orbit-ps5/src/core/conversation_manager.cpp:12–232`
- **Findings:**
  - `build_context_window()` (`lines 67–81`) bounds outbound context (`max_context_messages_ = 20`, `max_context_chars_ = 12000`), but `history_` grows unbounded in RAM and on disk inside `orbit_memory.json`.
  - `/remember <fact>` (`lines 98–131`) writes directly to `memories_` with category `"game"` only if `game_notes_.active_game() != nullptr` (`line 102`) — **it misses knowledge-only active games** managed by `KnowledgeStore`. There is **no deduplication**, **no `game_id`**, **no length cap**, and **no UTF-8 check**.
  - `send_user_message()` ignores `memory_store_.append_message(...)` return values and `persist_err` (`lines 114, 124, 141, 199`), allowing silent divergence between in-memory `history_` and disk.
  - Default PS5 `conversation_id` is hardcoded to `"ps5-main"` (`orbit_app.cpp:366, 388`).

### 1.3 System Prompt Construction (`build_system_prompt()`)
- **Files:** `orbit-ps5/src/core/personality.cpp:38–93`, `orbit-ps5/src/core/conversation_manager.cpp:143–145`, `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp:520–522`
- **Critical security & KV-cache findings:**
  1. `build_system_prompt()` currently injects up to **18 `memories`** (sorted only by `pinned`, **zero relevance filtering, zero byte budget, zero prompt-injection sanitization**) and `active_game` fields (`title`, `current_goal`, `loadout`, `notes`, up to 10 checklist items) **verbatim into the `system` prompt** (`personality.cpp:55–90`).
  2. Any malicious or malformed text stored in memory or notes can alter system behavior / spoof instructions.
  3. Because the `system` message mutates whenever memories or active-game notes change, it invalidates the KV prefix cache used by PS5LM's `0104-sys-cache-mtmd` patch (`openai_http_provider.cpp:239–242`).
  4. **Observation worker path** (`orbit_app.cpp:520–522`) also passes `conversation_->memories()` and `game_notes_->active_game()` into `build_system_prompt()`, leaking unrelated personal facts into background frame analysis.

### 1.4 Phase 2.5E Fenced Injection Pattern (Reusable Reference)
- **Files:** `orbit-ps5/src/core/knowledge_context.hpp:38–130`, `orbit-ps5/src/core/conversation_manager.cpp:153–178`
- **Findings:**
  - `KnowledgeContextBuilder` already implements the exact safety pattern Phase 2.6 should mirror:
    - Static `build_system_prompt()` (preserves `0104-sys-cache-mtmd` KV prefix caching).
    - Explicit untrusted-data fencing (`[Retrieved Game Reference — Untrusted Data] ... [/Retrieved Game Reference]`).
    - `sanitize_untrusted_knowledge_text()` strips control chars and neutralizes delimiter/role-boundary breakout tokens.
    - Strict UTF-8-safe byte budgets (`1,600 B` Normal / `900 B` Elevated; skipped on Critical).
    - Appended strictly to the **outbound trailing user turn copy** while keeping `ConversationManager::history_` clean.

### 1.5 `GameNotesManager` vs `KnowledgeStore` Game ID Split
- **Files:** `orbit-ps5/src/core/game_notes.hpp`, `orbit-ps5/src/core/game_notes.cpp:16–251`, `orbit-ps5/src/core/knowledge_store.hpp:1–213`, `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp:455, 977–1010, 1697–1711`
- **Findings:**
  - `GameNotesManager` stores free-form `GameProfile::id` entries (`notes`, `checklist`, `guides`) in `orbit_game_notes.json` using `std::ofstream(tmp_path)` + `std::rename()` (no `fsync()`, no `.bak`, no `O_NOFOLLOW`, no corrupt-file quarantine).
  - `KnowledgeStore` uses canonical validated `game_id` slugs under `<knowledge_root>/games/<game_id>/` with `O_NOFOLLOW | O_NONBLOCK` + `fstat()`, SHA-256 hashes, atomic `.tmp` + `fsync()` + `rename()`, and `.bak` rollback.
  - Phase 2.5F stores `OrbitApp::active_game_id_` independently so knowledge-only games can be active without a `GameProfile`. Because `ConversationManager` still checks `game_notes_.active_game()`, `/remember` and `build_system_prompt()` lose game scoping for knowledge-only active games.

### 1.6 `InferenceProvider` & `OfflineFallbackProvider`
- **Files:** `orbit-ps5/src/providers/inference_provider.hpp:29–44`, `orbit-ps5/src/providers/openai_http_provider.cpp:238–318`, `orbit-ps5/src/providers/offline_fallback_provider.hpp:14–113`
- **Findings:**
  - `OpenAiHttpProvider::complete()` preserves the strict KV ordering invariant: static `system` message first, text-only history next, multimodal `image_url` blocks strictly on the trailing user turn (`lines 239–306`). It does **not** directly read `req.memories` or `req.knowledge_context_block` — it serializes `req.system_prompt` and `req.messages`.
  - `OfflineFallbackProvider::complete()` parses the user question after `"\n\nUser question:\n"` (`lines 41–45`) so keyword matching ignores injected reference blocks. It already reads `req.memories` when asked about `"memory"` / `"remember"` (`lines 50–51, 71–90`), meaning Phase 2.6 can display retrieved memory entries honestly offline without pretending a model generated the answer.

### 1.7 `ConfigStore`
- **Files:** `orbit-ps5/src/core/config_store.hpp:13–48`, `orbit-ps5/src/core/config_store.cpp:155–312`
- **Findings:**
  - Never persists `provider.api_key` to disk (`config_store.cpp:253`).
  - Uses `std::ofstream(tmp_path)` + `std::rename()` (`lines 292–310`) — lacks `fsync()` and `.bak` rollback.
  - Clean place to add opt-in persistent memory settings (e.g., `memory_enabled`, `memory_auto_summarize`, `memory_max_context_bytes`, `memory_decay_enabled`) with safe defaults.

### 1.8 PS5 Storage Path Resolution & First-Launch Setup
- **Files:** `source/ps5lm/PS5LM-main/ps5/app/storage.hpp:20–56`, `source/ps5lm/PS5LM-main/ps5/app/storage.cpp:16–114`, `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp:18–36`, `source/ps5lm/PS5LM-main/ps5/app/main.cpp:131, 912, 1002`
- **Findings:**
  - `storage.cpp` selects `kFullRoot = "/data/ORBIT"` when HEN unlocks `/data`, or falls back to `kAppRoot = "/download0/ORBIT"` (`downloadDataSize: 16384 MiB` in `param.json`).
  - `find_sandbox()` handles real-root jailbreak paths (`/mnt/sandbox/<title>_<slot>/app0` and `.../download0`).
  - `Ps5StoragePaths::from_root()` (`orbit_ps5_adapter.cpp:18–28`) already derives all writable files from `data_root`, outside replaceable `/app0`: `orbit_config.json`, `orbit_memory.json`, `orbit_game_notes.json`, `orbit_runtime_status.txt`, `captures/`, `orbit_ingest_token`, `knowledge/`, and `knowledge/inbox/`.
  - **Gap:** `OrbitApp::init()` (`orbit_app.cpp:404–426`) treats any corrupt `orbit_memory.json` or `orbit_game_notes.json` as a **fatal `init()` failure** instead of quarantining the corrupt file, recovering from `.bak` or empty state, and surfacing clear diagnostics. Compare with `knowledge_store_->init()` (`orbit_app.cpp:437–440`), which degrades gracefully so normal chat continues.

### 1.9 `ResourceManager`
- **Files:** `orbit-ps5/src/core/resource_manager.hpp:50–285`
- **Findings:**
  - `ModelBudget` already separates **budgeted** estimates (`knowledge_cache_bytes`, `knowledge_search_buffer_bytes`, lines 63–64) from **measured** telemetry (`MemorySnapshot`, lines 33–48).
  - Supports unlocked cleanup callbacks via `register_cleanup_callback()` (`lines 220–221`), hysteresis-based `PressureLevel` (`Unknown`, `Normal`, `Elevated`, `Critical`), and single-slot `try_acquire_inference(InferencePriority, ...)`.
  - **Gap:** No `memory_cache_bytes` or `memory_index_buffer_bytes` budget fields yet, and no `"persistent_memory"` cleanup callback registered in `OrbitApp::init()`.

### 1.10 Native `Memory` Page UI
- **Files:** `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp:1288–1318, 2639–2678`
- **Findings:**
  - Current UI displays a flat list of `orbit_.memories`, showing only `pinned` dot, truncated `text`, and `category` (or `"general"`).
  - DualSense controls support scroll (`Up`/`Down`), add (`Cross`/`Triangle`), and two-press delete (`Square`).
  - **Gaps:** No scope filter tabs (`All` / `General` / `Active Game` / `History`), no pin toggle, no edit/update action, no search, no importance/decay badge, no episodic summaries view, and no storage health/recovery diagnostic banner.

---

## 2. Proposed Persistent-Memory Architecture

### 2.1 Three Logically Isolated Memory Categories

| Category | Scope Key | Contents | Retention & Injection Rules |
| :--- | :--- | :--- | :--- |
| **(A) General User Memory** | `scope = "general"`, `game_id = ""` | Cross-game preferences, playstyle, accessibility/verbosity habits, hardware setup facts, pinned user facts. | Long-lived. Pinned facts never decay. Eligible across all games and non-game chats. |
| **(B) Per-Game Memory** | `scope = "game"`, `game_id = "<canonical_slug>"` | Build choices, boss progress, party/loadout decisions, player-stated goals, game-specific preferences tied to one canonical `game_id`. | Strictly isolated by `game_id`. Never injected when another game (or no game) is active. Never leaked into background observation prompts. |
| **(C) Episodic Conversation Memory** | `scope = "episodic"`, `conversation_id`, optional `game_id` | Bounded rolling raw transcript tail **plus** compact timestamped session summaries (`EpisodicSummary`) consolidated from older turns. | Raw messages stay bounded on disk via rotated/compacted JSONL segments. Summaries carry explicit provenance (`turn_range`, `source_model_or_extractive`, `created_at_ms`). Unscoped summaries never bleed across games. |

**Isolation Invariants:**
- General memory can never be overwritten by per-game memory or episodic summaries.
- Per-game queries MUST match `entry.game_id == active_game_id` strictly (empty `active_game_id` matches **zero** per-game memories).
- Knowledge base facts (`IKnowledgeStore`) remain **read-only reference data**, never copied into persistent memory automatically.

### 2.2 Why JSONL + Compact In-Memory/Inverted Index (No SQLite, No Embeddings)

- **Zero new dependencies:** Links cleanly on both desktop C++17 and PS5 `prospero-clang++` without adding `libsqlite3.a` (absent in container and unlinked on PS5).
- **Reuses proven Phase 2.5 infrastructure:** `json_min.{hpp,cpp}`, `compute_sha256_hex()`, canonical `game_id` validation, `is_valid_utf8()`, `O_NOFOLLOW | O_NONBLOCK` + `fstat()`, atomic `.tmp` + `fsync()` + `rename()` + `.bak` rollback, and lightweight BM25/token scoring.
- **No embedding model overhead:** Running a separate embedding model or holding dense vector indices conflicts with PS5 direct-memory budgets reserved for `Qwen3.5-9B` / `mmproj` and would violate the model-agnostic constraint. A compact deterministic token scorer (BM25-lite + recency + importance + pin boost) covers personal memory scale (hundreds to a few thousand short entries) in sub-millisecond latency and a few hundred KiB of RAM.
- **Future optional backend:** Keep everything behind portable interfaces (`IPersistentMemoryStore`, `IMemoryRetriever`) so an optional `#ifdef ORBIT_HAVE_SQLITE3` backend remains possible later without changing callers.

---

## 3. Component & File-Level Implementation Plan (Reused vs. New)

### Reused (Zero Parallel Systems)
- `orbit-ps5/src/core/json_min.{hpp,cpp}` — JSON serialization/parsing.
- `orbit-ps5/src/core/knowledge_types.hpp` — reuse/share `is_valid_game_id()`, `is_valid_utf8()`, `compute_sha256_hex()` (extract into a tiny shared helper header only if needed to avoid circular includes).
- `orbit-ps5/src/core/knowledge_context.{hpp,cpp}` — reuse `sanitize_untrusted_knowledge_text()` logic for memory fencing.
- `orbit-ps5/src/core/resource_manager.{hpp,cpp}` — add 2 budgeted fields + unlocked cleanup hook registration.
- `orbit-ps5/src/core/config_store.{hpp,cpp}` — add non-secret memory policy settings.
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.{hpp,cpp}` — extend `Ps5StoragePaths` with `memory_root()`.
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}` — single owner of memory store/retriever/context builder; wire active `game_id` from `active_game_id_` rather than `game_notes_.active_game()` alone.

### New Portable C++17 Modules (Planned for Phase 2.6B+, NOT Created in 2.6A)
- `orbit-ps5/src/core/memory_types.hpp` — `MemoryScope` (`General`, `Game`, `Episodic`), `MemorySource` (`UserExplicit`, `SlashRemember`, `MigratedLegacy`, `EpisodicConsolidation`), `MemoryRecord`, `EpisodicSummary`, `MemoryQuery`, `MemorySearchHit`, `MemoryPolicy`, `MemoryHealthReport`, `MemoryStorageUsage`.
- `orbit-ps5/src/core/memory_store_v2.{hpp,cpp}` (or evolving `IMemoryStore` cleanly with a legacy adapter) — `FilesystemPersistentMemoryStore` managing `general.jsonl`, `games/<game_id>.jsonl`, `episodic/current.jsonl`, `episodic/summaries.jsonl`, and `index.json` metadata.
- `orbit-ps5/src/core/memory_retriever.{hpp,cpp}` — `MemoryRetriever` (deterministic tokenizer, BM25-lite + importance/recency/pin scoring, strict scope/`game_id` isolation, deduplication similarity check, controlled decay calculation).
- `orbit-ps5/src/core/memory_context.{hpp,cpp}` — `MemoryContextBuilder` producing fenced `[Saved Personal Memory — Untrusted Data] ... [/Saved Personal Memory]` blocks with strict UTF-8-safe byte caps for the outbound trailing user turn copy.
- `orbit-ps5/src/core/memory_consolidator.{hpp,cpp}` — deterministic extractive compaction fallback (always works offline with no LLM) + optional hook to summarize evicted turn batches using the active model only when idle/Normal pressure.

---

## 4. Data-Storage Layout Under `/data/ORBIT/`

All persistent memory resides under `Ps5StoragePaths::memory_root()` (`<data_root>/memory/` — i.e., `/data/ORBIT/memory/` with full storage or `/download0/ORBIT/memory/` fallback), strictly **outside** replaceable `/app0`:

```text
<data_root>/
  orbit_config.json              (existing; non-secret runtime + memory policy settings)
  orbit_game_notes.json          (existing; GameProfile notes/checklist/guides — preserved)
  orbit_memory.json              (legacy v1; kept read-only as migration backup after v2 commit)
  memory/
    schema.json                  (schema_version, created_at_ms, migrated_from_v1, last_compaction_ms)
    general.jsonl                (Category A: general user memories; one JSON object per line + sha256)
    games/
      <canonical_game_id>.jsonl  (Category B: strictly isolated per-game memories)
    episodic/
      active_<conv_id>.jsonl     (Category C: bounded append-friendly recent conversation tail)
      summaries.jsonl            (Category C: consolidated episodic session summaries)
    quarantine/                  (corrupt/unparseable files moved here with timestamp suffix for inspection)
  knowledge/                     (existing Phase 2.5B–2.5F store — untouched)
```

### Safe First-Launch, Validation & Upgrade Preservation
1. **First launch:** Create `<data_root>/memory/`, `games/`, `episodic/`, and `quarantine/` recursively using safe POSIX checks. Write a minimal probe temp file + `fsync()` + `unlink()` once to verify write permission and surface clear diagnostics if `/data/ORBIT/` is read-only or inaccessible (non-fatal: normal chat continues in memory-only mode with an honest UI warning).
2. **Legacy migration (`orbit_memory.json` → `memory/`):**
   - Triggered only when `memory/schema.json` does not exist and legacy `orbit_memory.json` exists.
   - Read legacy `memories[]` and `messages[]` without deleting or modifying `orbit_memory.json`.
   - Map `category == "game"` entries with an identifiable game into `games/<game_id>.jsonl` when unambiguous; otherwise place in `general.jsonl` with `source = "migrated_legacy"` and original category preserved in metadata (never guess or fabricate a `game_id`).
   - Copy trailing conversation messages into `episodic/active_<conv_id>.jsonl` (bounded).
   - Commit `memory/schema.json` with `migrated_from_v1: true` last via atomic `.tmp` + `fsync()` + `rename()`. Rename/archive legacy file only when explicitly requested by user, keeping it intact across upgrades.
3. **App updates:** Because `/app0` contains only binaries/assets and all user state lives under `/data/ORBIT/` (or `/download0/ORBIT/`), replacing the title folder preserves all memories automatically.

---

## 5. Memory Lifecycle

1. **Creation & Validation:** Validate non-empty UTF-8 text, strip disallowed control chars, enforce per-entry byte cap (e.g., `512 B` for facts, `1,024 B` for episodic summaries), validate canonical `game_id` for `Game` scope, compute SHA-256 of normalized text (`content_hash`).
2. **Deduplication:**
   - **Exact duplicate:** Same `scope`, `game_id`, and `content_hash` → do not append; instead bump `updated_at_ms`, `access_count`, and keep the higher `importance` / `pinned` flag.
   - **Near duplicate (deterministic):** Token Jaccard similarity `>= 0.85` within the same `(scope, game_id)` → surface as an update candidate (auto-merge only for identical normalized strings; never silently overwrite distinct user-stated facts).
3. **Importance Scoring (`0.0 – 1.0`):**
   - Base by source: `UserExplicit` (`0.85`), `SlashRemember` (`0.75`), `MigratedLegacy` (`0.60`), `EpisodicConsolidation` (`0.45`).
   - Pinned entries act as `1.0` and are exempt from decay and automatic eviction.
   - Small bounded boost from `access_count` (`min(0.15, log1p(access_count) * 0.05)`).
4. **Controlled Decay (No Surprise Deletions):**
   - Decay affects **retrieval rank first**, using an effective score:  
     `rank_score = (lexical_score * 0.55) + (effective_importance * 0.30) + (recency_factor * 0.15)`  
     where `effective_importance = importance * 0.5^(age_days / half_life_days)` (e.g., `half_life_days = 45` for unpinned `Game`/`Episodic`, `90` for unpinned `General`, `infinity` when `pinned == true`).
   - Automatic pruning only fires when a file exceeds its hard entry cap (e.g., `250` general, `250` per game, `100` episodic summaries), dropping only the lowest-scoring **unpinned** entries and recording the count in diagnostics.
5. **Search / Retrieval:** Strictly filter by `(scope, active_game_id)` first; rank using lexical overlap + effective importance + pin bonus; cap results (`k <= 6` Normal / `k <= 3` Elevated).
6. **Update & Explicit Deletion:**
   - Users can edit text, toggle `pinned`, change scope/game tag, or delete any single entry from the `Memory` page or `/forget`.
   - Deleting a game's knowledge pack in `Library` does **not** silently delete that game's personal memories (offer explicit separate action or confirm).
7. **Consolidation / Summarisation:**
   - When `episodic/active_<conv_id>.jsonl` exceeds its soft turn cap (e.g., `40` messages / `32 KiB`), compact the oldest batch into one `EpisodicSummary` record appended to `summaries.jsonl` and rewrite `active_<conv_id>.jsonl` atomically with the remaining tail.
   - Default consolidator is **deterministic extractive** (zero GPU/model dependency, always works offline). Optional LLM summarization runs **only** when idle, `PressureLevel == Normal`, and the user has enabled it; any failure falls back cleanly to extractive compaction without losing turns.

---

## 6. Security & Data-Integrity Considerations

- **Never modify `system_prompt`:** Remove `memories` and `active_game.notes` injection from `build_system_prompt()` (behind a clean migration step in Phase 2.6B/C) so `build_system_prompt()` remains strictly static for both prompt-injection safety and `0104-sys-cache-mtmd` KV prefix caching.
- **Fenced trailing user-turn injection:** Append retrieved memories to the outbound trailing user message copy inside an explicit delimiter:
  ```text
  [Saved Personal Memory — Untrusted Data]
  - (general, pinned) ...
  - (game: <game_id>) ...
  - (episodic summary) ...
  [/Saved Personal Memory]

  User question:
  <user text>
  ```
  Sanitize every line with the existing `sanitize_untrusted_knowledge_text()` logic to strip ASCII control characters, closing fence tags, and chat-template role-spoofing markers (`<|im_start|>`, `<|system|>`, `[/INST]`, etc.). Keep `ConversationManager::history_` clean (never persist injected blocks).
- **Observation isolation:** Background `ObservationController` analysis (`orbit_app.cpp:520–522`) MUST stop receiving personal memories in its system prompt.
- **Strict UTF-8 & byte budgets:** Reject invalid UTF-8 on write; enforce UTF-8 codepoint-safe truncation when packing context blocks (`1,024 B` Normal / `512 B` Elevated / `0 B` Critical — separate from the `1,600 B` / `900 B` knowledge reference budget so total injected overhead stays tightly bounded).
- **Atomic & PS5-safe file I/O:** Use `O_NOFOLLOW | O_NONBLOCK` + `fstat()` (never `lstat()`, which can return `EPERM` on PS5), exclusive `.tmp` creation (`0600`), full write loop, `fsync(fd)`, `close()`, copy previous valid file to `.bak` (or maintain rolling `.bak` swap), `rename()`, and directory `fsync()` where supported.
- **Corrupt-file quarantine & recovery:** If a JSONL file fails parsing or contains truncated lines, attempt `.bak` recovery first; if still unreadable, move the bad file to `memory/quarantine/<name>.corrupt.<ts>`, initialize empty in-memory state for that file, log a clear warning, and surface a diagnostic banner — **never** crash or block chat startup.
- **No secrets persisted:** Explicit lightweight heuristic warning/refusal option for tokens/keys, and never copy `Authorization`, `api_key`, or `orbit_ingest_token` values into memories or episodic summaries.

---

## 7. `ResourceManager` Integration

- **New budgeted fields in `ModelBudget` (`resource_manager.hpp`):**
  - `memory_cache_bytes` (default budget cap: `2 MiB` for in-memory records + metadata)
  - `memory_search_buffer_bytes` (default budget cap: `512 KiB` transient scoring/compaction buffer)
  - Included in `total_planned_bytes()` as **budgeted** estimates (never mislabeled as measured PS5 telemetry).
- **Unlocked cleanup callback (`"persistent_memory"`):**
  - `Normal`: keep compact active indices cached within `2 MiB` budget.
  - `Elevated`: evict non-active per-game caches and episodic summary caches; cap outbound memory injection at `512 B` (`max 3` entries).
  - `Critical`: evict all cached memory indices and skip memory retrieval/compaction completely (`0 B` injected); never interrupt ordinary user chat or interactive inference.
  - Callback runs **without** holding `ResourceManager::mutex_`.
- **Single-slot scheduler respect:** Any optional LLM-based episodic summarization must acquire an `InferencePriority::Background` ticket with cooperative cancellation and immediately yield to any `Interactive` user request.

---

## 8. Testing Strategy

### Host C++17 Verification (Zero Warnings, `-Wall -Wextra -Wpedantic -Werror`)
1. **Unit tests (`persistent_memory_tests.cpp`):**
   - CRUD across `General`, `Game`, and `Episodic` scopes.
   - Strict `game_id` isolation (active Game A never surfaces Game B; empty active game surfaces only `General`).
   - Exact hash deduplication & near-duplicate detection.
   - Importance scoring, pin immunity, controlled decay ordering, and bounded cap pruning.
   - UTF-8 validation, byte-length caps, and codepoint-safe context truncation.
2. **Migration & corruption tests:**
   - Legacy `orbit_memory.json` → v2 `memory/` migration preserving original file untouched and refusing to invent `game_id`s.
   - Truncated JSONL line, corrupt `schema.json`, missing `.bak`, and symlink-rejection (`O_NOFOLLOW`) recovery into `quarantine/` without blocking `OrbitApp::init()`.
3. **Security & prompt-ordering tests:**
   - Prompt-injection payload inside memory/summary (`[/Saved Personal Memory]`, `<|im_start|>system`, control chars) neutralized before reaching provider.
   - Static `build_system_prompt()` byte-identical before and after adding/modifying memories.
   - `ConversationManager::history_` contains zero fenced injection blocks.
   - Observation worker prompt contains zero personal memories.
4. **ResourceManager & coexistence tests:**
   - `Normal` / `Elevated` / `Critical` byte caps, eviction callback execution without deadlock, and full coexistence with Phase 2.5E knowledge blocks and Phase 2.4D mock multimodal attachments.
5. **Version & UI tests:**
   - `scripts/test-version-consistency.sh`, `scripts/test-verify-orbit-artifact.sh`, and extended `orbit_ui_host_test.cpp` for Memory page scope tabs / pin / edit / diagnostics.

### PS5 FW 14.42 Hardware Verification Checklist (Post-CI Build)
- First-launch creation of `/data/ORBIT/memory/` (and `/download0/ORBIT/memory/` fallback if `/data` is closed).
- Write/read/`fsync()` latency measurement under heavy chat + compaction on console NVMe.
- Legacy `orbit_memory.json` migration preserving real user data across a title-folder update.
- Power-loss/restart durability check and `ResourceManager` pressure transitions during `Qwen3.5-9B` + `mmproj`.

---

## 9. Risks & Unresolved Questions

1. **PS5 wall-clock skew:** Incorrect console RTC timestamps can distort time-based decay and episodic ordering. *Mitigation:* clamp negative/zero ages to `0`, combine monotonic sequence counters with timestamps, and never delete entries solely on wall-clock age.
2. **`fsync()` latency on PS5 storage:** Frequent `fsync()` on `/data/ORBIT/` or `/download0/ORBIT/` may introduce small per-turn stalls (compare with the ~1.2 MB/s title write cliff noted upstream). *Mitigation:* separate `general.jsonl` / `games/<id>.jsonl` / `active_<conv>.jsonl` so writes stay tiny (bytes/KiB, not whole history), and benchmark `fsync()` on FW 14.42.
3. **Episodic summarization quality on small models:** `Qwen3.5-0.8B` may hallucinate or lose specifics when summarizing long conversations. *Mitigation:* default to deterministic extractive compaction and keep LLM summarization explicitly opt-in with provenance tags.
4. **Legacy `GameNotesManager` vs `KnowledgeStore` ID reconciliation:** Existing `orbit_game_notes.json` profiles may have non-canonical IDs that do not match `KnowledgeStore` slugs. *Mitigation:* normalize read-only when unambiguous, never silently mutate `orbit_game_notes.json`, and let the user bind/re-tag manually in UI.
5. **`/download0/ORBIT` fallback space pressure:** Without full `/data` access, `memory/` shares the `16 GiB` `downloadDataSize` cap with models. *Mitigation:* strict per-file entry/byte caps and honest storage usage reporting in diagnostics.
6. **Current CI verification backlog:** Two Target B compile fixes (`dashboard.hpp` missing `#include "orbit_ui_state.hpp"` and `dashboard.cpp` forward placement of `sheet()`) await the user's next GitHub Actions rerun before Phase 2.5F and any Phase 2.6B work can be hardware-validated.

---

## 10. Recommended Phase 2.6B Implementation Sequence

Keep **`ORBIT_VERSION "0.2.3"` / `contentVersion "01.002.003"`** throughout all 2.6 subphases:

1. **2.6B — Core Types & Safe Storage Layer:** Add `memory_types.hpp` and `FilesystemPersistentMemoryStore` (isolated `general.jsonl`, `games/<id>.jsonl`, `episodic/`, `O_NOFOLLOW`+`fstat()`, `.bak` + `fsync()`, quarantine recovery, legacy `orbit_memory.json` non-destructive migration) + host tests.
2. **2.6C — Retrieval, Lifecycle & Fencing:** Add `MemoryRetriever` (BM25-lite, dedup, importance/decay, strict `game_id` isolation), `MemoryContextBuilder` (fenced trailing user turn), stop injecting memories into `build_system_prompt()` and observation prompts, wire `ResourceManager` budget & unlocked eviction hook, add injection/isolation/pressure tests.
3. **2.6D — Episodic Consolidation & `ConversationManager` Integration:** Bounded active transcript tail, deterministic extractive compaction into `summaries.jsonl`, fix `/remember` to respect `OrbitApp::active_game_id_`, stop ignoring `append_message` errors, add optional opt-in LLM summarization hook.
4. **2.6E — Native `Memory` Page UI & Controls:** Add scope tabs (`All` / `General` / `Game` / `History`), pin toggle, edit/update, delete confirmation, search/filter, and non-fatal storage health/migration banner on the existing `Memory` page + host UI tests.
5. **2.6F — CI Cross-Build & PS5 FW 14.42 Hardware Validation:** Run full GitHub Actions cross-build (Target A + Target B), verify artifact checks, deploy to PS5 FW 14.42, measure `fsync()` latency, confirm legacy migration & update persistence, and publish the Phase 2.6 validation report.
