# ORBIT — Phase 2.5E Report: Inference Integration (Game Knowledge Retrieval → Existing Inference Pipeline)

> **Status:** **Implemented & Host-Tested (MOCK inference providers only — zero warnings under `-Wall -Wextra -Wpedantic -Werror`).**  
> **Phase 2.5F:** **NOT started.**  
> **Identity (unchanged):** `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
> **Target Hardware:** PS5 Digital Edition · Firmware **14.42** *(PS5 cross-build CI rerun & hardware inference/multimodal validation remain pending)*.

---

## 1. Objective & Architectural Boundaries

Phase 2.5E connects the existing offline game knowledge storage (Phase 2.5B) and BM25 retrieval engine (Phase 2.5C) to ORBIT's existing inference pipeline — **without** creating a second inference engine, a second server, SQLite/FTS5, embeddings, or a new UI page.

Strict invariants preserved:
- `build_system_prompt()` remains **static / byte-identical** across queries; retrieved passages are never injected into the system prompt.
- `ConversationManager` stored history (`history_` and `orbit_memory.json`) never stores retrieved passages or image bytes.
- Retrieved game knowledge is appended **strictly** to the outbound trailing user turn inside `[Retrieved Game Reference — Untrusted Data] ... [/Retrieved Game Reference]`, preserving `llama.cpp` patch `0104-sys-cache-mtmd` prefix KV caching.
- Multimodal image attachments (`image_url`) and retrieved game reference text coexist in the **same trailing user turn**.
- Normal chat continues cleanly if no game is active, no pack is imported, the DB/index is missing/corrupt/stale, no relevant passages match, memory pressure is Critical, or retrieval errors occur.
- No UI page was added; existing `OrbitUiSnapshot` and `orbit_ui_state.hpp` carry additive status metadata only.

---

## 2. Files Added & Modified

### Added
- `orbit-ps5/src/core/knowledge_context.hpp` / `.cpp` — Bounded offline knowledge context builder, untrusted-text sanitization, prompt-injection fencing, UTF-8-safe truncation, and `ResourceManager` pressure/cancellation handling.
- `orbit-ps5/tests/knowledge_inference_integration_tests.cpp` — Automated test suite covering cases **A–O** using mock providers and mock HTTP transport.
- `docs/PHASE_2_5E_INFERENCE_INTEGRATION_REPORT.md` — This report.

### Modified
- `orbit-ps5/src/providers/inference_provider.hpp` — Added `KnowledgeReferenceExcerpt` and optional read-only `knowledge_context_block`, `knowledge_references`, and `knowledge_status_note` fields on `InferenceRequest`.
- `orbit-ps5/src/providers/offline_fallback_provider.hpp` — Renders clearly labeled **Offline Game Reference Excerpts** (explicitly stating no local AI model generated the reply) separately from general fallback guidance and unavailable-info notices; extracts only the user's own question after `\n\nUser question:\n` for fallback keyword matching.
- `orbit-ps5/src/core/conversation_manager.hpp` / `.cpp` — Added optional trailing `const KnowledgeContextResult* knowledge_ctx = nullptr` parameter on `send_user_message()` and knowledge status fields on `SendTurnResult`. Keeps `history_` and `build_system_prompt()` completely free of retrieved text.
- `orbit-ps5/src/providers/multimodal_adapter.hpp` / `.cpp` — Added `build_user_prompt_with_contexts()` and optional trailing `const std::string& knowledge_context_block = {}` parameter on `infer_interactive()` so visual metadata, retrieved game context, and `image_url` attachments share the same trailing user turn.
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` / `.cpp` — Owned `FilesystemKnowledgeStore`, `Bm25KnowledgeRetriever`, `KnowledgeImporter`, and `KnowledgeContextBuilder` under `platform_.paths().knowledge_root()`; registered both unlocked `ResourceManager` cleanup callbacks; wired active-game retrieval on `ask_sync()` and `ask_with_visual_context_full()`; exposed additive fields on `OrbitUiSnapshot` (`active_game_knowledge_status`, `knowledge_entry_count`, `last_retrieved_refs`, `last_retrieval_skipped`, `last_retrieval_reason`) and knowledge status lines in `orbit_runtime_status.txt`.
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp` — Added pure `KnowledgeStatusView` / `derive_knowledge_status()` helper (no new UI page).
- `orbit-ps5/tests/orbit_app_ps5_host_test.cpp` — Added Phase 2.5E `OrbitApp` active-game retrieval, `OrbitUiSnapshot`, and clean-history verification (11/11).
- `orbit-ps5/tests/orbit_ui_host_test.cpp` — Added `derive_knowledge_status()` verification (7/7).
- `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh`, `source/ps5lm/PS5LM-main/scripts/build-app.sh` (Target B only; Target A untouched).
- `docs/ROADMAP.md`, `docs/BUILD_STATUS.md`.

---

## 3. Context Builder, Fencing & Real Attribution

- **Defaults (`KnowledgeContextConfig`):** `enabled = true`, `max_entries = 5`, `max_context_bytes = 1600`, `max_spoiler_level = SpoilerLevel::None`, `min_score = 0.0`, optional category/tag filters.
- **Strict Byte Accounting:** `KnowledgeContextBuilder::build_for_query()` reserves space for the opening fence, header, per-entry metadata line, trailing newline, and closing fence before truncating content on a UTF-8 codepoint boundary so `formatted_block.size() <= eff_max_bytes` always holds.
  - Note: The retriever is queried with `kMaxSearchContextBytesCap` (4 KiB) so long matching entries are truncated cleanly by `KnowledgeContextBuilder` instead of being silently dropped under tighter or `Elevated`-pressure budgets.
- **Fencing & Sanitization (`sanitize_untrusted_knowledge_text`):**
  - Normalizes `\r\n` / `\r` to `\n`, strips ASCII C0 control characters (except `\n`, `\t`) and `0x7F`, collapses excessive blank lines.
  - Neutralizes closing/opening fence-breakout attempts (`[/Retrieved Game Reference]`, `[Retrieved Game Reference`) and common chat-template role markers (`<|im_start|>`, `<|im_end|>`, `<|system|>`, `<|user|>`, `<|assistant|>`, `<|eot_id|>`, `<<SYS>>`, `<</SYS>>`, `[INST]`, `[/INST]`) case-insensitively.
- **Real Source Attribution:** Every passage includes `hit.entry.source` and `id=<entry.id>`. Empty source strings are explicitly labeled `(unspecified local source)` — never fabricated.

---

## 4. ResourceManager, Cancellation & Error Handling

- **Lock Ordering:** `OrbitApp` reads `active_game_id` and `knowledge_config_` briefly under `mutex_`, then calls `KnowledgeContextBuilder::build_for_query()` unlocked. Both `knowledge_cache` and `knowledge_retriever_index` cleanup callbacks run outside `ResourceManager` mutexes.
- **Memory Pressure Behavior:**
  - `Elevated`: reduces `max_entries` to `<= 3` and `max_context_bytes` to `<= 900`.
  - `Critical`: skips retrieval (`SkippedMemoryPressure`, `skipped = true`) and calls `retriever_->release_cache(PressureLevel::Critical, "critical_pressure_skip_retrieval")`.
- **Cooperative Cancellation:** Checked before manifest read, before `init_game()`/`build_or_load_index()`, before `search()`, and after `search()`.
- **Failure Isolation:** Missing game, empty pack, invalid canonical `game_id`, corrupt `manifest.json`, corrupt `index.dat` (marked stale and rebuilt or reported `IndexUnavailable`), or exceptions never interrupt normal chat.

---

## 5. Bugs Found & Fixed During Phase 2.5E Testing

1. **Oversized hits dropped under tight/Elevated budgets:** Passing `eff_max_bytes` straight to `Bm25KnowledgeRetriever::search()` caused single entries larger than `eff_max_bytes` to return zero hits. Fixed by querying up to `kMaxSearchContextBytesCap` (4 KiB) and truncating strictly inside `KnowledgeContextBuilder`.
2. **Off-by-one trailing newline byte in `KnowledgeContextBuilder`:** Content budget did not reserve the `'\n'` appended after each excerpt, allowing `formatted_block.size() == eff_max_bytes + 1`. Fixed by reserving 1 byte (`remaining - meta_str.size() - 1`).
3. **Host test shutdown overwrite:** `orbit_app_ps5_host_test.cpp` seeded `orbit_game_notes.json` before calling `app.shutdown()`, which saved the old empty list over it. Fixed by shutting down before seeding and re-initializing.

---

## 6. Verification Results (Host Only — No PS5 Hardware Claims)

| Check | Result |
| :--- | :--- |
| Strict headers (`core/knowledge_context.hpp`, `orbit_app.hpp`, `orbit_ui_state.hpp`) C++17 & C++20 `-Wall -Wextra -Wpedantic -Werror` | **PASS** (0 warnings) |
| `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` & `bash -n scripts/test-orbit-app-host.sh` | **PASS** |
| `orbit_tests` | **11/11 PASS** |
| `resource_manager_tests` | **7/7 PASS** |
| `visual_input_tests` | **6/6 PASS** |
| `observation_controller_tests` | **6/6 PASS** |
| `multimodal_adapter_tests` (MOCK) | **10/10 PASS** |
| `knowledge_store_tests` | **9/9 PASS** |
| `knowledge_retriever_tests` (`[PERF host 2500 docs] build=55.61ms warm_load=22.17ms avg_query=0.05ms index_dat=531.11KiB est_ram=1769.55KiB terms=2527`) | **6/6 PASS** |
| `knowledge_importer_tests` | **6/6 PASS** |
| `knowledge_inference_integration_tests` (Cases A–O, **MOCK providers**) | **6/6 test groups PASS** |
| `orbit_app_ps5_host_test` (`-Werror`) | **11/11 PASS** |
| `orbit_ui_host_test` (`-Werror`) | **7/7 PASS** |
| `scripts/test-version-consistency.sh` | **OK (`0.2.2 / 01.002.002 / PPSA94700`)** |

*Note: Executing the full `scripts/test-orbit-app-host.sh` script in a single AI Studio shell call hit the remote exec-stream timeout while repeatedly recompiling shared `.cpp` files at `-O2`; all binaries were compiled and verified cleanly using prebuilt object files from `make -C orbit-ps5 all`.*

---

## 7. Known Limitations & Unverified Hardware Items

- **Mock Providers Only:** Host integration tests validate prompt structure, fencing, isolation, history purity, multimodal payload composition, `OfflineFallbackProvider` labeling, and `ResourceManager` pressure behavior with mock providers/transports. **Real LLM answer quality, model loading, vision projector (`mmproj`) loading, and multimodal inference are NOT validated here.**
- **PS5 Cross-Build CI:** Needs a manual GitHub Actions rerun to confirm Target B (`PPSA94700`) links `knowledge_context.cpp` cleanly with `prospero-lld` (Target A `PPSA99575` was not modified).
- **PS5 FW 14.42 Runtime:** Knowledge storage, retrieval, importing, and inference integration have **not yet** been executed on real PS5 hardware.
- **No New UI Yet:** Game library browser, importer triggers, spoiler-level settings, and inline source citation display belong to **Phase 2.5F**, which has **NOT started**.
