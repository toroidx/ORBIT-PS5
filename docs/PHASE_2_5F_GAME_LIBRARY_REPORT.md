# ORBIT — Phase 2.5F: Game Library & Knowledge Management Report

> **Date:** 2026-12-28  
> **App Identity (unchanged):** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01` · `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002`  
> **Target Console:** PS5 Digital Edition, Firmware **14.42**  
> **Phase Scope:** Native Game Library & Knowledge Management built strictly on top of existing Phase 2.5B–2.5E infrastructure (**no parallel knowledge system**, **Phase 2.6 NOT started**).

---

## 1. Executive Summary

Phase 2.5F adds the complete native **Game Library** dock page (`Library`, 8th tab), per-game knowledge management details view, safe local inbox import/update/cancel flow, explicit confirmation-gated deletion, persistent **Spoiler filter** setting (`Settings → ORBIT → Spoiler filter`), and unobtrusive **Chat** knowledge status indicator.

All **12 host test suites** (including new Phase 2.5F Cases **A–R**) and the C++20 `orbit_ui_state.hpp` syntax check pass with **zero warnings** under `-Wall -Wextra -Wpedantic -Werror`. **No PS5 cross-build or PS5 FW 14.42 hardware execution was performed in this container.**

---

## 2. Preserved Invariants

- Title ID `PPSA94700`, Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`, `ORBIT_VERSION "0.2.2"`, and `param.json` `contentVersion "01.002.002"` unchanged (`test-version-consistency.sh` PASS).
- Target A baseline (`PPSA99575`) untouched.
- All **75** PS5LM `.patch` files preserved unchanged.
- **0** `.gguf` / model binary files added.
- Zero `lstat()` calls in new/updated filesystem paths (`O_RDONLY | O_NONBLOCK | O_NOFOLLOW` + `fstat()` throughout).
- No external dependencies or parallel knowledge systems added.
- No Git branch created and no push/sync executed.

---

## 3. Architecture & Changes

### 3.1 Core Persistence & Retrieval Hardening
- **`orbit-ps5/src/core/config_store.{hpp,cpp}`:** Added `RuntimeConfig::knowledge_max_spoiler` (default `"none"`, accepts `"none"`, `"mid"`, `"late"`), serialized/deserialized in `orbit_config.json`.
- **`orbit-ps5/src/core/game_notes.{hpp,cpp}`:** Added `GameNotesManager::clear_active_game()` (clears active ID without deleting profiles or notes).
- **`orbit-ps5/src/core/knowledge_retriever.{hpp,cpp}`:** Added `IKnowledgeRetriever::clear_active_game()` and implemented `Bm25KnowledgeRetriever::clear_active_game()` to unload the active index and shrink scratch buffers **without** setting `cache_suspended_ = true` (fixing a key distinction vs. `release_cache(Critical)`).
- **`orbit-ps5/src/core/knowledge_store.cpp`:**
  - Updated `FilesystemKnowledgeStore::remove_game()` to check `PathUnsafe` first and persist `registry.json` removal **before** deleting game directory contents so partial write failures never leave a dangling live registry entry.
  - Added optional backwards-compatible `input_sha256` field to `GameKnowledgeManifest` (`manifest.json`) so identical re-imports are reliably detected as duplicates across timestamps.
- **`orbit-ps5/src/core/knowledge_importer.cpp`:**
  - Stopped inventing `"PS5"` when a JSON pack omits `"platform"` (metadata honesty).
  - Recorded `manifest.input_sha256 = res.input_sha256` prior to `commit_staged_pack()`.

### 3.2 `OrbitApp` Game Library API & UI View Models
- **`source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}`:**
  - Added copyable view DTOs: `GameLibraryEntryView`, `SpoilerDistributionView`, `GameKnowledgeDetailView`, `InboxPackStatus`, `InboxPackItem`, `InboxValidationView`, `KnowledgeImportUiPhase`, `KnowledgeImportUiState`.
  - Extended `OrbitUiSnapshot` with `active_game_id`, `library_games`, `inbox_packs`, `inbox_validation`, `knowledge_import`, `knowledge_spoiler_level`, `knowledge_inbox_dir`, `knowledge_last_action_message`, and `knowledge_last_action_error`.
  - Added `OrbitApp` APIs: `clear_active_game()`, `refresh_game_library()`, `scan_knowledge_inbox()`, `validate_inbox_pack()`, `import_inbox_pack_sync()`, `start_inbox_pack_import()`, `cancel_knowledge_import()`, `is_knowledge_import_active()`, `inspect_game_details()`, `rebuild_game_index()`, `remove_game_knowledge()`, `spoiler_level()`, and `set_spoiler_level()`.
  - `set_active_game()` now resolves both `GameNotesManager` profiles and registered `KnowledgeStore` packs, clears `game_notes_` active ID when selecting a knowledge-only pack, and calls `knowledge_retriever_->clear_active_game()` when switching games so stale cross-game references never leak while `ConversationManager` history remains intact.
  - Separate cancellable `import_worker_` thread joined cleanly in `shutdown()`.
  - Inbox scanning uses `open(..., O_RDONLY | O_NONBLOCK | O_NOFOLLOW)` + `fstat()` + `fdopendir()` (no `lstat()`).
  - Restores `knowledge_config_.max_spoiler_level` from `orbit_config.json` on `init()`.

