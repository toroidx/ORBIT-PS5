# ORBIT — Build & Verification Status

This document tracks **exactly** what builds, what has been tested on desktop, what is stubbed, what upstream PS5LM verified on ≤13.60, and what still requires testing on your **PS5 Digital Edition (Firmware 14.42)**.

> **Phase 2.2A Hardware Launch Verified · Phase 2.4D Cross-Build Passed · Phase 2.5A Audit Complete · Phase 2.5B–2.5F Host-Tested (`docs/PHASE_2_5F_GAME_LIBRARY_REPORT.md`) · Phase 2.6A Audit Complete (`docs/PHASE_2_6A_PERSISTENT_MEMORY_AUDIT_REPORT.md`) · Phase 2.6B Host-Tested (`docs/PHASE_2_6B_STORAGE_IMPLEMENTATION_REPORT.md`) · Phase 2.6C Host-Tested (`docs/PHASE_2_6C_MEMORY_RETRIEVAL_REPORT.md`) · Phase 2.6D.1 Host-Tested (`docs/PHASE_2_6D_1_MEMORY_CUTOVER_REPORT.md`) · Phase 2.6D.2 Host-Tested (`docs/PHASE_2_6D_2_EPISODIC_LIFECYCLE_REPORT.md`).** ORBIT (`PPSA94700`, `v0.2.3` / `01.002.003`) **previously launched and rendered 7 native UI pages on PS5 FW 14.42**; the new **8-page UI (`Library` tab)**, Phase 2.5F flows, and Phase 2.6B–2.6D.2 persistent memory storage/retrieval/cutover/rollover/commands are **NOT YET VERIFIED on hardware**.  
> **5-Tier Verification Summary:** (1) Desktop host tests: **PASS** (16/16 suites, 137/137 checks/groups incl. Phase 2.6D.2 **16/16** `-Werror`, Phase 2.6D.1 **6/6** `-Werror`, Phase 2.6C **6/6** `-Werror`, Phase 2.6B **6/6** `-Werror`, RM **8/8**, Phase 2.5F **16/16** A–O/Q/R, UI **8/8** incl. Case P, 2.5E **6/6** A–O MOCK, 2.5D **6/6**, 2.5C **6/6**, 2.5B **9/9**, OrbitApp **11/11**, 2.4D **10/10 MOCK**, 0 warnings `-Werror`; `test-version-consistency.sh` OK for `0.2.3` / `01.002.003`) · (2) PS5 cross-build: **Pending manual CI rerun for Phase 2.5B–2.5F, 2.6B–2.6D.2 + `dashboard.{hpp,cpp}` compile fixes** *(Phase 2.4D passed)* · (3) Actual PS5 FW 14.42 launch & UI: **PASS (pre-2.5F 7-page UI)** *(8-page `Library` tab pending)* · (4) Model loading, `mmproj`, real multimodal inference, LAN upload, background observation, knowledge storage/retrieval/import/integration/Game Library, persistent memory v2/retrieval/cutover/rollover on FW 14.42: **NOT YET VERIFIED** · (5) Retail-game coexistence: **NOT YET VERIFIED**.

---

## 1. Environment Snapshot (Current Audit Container)

| Tool / Dependency | Present? | Notes |
| :--- | :---: | :--- |
| `g++` (GCC 12.2, C++17) / `make` | Yes | Built `orbit_cli`, `orbit_tests`, and `ps5_entry_stub.cpp` cleanly with zero warnings. |
| Node.js `v22.24.0` / npm / Vite 8 / TS | Yes | Used to verify root React prototype prior to native pivot. |
| CPU / RAM / Disk | 2 cores / 4.0 GiB / 283 GB free | Sufficient for `Qwen3.5-0.8B-Q4_K_M` CPU verification (~1.16 GiB peak RSS). |
| `clang` / `ld.lld` / `llvm-config` / `cmake` / `ninja` / `meson` / `patch` / `docker` | **No** | Required for PS5 cross-compilation (`docs/ORBIT_BUILD_ENVIRONMENT.md`). |
| `libsqlite3-dev` (`sqlite3.h`) / `libcurl` | **No** | Runtime `libsqlite3.so.0` exists, but headers are absent; `SQLITE=1` build could not be executed. |
| `PS5_PAYLOAD_SDK` / `PS5_Vulkan` / `PS5_Mesa` | **No** | Must be provisioned via `.github/workflows/orbit-ps5-crossbuild.yml` or Docker on x86-64 Linux. |
| `PS5LM` git submodules (`third_party/*`) | **No** | Not bundled inside `PS5LM.zip`; fetched directly by `scripts/setup-ps5-deps.sh`. |
| PS5 Digital Edition (FW **14.42**) | **No** | Hardware tests must be executed on user's console. |