### 3.3 Native PS5 UI & DualSense Controls
- **`source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp`:**
  - Extended `KnowledgeStatusView` with `.chat_line` (preserving `.badge`).
  - Added `spoiler_display_label()`, `spoiler_description()`, `next_spoiler_level()`, `format_storage_bytes()`, `index_status_label()`, `inbox_status_label()`, `import_phase_label()`, and pure `LibraryCursorState` helper.
- **`source/ps5lm/PS5LM-main/ps5/app/dashboard.{hpp,cpp}`:**
  - Added 8th dock page `Library` (`kPages = 8`, `kLibraryPage = 2`, `kDockPitch = 114.0f`).
  - Implemented `Games` list, `Inbox` discovery/validation/import/update/cancel flow, per-game `Details` view (metadata, entry count, categories, tags, spoiler distribution, index status/size/RAM residency, source/license, health, rebuild/activate/clear/remove actions), and confirmation modals for delete, import, and update.
  - Added `Settings → ORBIT → Spoiler filter` row and picker (`No spoilers` / `Mid-game spoilers` / `Late-game spoilers`, default `No spoilers`, honest metadata-dependence copy).
  - Added unobtrusive `kv.chat_line` status line in `draw_chat()`.
  - Added full DualSense navigation (`L1`/`R1`, D-pad, `X`, `Circle`, `Square`, `Triangle`).
- **`source/ps5lm/PS5LM-main/ps5/app/main.cpp`:**
  - Wired `orbit_spoiler`, `orbit_lib_refresh`, `orbit_lib_activate`, `orbit_lib_clear_active`, `orbit_lib_inspect`, `orbit_lib_validate`, `orbit_lib_import`, `orbit_lib_cancel_import`, `orbit_lib_rebuild_index`, and `orbit_lib_remove` (failing closed if `confirmed == 0`).

---

## 4. Bugs Caught & Fixed During Host Verification

1. **Fabricated missing `platform` metadata:** `KnowledgeImporter` previously defaulted empty `platform` to `"PS5"`, and `OrbitApp` left `req.platform` at `"PS5"`. Fixed so missing `platform` stays empty (`""`) and is omitted rather than fabricated.
2. **Duplicate pack detection across timestamps:** `OrbitApp::validate_inbox_pack()` compared `entries_sha256`, which includes wall-clock `updated_at_ms` per entry line. Added optional backwards-compatible `input_sha256` on `GameKnowledgeManifest` so identical packs reliably report `DuplicatePack` while modified packs report `UpdateAvailable`.
3. **Cache suspension on game switch/clear:** Added `clear_active_game()` on `IKnowledgeRetriever` / `Bm25KnowledgeRetriever` instead of calling `release_cache(Critical)`, ensuring retrieval resumes immediately when re-activating or switching games.
4. **`main.cpp` validation notification fields:** Fixed `orbit_lib_validate` dispatch to inspect `InboxValidationView::status` and `::summary`.

---

## 5. Verification Results (Host Only)

Compiler flags: `-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread` (plus C++20 `-fsyntax-only -Wall -Wextra -Wpedantic -Werror` for `orbit_ui_state.hpp`).