---

## 2. Component Status Matrix

| Component / Target | Host Build | Host Tests | PS5 Cross-Build | PS5 ≤13.60 (Upstream) | PS5 **14.42** (ORBIT) | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`orbit-ps5` Core (`json_min`, `personality`, `config_store`, `FileMemoryStore`, `game_notes`, `conversation_manager`)** | **Built cleanly** (0 warnings) | **11/11 groups passed** | Not run | N/A | **Untested** | `-std=c++17 -O2 -Wall -Wextra -Wpedantic`. `ConfigStore` never persists API keys. `GameNotesManager` now persists atomically to JSON (`games_path`). |
| **`orbit-ps5` `SqliteMemoryStore`** | **Not built** (no `libsqlite3-dev`) | **Untested** | Not run | N/A | **Untested** | Compile-gated by `ORBIT_HAVE_SQLITE3`. Currently stores `memories`/`messages` only; game notes JSON works standalone without SQLite. |
| **`orbit-ps5` `OpenAiHttpProvider` + `PosixHttpTransport`** | **Built cleanly** (0 warnings) | **Passed (mock + loopback TCP)** | Not run | N/A | **Untested** | Phase 1.1 added strict EOF completion checks for chunked (`Decoder::Done`) and `Content-Length` responses (preserving close-delimited responses), plus consistent auto-discovered model ID tracking across streaming and non-streaming modes. |
| **`orbit-ps5` `main_cli` + `llama-server b12602` + `Qwen3.5-0.8B-Q4_K_M.gguf`** | **Built cleanly** (0 warnings) | **Phase 1 live CPU test passed** | N/A | N/A | **Untested** | Measured in Phase 1 (not re-run in Phase 1.1): load `3,331 ms`, prompt eval `43.35 tok/s`, gen `12.51 tok/s`, RSS `933–1,188 MiB` (`2` cores, `-ngl 0`, `--reasoning off`). |
| **`orbit-ps5` `LlamaCppFutureProvider`** | Header stub | Tested returns `ModelUnavailable` | N/A | N/A | **Untested** | Honest stub — no in-process `llama.cpp` linked yet. |
| **`orbit-ps5` `ps5_entry_stub.cpp`** | **Compiled & linked w/ host `g++`** (0 warnings) | N/A | Not run (`prospero-clang++` missing) | N/A | **Untested** | Honest stub with `NullAudioOutput`/`NullAudioInput` and no `libSce*` calls. |
| **`orbit-ps5/CMakeLists.txt`** | **Not executed** (no `cmake`) | N/A | Not run | N/A | N/A | Updated with `config_store.cpp` & `Threads::Threads`; `Makefile` used for host build. |
| **Root React/Vite Prototype (`src/`, `server.ts`)** | `vite build` + `tsc --noEmit` passed* | Manual/dev only | N/A (not for PS5) | N/A | N/A | Reference UI & future seed for `orbit-client` (untouched in Phase 1 & 1.1). |
| **PS5LM `v0.13.0` (`source/ps5lm/PS5LM-main/`)** | **Not built** (missing submodules/deps) | **Not run** | **Not run** | **Verified by upstream** (`docs/CONSOLE.md`, `docs/AUDIT.md`, FW 13.60) | **Unverified** | Upstream tested `Qwen3.5 9B` (55 tok/s), `0.8B` (207 tok/s), `Ornith-1.5-9B`, `Qwen3.8-27B`, `ftpsrv`, `LoadExec`. |
| **Unified `OrbitApp` + `Ps5PlatformBridge` (`ps5/app/orbit_app.*`, `orbit_ps5_adapter.*`)** | **Built cleanly** (0 warnings) | **8/8 + 5/5 passed** | **Passed** | N/A | **Launch & UI PASS** *(inference unverified)* | Launched on FW 14.42 Home screen; all 7 pages open, DualSense works, offline fallback responds, Suggested catalogue/Console/API render. |
| **Central `ResourceManager` (`orbit-ps5/src/core/resource_manager.*`)** | **Built cleanly** (0 warnings) | **8/8 tests passed** | **Passed** | N/A | **Unverified** | Phase 2.3D + 2.6D.1 fix: named cleanup hook replacement prevents dangling callbacks across `OrbitApp` re-init; non-deadlocking cleanup, measured-vs-budgeted telemetry, pressure hysteresis, single-slot GPU gate, vision buffer reuse/purge, `LoadExec` unload plan. |
| **ORBIT Branding & Versioning (`icon0.png`, `background.png`, `param.json`, `release-app.sh`)** | Verified (`512x512`/`3840x2160` RGB8 PNG) | **9/9 artifact + 8/8 logging + version check passed** | **Passed** (`pic0.dds`/`pic1.dds` auto-regenerated for `0.2.2`; pending rerun for `0.2.3`) | N/A | **Pending redeploy** | `contentVersion` aligned to `01.002.003` (`ORBIT_VERSION "0.2.3"`). Subphases `2.6A+` keep `0.2.3` until Phase `2.7`. See `docs/BRANDING_AND_ASSET_AUDIT.md`. |
| **Unified `orbit-server` (Authenticated LAN API)** | Not started | Not started | Not started | Not started | **Unverified** | Planned Phase 2.5+ / LAN companion. |
| **Controlled Visual Input & Hardened LAN Ingest (`visual_input.*`, `lan_frame_ingest.*`, `inference_scheduler.*`)** | **Built cleanly** (0 warnings) | **6/6 hardening tests passed** | **Passed** | PS5LM `mmproj` verified on Gemma/MiniCPM-V/d1 | **Unverified** | Phase 2.4B / 2.4B.1: full PNG CRC-32/DEFLATE/Adler-32, strict JPEG Huffman/framing (optional CI `ORBIT_HAVE_STB_IMAGE` pixel decode), CSPRNG `0600` token lifecycle, loopback/private bind default, rate limits, RAII temp cleanup, trusted-LAN plain HTTP only. |
| **Observation Controller & Background Worker (`observation_controller.*`, Settings → Observation UI)** | **Built cleanly** (0 warnings) | **6/6 + UI 6/6 passed** | **Passed** | N/A | **Unverified** | Phase 2.4C: 6 states (`Disabled`/`Paused`/`Observing`/`Processing`/`Memory Limited`/`Unavailable`), deduplication, coarse scene-change signal-only event candidates, configurable 1–2 FPS sampling, preemption, pressure degradation, DualSense controls. |
| **Multimodal Inference Adapter (`multimodal_adapter.*`, `main.cpp` runtime metadata wiring)** | **Built cleanly** (0 warnings) | **10/10 MOCK + OrbitApp 9/9 passed** | **Passed** | N/A | **Unverified** | Phase 2.4D: single `-np 1` slot reuse, `MultimodalCapability` wired from live `--mmproj`/`ModelInfo`, KV-prefix-safe trailing user turn attachments (`0104-sys-cache-mtmd`), honest stale/missing-projector/fallback notices, RAII temp buffer cleanup, JSON/SSE usage parsing, budgeted memory breakdown. **Host tests use mock transport, not real multimodal model inference.** |
| **Offline Game Knowledge Storage (`knowledge_types.hpp`, `knowledge_store.*`, `Ps5StoragePaths::knowledge_root()`)** | **Built cleanly** (0 warnings, `-Werror`) | **9/9 + OrbitApp 10/10 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.5B: `IKnowledgeStore`, PS5-safe `O_NOFOLLOW`+`fstat()`, canonical `game_id`, strict UTF-8, SHA-256, bounded JSONL + byte offsets, atomic `registry.json`, `.bak` rollback, `ResourceManager` budgeted fields & unlocked eviction hook. |
| **Offline Knowledge Retrieval Engine (`knowledge_retriever.*`, `"ORBX"` v1 index)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 headers) | **6/6 passed** *(2,500 docs host: `54.99–61.16 ms` build, `21.48–22.71 ms` warm load, `0.05–0.06 ms` avg query)* | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.5C: `IKnowledgeRetriever`, `Bm25KnowledgeRetriever`, UTF-8-safe tokenizer, BM25 + boosts, strict `game_id` isolation & spoiler filtering, `1,600`-byte context cap, CRC-32/SHA-256 `index.dat` + `index.meta.json` w/ atomic rebuild, `ResourceManager` eviction + streaming fallback, `mark_index_stale()`. |
| **Offline Knowledge Importer & Validator (`knowledge_importer.*`, `Ps5StoragePaths::knowledge_inbox_dir()`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 headers) | **6/6 passed** *(incl. 2,000-entry streaming JSONL import & update)* | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.5D: `IKnowledgeImporter`, `KnowledgeImporter`, JSON packs, streaming JSONL, deterministic UTF-8-safe Markdown/TXT chunking, strict validation/SHA-256/symlink/traversal defense, staged rollback-safe `commit_staged_pack()`, selective `mark_index_stale()`, cancellation & `ResourceManager` pressure handling. |
| **Offline Knowledge Inference Integration (`knowledge_context.*`, `ConversationManager`, `MultimodalInferenceAdapter`, `OfflineFallbackProvider`, `OrbitApp`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 headers) | **6/6 A–O MOCK + OrbitApp 11/11 + UI 8/8 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.5E: fenced `[Retrieved Game Reference — Untrusted Data]` trailing user turn, prompt-injection sanitization, UTF-8-safe strict byte limits, static `build_system_prompt()` & clean history, multimodal coexistence, `OfflineFallbackProvider` raw-excerpt labeling, `ResourceManager` pressure & cancellation, additive `OrbitUiSnapshot` status. **Host tests use mock providers, not real LLM inference.** |
| **Game Library & Knowledge Management (`Library` page, `OrbitApp`, `Dashboard`, `main.cpp`, `orbit_ui_state.hpp`, `config_store.*`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 headers) | **16/16 A–O/Q/R + UI 8/8 (Case P) passed** | **Pending manual CI rerun** *(local `dashboard.{hpp,cpp}` fixes applied)* | N/A | **Unverified** | Phase 2.5F: 8th dock tab `Library`, active game switch/clear, inbox scan/validate/import/update/cancel, per-game detail & index rebuild, confirmed deletion w/ registry-first removal, persisted `Settings → ORBIT → Spoiler filter`, `Chat` unobtrusive status line, DualSense navigation, `input_sha256` duplicate check & metadata honesty. |
| **Persistent Memory Architecture (`docs/PHASE_2_6A_PERSISTENT_MEMORY_AUDIT_REPORT.md`)** | Docs only | N/A | N/A | N/A | **Unverified** | **Phase 2.6A audit complete** (isolated General/Per-Game/Episodic design, static system prompt + fenced trailing user turn, safe `/data/ORBIT/memory/` layout, `ResourceManager` budget/eviction hooks). |
| **Persistent Memory Core Types & Storage (`memory_types.hpp`, `memory_store_v2.*`, `Ps5StoragePaths::memory_root()`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 syntax) | **6/6 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.6B (`docs/PHASE_2_6B_STORAGE_IMPLEMENTATION_REPORT.md`): `IPersistentMemoryStore`, `FilesystemPersistentMemoryStore`, `O_NOFOLLOW`+`fstat()`, atomic `.bak` writes, quarantine, memory-only fallback, non-destructive idempotent legacy `orbit_memory.json` migration. |
| **Persistent Memory Retrieval, Lifecycle & Prompt Integration (`memory_retriever.*`, `memory_context.*`, static `build_system_prompt()`, `ResourceManager`, `OrbitApp`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 syntax) | **6/6 + OrbitApp 11/11 + UI 8/8 + GL 16/16 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.6C (`docs/PHASE_2_6C_MEMORY_RETRIEVAL_REPORT.md`): BM25-lite + importance/recency/pin scoring, exact dedup & Jaccard `>= 0.85` near-duplicate suggestions, strict General/Game/Episodic isolation, fenced `[Saved Personal Memory — Untrusted Data]` trailing user turn, static system prompt & observation isolation, `ResourceManager` `2 MiB`/`512 KiB` budgeted caps & unlocked cleanup. |
| **V2 Memory Cutover (`ConversationManager`, `OrbitApp`, `memory_store_v2.cpp`, `memory_cutover_tests.cpp`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 syntax) | **6/6 + OrbitApp 11/11 + UI 8/8 + GL 16/16 + RM 8/8 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.6D.1 (`docs/PHASE_2_6D_1_MEMORY_CUTOVER_REPORT.md`): `MemoryStoreV2` authoritative in `OrbitApp` (legacy `FileMemoryStore` removed), exact ID+SHA-256 read-back verification in legacy migration, read-only `orbit_memory.json` preservation, structured V2 errors w/ zero silent fallback, strict `/remember` & `active_game_id_` isolation. |
| **Episodic Rollover, Compaction & Explicit Memory Commands (`memory_types.hpp`, `memory_store_v2.*`, `memory_retriever.cpp`, `memory_context.*`, `conversation_manager.*`, `orbit_app.cpp`, `episodic_lifecycle_tests.cpp`)** | **Built cleanly** (0 warnings, `-Werror`, C++17 & C++20 syntax) | **16/16 passed** | **Pending manual CI rerun** | N/A | **Unverified** | Phase 2.6D.2 (`docs/PHASE_2_6D_2_EPISODIC_LIFECYCLE_REPORT.md`): deterministic immutable `archive_<conv>_<NNNNNN>.jsonl` rollover (active <=100, zero loss, UTF-8/SHA-256 verified, crash-safe active-last rewrite, hash-conflict abort), archive-aware isolated retrieval, self-echo exclusion, hardened `/remember`, `/memories`, `/forget` (`--force` pinned protection, ambiguity & bulk refusal), rejected game-scope saves without `active_game_id_`. |
| **DualSense Audio Out (speaker) / Audio In (mic)** | Not started | Not started | Not started | **Absent in PS5LM** (TV/standard `AudioOut` cues only) | **Unverified** | Planned Phase 2.7 hardware probe. |
| **In-Game Overlay / Live Framebuffer Capture** | Not started | Not started | Not started | Absent in both repos | **Unverified** | Planned Phase 2.8 R&D (standalone app cannot read retail framebuffer). |

*\*React prototype was verified prior to the Phase 1 C++ milestone and was not modified in Phase 1 or Phase 1.1.*

---

## 3. Existing Verification Checks Available to Run

### Host C++17 Foundation (Works Today)
```sh
make -C orbit-ps5 all
make -C orbit-ps5 test
# With libsqlite3-dev installed:
make -C orbit-ps5 SQLITE=1 test
```

### Host Web Prototype (Works Today)
```sh
npm run lint
npm run build
```

### PS5LM Reference Tests (Requires Populated Submodules & Linux Toolchain)
- `source/ps5lm/PS5LM-main/scripts/test-app-host.sh` — host unit tests for PS5LM's `model_plan`, `settings`, `market`, `report`, `activity`, `ftp_writer`, `usb_input`, `log_sink`, `prompt_cache_writer`.
- `source/ps5lm/PS5LM-main/scripts/test-native-build.sh` — pinned-source static native build validation (documented in `docs/CI.md`).
- **Status here:** **Not run** because submodules (`third_party/*`) and `PS5_Vulkan` deps are absent.

---

## 4. Hardware Verification Checklist Required on PS5 FW 14.42

Before claiming **any** PS5 FW 14.42 compatibility, record console logs for each item:

- [x] Native title (`PPSA94700`, no `amm` block, `flexibleMemorySize: 256 MiB`) launches from Home on FW 14.42.
- [x] `ps5-homebrew-ui` + `ps5-opengl` symbol-isolated `libps5lm_gl.a` renders all 7 ORBIT pages (Home, Chat, Models, Memory, Settings, Console, API) with DualSense navigation & offline fallback on FW 14.42.
- [ ] Record exact `sceKernelGetDirectMemorySize()` and free flexible memory from `app.log` / `orbit_runtime_status.txt` on FW 14.42.
- [ ] `compat_app.c` POSIX shims (`getaddrinfo`, `accept4`, `poll`) pass loopback + LAN socket tests on FW 14.42.
- [ ] Loopback `ps5lm-ftpsrv.elf` (port `2123`) writes a >2.5 GB test file cleanly without the ~1.2 MB/s title write cliff.
- [ ] `libvulkan_radeon.ps5.a` (built with `patches/mesa/0007–0010`) initializes Vulkan 1.4 on FW 14.42 and passes `Qwen3.5-0.8B-Q4_K_M` inference without `VK_ERROR_DEVICE_LOST`.
- [ ] `Qwen3.5-9B-Q4_K_M` (text-only, then + `mmproj`) and `Qwen3.8-27B UD-Q2_K_XL` load, generate tokens, and log exact `tok/s` and free direct memory.
- [ ] `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` restarts ORBIT cleanly and restores the full direct-memory pool.
- [ ] Verify `/data/ORBIT/` config, memory, game notes, and models survive a folder update (`docs/RELEASE_AND_UPDATES.md`).
- [ ] Retail-game coexistence check & isolated probe for DualSense speaker / `libSceAudioIn` microphone access.