| Suite | Result | Notes |
| :--- | :---: | :--- |
| `orbit_tests` | **PASS (11/11)** | Core regression suite |
| `resource_manager_tests` | **PASS (7/7)** | Telemetry, hysteresis, pressure & reentrancy |
| `visual_input_tests` | **PASS (6/6)** | Phase 2.4B.1 hardening regression |
| `observation_controller_tests` | **PASS (6/6)** | Phase 2.4C regression |
| `multimodal_adapter_tests` | **PASS (10/10 MOCK)** | Phase 2.4D regression |
| `knowledge_store_tests` | **PASS (9/9)** | Phase 2.5B + safe `remove_game()` order |
| `knowledge_retriever_tests` | **PASS (6/6)** | Phase 2.5C (`2500 docs`: `65.01 ms` build, `21.56 ms` warm load, `0.06 ms` avg query) |
| `knowledge_importer_tests` | **PASS (6/6)** | Phase 2.5D + optional `input_sha256` & empty platform |
| `knowledge_inference_integration_tests` | **PASS (6/6 MOCK)** | Phase 2.5E regression |
| `orbit_app_ps5_host_test` | **PASS (11/11)** | `OrbitApp` & storage integration |
| `orbit_ui_host_test` | **PASS (8/8)** | Includes **Case P** (`LibraryCursorState`, modals, spoiler labels, formatters, `chat_line`) |
| `game_library_tests` | **PASS (16/16)** | Phase 2.5F Cases **A–O, Q, R** (empty library, metadata honesty, selection, switching, clearing, cross-game isolation, inbox discovery, valid/invalid import, duplicate/update, cancellation, index rebuild, confirmed deletion, spoiler filter + restart persistence, `ResourceManager` pressure, 2.5E integration, multimodal fallback) |
| `orbit_ui_state.hpp` (C++20 syntax) | **PASS (0 warnings)** | Matches `dashboard.cpp` C++20 mode |
| `test-version-consistency.sh` | **PASS** | `0.2.2` / `01.002.002` / `PPSA94700` |
| `test-verify-orbit-artifact.sh` | **PASS (9/9)** | Artifact self-tests |
| `bash -n` on build/test scripts | **PASS** | `build-app.sh`, `test-orbit-app-host.sh` |

### Automated Test Case Matrix (A–R)
- **A** Empty library — `game_library_tests` PASS
- **B** Multiple games & metadata honesty (omits missing platform) — `game_library_tests` PASS
- **C** Selection by display name & ID — `game_library_tests` PASS
- **D** Active game switching (preserves chat history, clears prior refs) — `game_library_tests` PASS
- **E** Clearing active game (unloads index without suspending cache) — `game_library_tests` PASS
- **F** Cross-game isolation after switch — `game_library_tests` PASS
- **G** Inbox discovery (`.json`, `.jsonl`, `.md`, `.txt`, `.bin` flagged, hidden/dir/symlink ignored) — `game_library_tests` PASS
- **H** Valid import workflow — `game_library_tests` PASS
- **I** Invalid / traversal / unsupported import rejection — `game_library_tests` PASS
- **J** Duplicate detection & explicit update confirmation — `game_library_tests` PASS
- **K** Background import cancellation & cleanup — `game_library_tests` PASS
- **L** Index rebuild (keeps non-active game unloaded from RAM) — `game_library_tests` PASS
- **M** Confirmed deletion (fails closed if unconfirmed, preserves other games/memories/history) — `game_library_tests` PASS
- **N** Spoiler filter immediate effect & `orbit_config.json` restart persistence — `game_library_tests` PASS
- **O** `ResourceManager` Elevated/Critical pressure gating — `game_library_tests` PASS
- **P** UI navigation, focus, modal unwind, spoiler helpers, formatters, `chat_line` — `orbit_ui_host_test` PASS
- **Q** Phase 2.5E inference integration regression — `game_library_tests` & `knowledge_inference_integration_tests` PASS
- **R** Existing multimodal request construction & honest fallback without `mmproj` — `game_library_tests` & `multimodal_adapter_tests` PASS

---

## 6. Verification Tier Separation & Remaining PS5 FW 14.42 Checklist

| Tier | Status |
| :--- | :--- |
| Desktop host tests (with mock LLM providers) | **PASS** (12/12 suites, 0 warnings) |
| PS5 cross-build (`.github/workflows/orbit-ps5-crossbuild.yml`) | **NOT YET RUN** for Phase 2.5F |
| Actual PS5 FW 14.42 launch & 8-page UI (`Library` tab) | **NOT YET VERIFIED** *(7-page pre-2.5F launch was previously verified)* |
| Real on-console pack import, index rebuild, deletion, spoiler persistence | **NOT YET VERIFIED** |
| Real LLM model loading & inference on FW 14.42 | **NOT YET VERIFIED** |

### PS5 FW 14.42 Hardware Checklist
- [ ] Run CI cross-build and confirm `dashboard.cpp` + `main.cpp` link cleanly with `prospero-lld`.
- [ ] Confirm 8-page dock layout (`kDockPitch = 114.0f`) fits cleanly on 1920×1080 TV without overlapping bottom-right hints.
- [ ] Exercise DualSense navigation (`L1`/`R1`, D-pad, `X`, `Circle`, `Square`, `Triangle`) across Games, Inbox, Details, and confirmation modals.
- [ ] Drop a real `.json`/`.md` pack into `/data/ORBIT/knowledge/inbox/`, validate, import, activate, switch games, rebuild index, and confirm deletion leaves other packs intact.
- [ ] Verify `Settings → ORBIT → Spoiler filter` persists across `LoadExec` restart and updates `Chat` retrieval behavior.
- [ ] Confirm `Chat` unobtrusive knowledge status line displays cleanly alongside streaming replies.
