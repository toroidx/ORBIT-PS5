# ORBIT — Phased Implementation Roadmap

Each phase produces a **buildable, testable milestone**. Do not advance past a blocking hardware verification gate without recording real console measurements.

> **Target Console:** PS5 Digital Edition · Firmware **14.42** (**Launch & 7-page Native UI VERIFIED**; 4-tab Phase 2.6E UI, native IME, exit dialog, voice/audio probe, model loading, `mmproj`, multimodal inference & retail-game coexistence **NOT YET VERIFIED**)  
> **Current Position:** **Phase 2.7A — Audio Architecture & Hardware Capability Audit** COMPLETE · **Phase 2.7B — SDK Audit & Isolated Audio Probe** Host-Tested (CI & FW 14.42 pending) · **Phase 2.7C — Portable Voice Core** COMPLETE locally · **Phase 2.7D — Speech Recognition (STT)** COMPLETE locally · **Phase 2.7E — Text-to-Speech (TTS)** COMPLETE locally · **Phase 2.7F — Voice UI & Push-to-Talk Integration** COMPLETE locally (`docs/PHASE_2_7F_VOICE_UI_INTEGRATION_REPORT.md`; **`ORBIT_VERSION "0.2.4"` / `contentVersion "01.002.004"`**; CI cross-build & FW 14.42 hardware probe pending).  
> **5-Tier Verification Status:** (1) Desktop host tests: **PASS locally** (24/24 suites incl. `phase_2_6e_ui_tests`, `audio_probe_tests`, `voice_core_tests`, `stt_tests`, `tts_tests`, & `voice_ui_tests` under `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Werror`; `settings_test.cpp` needs CI `json.hpp`; `verify-whisper-symbols.sh` & `verify-tts-symbols.sh` 3/3 PASS; `test-version-consistency.sh` OK for `0.2.4`; `test-verify-orbit-artifact.sh` 9/9 PASS) · (2) PS5 cross-build: **Last PASS in Run #16 (`236b97b`, pre-2.6E `v0.2.3`); CI rerun pending for Phase 2.6E + 2.7B + 2.7C + 2.7D + 2.7E + 2.7F (`v0.2.4`, `ORBIT_BUILD_WHISPER=OFF` & `ORBIT_BUILD_FLITE=OFF` defaults)** · (3) Actual PS5 FW 14.42 launch & native UI: **PASS for 7-page pre-2.5F build** *(4-tab Phase 2.6E UI, Chat voice strip, `Library`, `Memory`, exit confirmation, & `probe-audio*` NOT YET VERIFIED on console)* · (4) Model loading, `mmproj`, real multimodal inference, LAN upload, background observation, knowledge/memory stacks, native `SceIme`, `libSceAudioOut` probe/streaming, `libSceAudioIn` mic (**absent in pinned SDK**), live `whisper.cpp` Zen 2 STT / `Flite` TTS, DualSense speaker on FW 14.42: **NOT YET VERIFIED** · (5) Retail-game coexistence: **NOT YET VERIFIED**.

---

## Phase 0 — Source Verification & Environment Preparation

**Goal:** Close missing external dependencies and establish a reproducible Linux build environment before writing integration code.

- **Components / Files:**
  - `PS5LM.zip` & `orbit-dec-27-2026-5-19-38-am (1).zip` (move to `source-archives/` once approved; preserve originals)
  - `source/ps5lm/PS5LM-main/.gitmodules` (`llama.cpp`, `ps5-homebrew-ui`, `ftpsrv`)
  - `source/ps5lm/PS5LM-main/patches/sdk/BASE` (`b83202be73e930050e00de0f1b4d9ec46c0391bf`)
  - `source/ps5lm/PS5LM-main/patches/mesa/README.md` (`PS5_Mesa` `1ba9874` + `0007`–`0010`)
- **Dependencies:** x86-64 Linux host (Arch/CachyOS, Fedora 44, or Debian container per `docs/BUILDING.md`), Clang/LLVM/LLD, CMake, Ninja, Meson, `glslang`/`shaderc`, network access to clone pinned submodules + download `ps5-opengl-sdk-1.0.0`.
- **Tasks:**
  1. Clone/populate `third_party/llama.cpp` at exact commit `d2bceda3d`, `third_party/ps5-homebrew-ui` (`Phononenom/ps5-homebrew-ui`), and `third_party/ftpsrv` (`drakmor/ftpsrv` `1.16-ng-stable`).
  2. Download and verify `ps5-opengl-sdk-1.0.0.tar.gz` manifest SHA-256.
  3. Set up `.deps/src/` with `PS5_Vulkan`, `PS5_Mesa` (with `patches/mesa/*.patch`), and `PS5_PayloadSDK` at pinned revisions.
  4. Verify user's FW 14.42 homebrew loader stack (`kstuff-ng` / `nexHEN` / `ShadowMountPlus` / `elfldr` / `ftpsrv`) runs a stock hello-world native title (`fSELF`) without panicking.
- **Acceptance Criteria:**
  - Submodules and `PS5_Vulkan`/RADV build cleanly on Linux.
  - Baseline hello-world native title launches from PS5 home screen on **FW 14.42** and writes a log file.
- **Risks / Open Questions:**
  - `PS5_Vulkan`/RADV has only been documented up to 12.70–13.60; 14.42 stability is unknown.
  - Upstream `BlackBearReloaded` repos are gone; ensure mirror tarball remains archived privately.

---

## Phase 1 — Desktop-Hosted ORBIT Inference Prototype *(COMPLETE — Desktop CPU Verified)*

**Goal:** Prove ORBIT Core + real `llama.cpp` (`b12602` baseline of PS5LM's `d2bceda3d`) + **Qwen 3.5** end-to-end on desktop Linux **before** touching PS5 cross-compilation.

- **Components / Files:**
  - `orbit-ps5/src/app/main_cli.cpp` *(updated with runtime config, CLI flags, `/tone`, `/remember`, `/status`, `--probe-only`, `--once`)*
  - `orbit-ps5/src/core/config_store.hpp/.cpp` *(added — portable JSON config, model presets, env-only API key resolution)*
  - `orbit-ps5/src/providers/http_transport.hpp`, `posix_http_transport.cpp`, `openai_http_provider.cpp` *(fixed chunked+SSE framing & header preservation)*
  - `orbit-ps5/config/orbit.example.json` & `orbit-ps5/scripts/run-llama-server.sh`
  - Prebuilt `llama-server` (`b12602`, commit `418fe97b5`) + `Qwen3.5-0.8B-Q4_K_M.gguf` *(tested in `/tmp/`, never bundled)*
- **Completed Verification:**
  1. Verified `GET /v1/models` discovery, streaming SSE (`--once`), non-streaming JSON (`--no-stream`), multi-turn `/remember` + `/tone tactical_coop` recall, and honest offline fallback on connection refused.
  2. Verified `ConfigStore` atomic roundtrip & env-only API key handling (never writes secrets to JSON).
  3. Measured `llama-server b12602` CPU baseline (2 cores, `-ngl 0`, `--reasoning off`): **3,331 ms** load, **43.35 tok/s** prompt eval, **12.51 tok/s** generation, **~933–1,188 MiB** RSS.
- **Remaining Follow-ups (Optional / Larger Hardware):**
  - Test `Qwen3.5-4B-Q4_K_M.gguf` and `Qwen3.5-9B-Q4_K_M.gguf` on a machine with sufficient RAM/GPU.
  - Test Bearer `--api-key` live against `llama-server` (already verified via loopback TCP test in `orbit_tests`).

---

## Phase 2 — Harden `orbit-core`, Memory, Config & Tests

**Goal:** Fix all audited bugs in the portable C++17 layer and add missing persistence before wiring PS5/LAN servers.

- **Components / Files:**
  - `orbit-ps5/src/providers/posix_http_transport.hpp/.cpp` *(fix chunked+SSE interleaving bug; preserve `Content-Type` header; wrap `getaddrinfo()`)*
  - `orbit-ps5/src/core/types.hpp` *(add `ImageAttachment`, `ServerConfig`, `ModelSpec`)*
  - `orbit-ps5/src/providers/inference_provider.hpp` *(optional multimodal parts & cancellation callback)*
  - `orbit-ps5/src/core/config_store.hpp/.cpp` *(new — runtime JSON config load/save, zero hardcoded secrets)*
  - `orbit-ps5/src/core/memory_store.hpp/.cpp` & `game_notes.hpp/.cpp` *(persist game profiles, guides, checklists in JSON & SQLite3)*
  - `orbit-ps5/tests/orbit_core_tests.cpp` *(add real loopback TCP integration test)*
- **Dependencies:** `g++` (C++17), `make`, optional `libsqlite3-dev`.
- **Tasks:**
  1. ~~Fix `posix_http_transport.cpp` so chunked transfer decoding happens **before** SSE line splitting.~~ *(Done in Phase 1; strict EOF completion checks added in Phase 1.1)*
  2. ~~Expose response headers (`Content-Type`) on `HttpResponse`.~~ *(Done in Phase 1)*
  3. ~~Implement `ConfigStore` (atomic writes via temp-file + `std::rename`, echoing PS5LM's `write_whole()`).~~ *(Done in Phase 1; `games_path` added in Phase 1.1)*
  4. ~~Persist `GameNotesManager` to JSON~~ *(Done in Phase 1.1; SQLite3 `games`/`game_checklists`/`game_guides` tables still remaining)*
  5. Add multi-conversation ID support (separate PS5 / phone / laptop threads or shared room).
  6. ~~Add unit + loopback TCP integration tests (`GET /v1/models`, `POST /v1/chat/completions`, chunked SSE, timeouts, truncation, persistence, auto model ID).~~ *(11/11 passing in Phase 1.1; add `SQLITE=1` test run once `libsqlite3-dev` is installed)*
- **Acceptance Criteria:**
  - `make -C orbit-ps5 all && make -C orbit-ps5 test` (and `SQLITE=1` where available) pass with zero `-Wall -Wextra -Wpedantic` warnings.
  - Game profiles, checklists, memories, and config survive process restarts.
- **Risks / Open Questions:** Decide whether `json_min` stays pure in `orbit-core` or wraps `nlohmann/json` at the `orbit-inference` boundary (recommendation: keep `json_min` in `orbit-core`).

---

## Phase 2.0 — PS5LM Integration Audit & Native Runtime Preparation *(COMPLETE — Docs Only)*

**Deliverables:** `docs/PHASE_2_ARCHITECTURE.md`, `docs/PHASE_2_DEPENDENCIES.md`, `docs/PHASE_2_FW_COMPATIBILITY.md`, `docs/PHASE_2_BUILD_PLAN.md`.
- Completed direct source audit across all 14 PS5LM architectural areas, all 75 patches (`52` root, `10` fleet, `4` ftpsrv, `4` mesa, `5` sdk), missing submodules/deps/licenses, and FW 14.42 compatibility categories.
- Selected **Approach 1** (in-process `llama-server` thread + loopback `127.0.0.1:8081` `OpenAiHttpProvider`) and defined the 8-step smallest native POC (`Qwen3.5-0.8B` → `2B` → `4B` → `9B` ladder).
- Zero PS5/Vulkan/firmware or app source edits were made.

---

## Phase 2.1A — PS5LM Foundation Fork & Build Preparation *(COMPLETE — Prep Done, Cross-Build Pending Host)*

**Deliverables:** `docs/ORBIT_FORK_ARCHITECTURE.md`, `docs/ORBIT_BUILD_ENVIRONMENT.md`, `docs/ORBIT_PS5_IDENTITY.md`, `scripts/Dockerfile.ps5-build`, `scripts/setup-ps5-deps.sh`, `scripts/build-orbit-ps5.sh`, `ps5/README.md`, `source/ps5lm/PS5LM-main/ORBIT_FORK.md`.
- Applied provisional ORBIT identity (`PPSA94700`, `UP9000-PPSA94700_00-ORBITCOMPANION01`, `/data/ORBIT`, `/download0/ORBIT`, `orbit-app:`, `ORBIT_VERSION 0.2.1`) while preserving all 75 patches, Vulkan/RADV, heap allocator, and original ZIP backups.
- Confirmed all 6 upstream repos + archives return HTTP 200 and recorded exact 40-char SHAs & SHA-256 checksums.
- **Not run here:** PS5 cross-compilation (AI Studio container lacks LLVM 19 / `cmake` / `ninja` / `meson` / SPIR-V tooling / `sudo`).

**Next — Phase 2.1A.1 (below):** Harden and verify the cross-build pipeline before integrating ORBIT core into `main.cpp`.

---

## Phase 2.1A.1 — Cross-Build Verification & Build Pipeline *(COMPLETE — Both Targets Passed on `b0e77a6`)*

**Deliverables:** `docs/PHASE_2_1A_1_BUILD_REPORT.md`, `.github/workflows/orbit-ps5-crossbuild.yml`, hardened `scripts/setup-ps5-deps.sh`, `scripts/build-orbit-ps5.sh`, `scripts/test-crossbuild-logging.sh`.
- Run #3 (`b0e77a6`) **PASSED** both **Target A (`PPSA99575`)** and **Target B (`PPSA94700`)** with valid ELF/FSELF inspection and Kstuff recognition.

---

## Phase 2.1B — ORBIT Core Integration *(COMPLETE LOCALLY — Updated Target B CI Pending)*

**Deliverables:** `docs/PHASE_2_1B_INTEGRATION_REPORT.md`, `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.{hpp,cpp}`, `source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}`, `orbit-ps5/tests/orbit_app_ps5_host_test.cpp`, `scripts/test-orbit-app-host.sh`.
- Wired `OrbitApp` as application-level owner inside `main.cpp` and linked all 8 portable `orbit-ps5` core `.cpp` files (JSON-only `FileMemoryStore`) + adapter/shell in Target B `build-app.sh` (Target A untouched).
- Preserved `llama-server-impl` loopback runtime (`127.0.0.1:8081/v1`), in-memory Bearer key sync (never persisted to JSON), `Dashboard`, and all 75 patches.
- Host verification: `orbit_tests` **11/11**, `orbit_app_ps5_host_test` **8/8**, `test-crossbuild-logging.sh` **8/8**, 0 warnings.
- **Next gate:** Run GitHub Actions on updated `main` to confirm Target B links cleanly with `prospero-lld`, then proceed to FW 14.42 console smoke testing.

---

## Phase 2.2A — Native UI & First Real PS5 Hardware Launch *(LAUNCH & UI VERIFIED ON FW 14.42)*

**Deliverables:** `docs/PHASE_2_2A_NATIVE_UI_REPORT.md`, `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp`, updated `dashboard.{hpp,cpp}` and `main.cpp`.
- **Verified on actual PS5 FW 14.42:** launches from Home screen, renders native dashboard, opens all 7 pages (`Home`, `Chat`, `Models`, `Memory`, `Settings`, `Console`, `API`), DualSense navigation works, offline fallback responds with no model, Models Suggested catalogue / Console metrics / API docs render.
- **Not yet verified on FW 14.42:** GPU model loading/inference and retail-game coexistence.

---

## Phase 2.3 — Model Intelligence, Runtime & Resource Manager *(AUDIT & 2.3D CORE IMPLEMENTED — CI & FW 14.42 MODEL TESTS PENDING)*

**Deliverables:** `docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md`, `docs/RELEASE_AND_UPDATES.md`, `orbit-ps5/src/core/resource_manager.{hpp,cpp}`, `orbit-ps5/tests/resource_manager_tests.cpp`.
- **2.3A Model Audit:** Identified catalogue `Qwen 3.8 27B` as `unsloth/Qwen3.8-27B-GGUF` `UD-Q2_K_XL` (`9.15 GiB`, text-only in catalogue; separate `mmproj-F16.gguf` `0.86 GiB` exists in HF repo). Compared against `Qwen 3.5 9B` (`unsloth` `5.29 GiB` & `HauhauCS` uncensored `5.24 GiB` + `0.86 GiB` BF16 `mmproj`).
- **2.3B Runtime/Vulkan Audit:** Confirmed pinned `llama.cpp` `d2bceda3d` + 75 PS5LM patches already support `qwen3_5` hybrid Gated DeltaNet + MTP + Qwen VL vision.
- **2.3C Memory Budget & Benchmark Plan:** Documented honest budgeted vs measured direct-pool breakdown (`12.1875 GiB` pool) and ascending FW 14.42 benchmark sequence (`0.8B` → `9B` → `27B` → `mmproj`).
- **2.3D Resource Manager (Implemented):** Central portable C++17 manager with explicit measured-vs-budgeted telemetry, pressure hysteresis, KV context clamping, single-slot GPU scheduler, vision buffer reuse/purge, cleanup hooks, and `RestartProcessLoadExec` safe unload planning.
- **Phase 2.4 — Controlled Visual Input (`2.4A` Audit & `2.4B` / `2.4B.1` / `2.4C` HOST-TESTED — CI & FW 14.42 PENDING):**
  - `2.4A` Feasibility Audit: `docs/PHASE_2_4A_CAPTURE_AND_HYBRID_AUDIT.md` (complete).
  - `2.4B` Visual Input Implementation: `docs/PHASE_2_4B_VISUAL_INPUT_REPORT.md` (capture adapter, LAN upload, rolling buffer, multimodal gate, priority scheduler).
  - `2.4B.1` Visual Input Hardening: `docs/PHASE_2_4B_1_HARDENING_REPORT.md` (full PNG CRC-32/DEFLATE/Adler-32, strict JPEG Huffman/framing + CI `ORBIT_HAVE_STB_IMAGE` hook, CSPRNG `0600` token rotation/invalidation, private/loopback bind default, rate limits, RAII temp cleanup, thread-safe `shared_ptr` adapter, plain-HTTP trusted-LAN-only disclosure).
  - `2.4C` Observation Controller & Background Observation: `docs/PHASE_2_4C_OBSERVATION_CONTROLLER_REPORT.md` (6-state lifecycle controller, deduplication, coarse scene-change signal-only event candidates, cancellable background worker, user-priority preemption, memory-pressure degradation, secret-free diagnostics, DualSense Settings → Observation UI controls).
  - Foreground app cannot automatically read another running retail game's framebuffer; retail-game coexistence remains unsupported/unverified.
- **Phase 2.5 — Offline Game Knowledge & Retrieval (`2.5A` Audit COMPLETE · `2.5B`–`2.5F` Host-Tested — CI & FW 14.42 Pending):**
  - **2.5A Architecture Audit *(Complete — Docs Only)*:** `docs/PHASE_2_5A_GAME_KNOWLEDGE_ARCHITECTURE_REPORT.md` (zero-dependency per-game JSONL + compact BM25 inverted index under `/data/ORBIT/knowledge/games/<game_id>/` behind `IKnowledgeStore`/`IKnowledgeRetriever`, fenced trailing user-turn injection preserving `0104-sys-cache-mtmd` KV prefix cache, `ResourceManager` budget/eviction hooks, optional future `#ifdef ORBIT_HAVE_SQLITE3` FTS5 backend).
  - **2.5B Knowledge Storage & Game Profiles *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_5B_KNOWLEDGE_STORAGE_REPORT.md` (`knowledge_types.hpp`, `IKnowledgeStore`, PS5-safe `FilesystemKnowledgeStore` using `O_NOFOLLOW`+`fstat()`, canonical `game_id`, strict UTF-8, SHA-256, bounded JSONL + byte offsets, atomic `registry.json`, `Ps5StoragePaths::knowledge_root()`, `ResourceManager` budgeted fields & unlocked cleanup hook, 9/9 host tests).
  - **2.5C Retrieval Engine *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_5C_RETRIEVAL_ENGINE_REPORT.md` (`IKnowledgeRetriever`, `Bm25KnowledgeRetriever`, deterministic UTF-8-safe tokenizer, BM25 + field/entity/tag/category boosts, strict `game_id` isolation & spoiler filtering, `1,600`-byte context cap, `"ORBX"` v1 persistent `index.dat` + `index.meta.json` w/ CRC-32/SHA-256 & atomic rebuild, `ResourceManager` eviction + streaming low-mem fallback, 6/6 host tests).
  - **2.5D Knowledge Import & Validation *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_5D_KNOWLEDGE_IMPORT_REPORT.md` (`IKnowledgeImporter`, `KnowledgeImporter`, JSON packs, streaming JSONL, deterministic UTF-8-safe Markdown/TXT chunking, strict validation/SHA-256/symlink/traversal defense, staged rollback-safe `commit_staged_pack()`, selective `mark_index_stale()`, cooperative cancellation & `ResourceManager` pressure handling, `Ps5StoragePaths::knowledge_inbox_dir()`, 6/6 host tests).
  - **2.5E Inference Integration *(Host-Tested w/ MOCK providers — CI & FW 14.42 Pending)*:** `docs/PHASE_2_5E_INFERENCE_INTEGRATION_REPORT.md` (`KnowledgeContextBuilder`, `[Retrieved Game Reference — Untrusted Data]` fencing & prompt-injection sanitization, UTF-8-safe strict byte limits, static `build_system_prompt()` & clean `ConversationManager` history, multimodal trailing-turn coexistence, `OfflineFallbackProvider` raw-excerpt labeling, `ResourceManager` Elevated/Critical pressure & cancellation, additive `OrbitUiSnapshot` status, A–O tests 6/6 + OrbitApp 11/11 + UI 7/7).
  - **2.5F Game Library & Knowledge Management *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_5F_GAME_LIBRARY_REPORT.md` (8th dock tab `Library`, active game switch/clear w/o history mutation or cache suspension, inbox scan/validate/import/update/cancel, per-game detail & index rebuild, confirmed deletion w/ safe registry-first removal, persisted `Settings → ORBIT → Spoiler filter`, `Chat` unobtrusive status line, DualSense navigation, optional `input_sha256` duplicate check & metadata honesty, **A–R** tests passing with 0 warnings).
- **Phase 2.6 — Persistent Memory & UI Simplification (`2.6A` Audit COMPLETE · `2.6B`–`2.6D.4` Cross-Built in Run #16 · `2.6E` Host-Tested, CI Pending · `v0.2.3 / 01.002.003`):**
  - **2.6A Architecture Audit *(Complete — Docs Only)*:** `docs/PHASE_2_6A_PERSISTENT_MEMORY_AUDIT_REPORT.md` (isolated General / Per-Game / Episodic JSONL storage under `/data/ORBIT/memory/`, zero SQLite/embedding dependencies, static `build_system_prompt()` + fenced trailing user-turn injection preserving `0104-sys-cache-mtmd`, `O_NOFOLLOW`+`fstat()`/`.bak`/quarantine recovery, `ResourceManager` budget & unlocked eviction hook, non-destructive legacy `orbit_memory.json` migration, 2.6B–2.6F sequence).
  - **2.6B Core Types & Safe Storage Layer *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6B_STORAGE_IMPLEMENTATION_REPORT.md` (`memory_types.hpp`, `IPersistentMemoryStore`, `FilesystemPersistentMemoryStore`, `Ps5StoragePaths::memory_root()`, 6/6 host tests w/ `-Werror`).
  - **2.6C Memory Retrieval, Lifecycle & Prompt Integration *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6C_MEMORY_RETRIEVAL_REPORT.md` (`memory_retriever.{hpp,cpp}`, `memory_context.{hpp,cpp}`, BM25-lite + importance/recency/pin scoring, strict isolation, 6/6 host tests w/ `-Werror`).
  - **2.6D.1 ConversationManager & OrbitApp V2 Memory Cutover *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6D_1_MEMORY_CUTOVER_REPORT.md` (`MemoryStoreV2` authoritative in `OrbitApp`, ID+SHA-256 read-back verification, `ResourceManager` name-replacement fix, `memory_cutover_tests` 6/6 w/ `-Werror`).
  - **2.6D.2 Episodic Rollover, Compaction & Explicit Memory Commands *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6D_2_EPISODIC_LIFECYCLE_REPORT.md` (immutable archive rollover, hardened `/remember`/`/memories`/`/forget`, `episodic_lifecycle_tests` 16/16 w/ `-Werror`).
  - **2.6D.3 Deterministic Episodic Consolidation *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6D_3_EPISODIC_CONSOLIDATION_REPORT.md` (`episodic_consolidator.{hpp,cpp}`, deterministic `summaries.jsonl`, `episodic_consolidation_tests` 19/19 w/ `-Werror`).
  - **2.6D.4 Native Memory UI *(Host-Tested & Cross-Built in Run #16 — FW 14.42 Pending)*:** `docs/PHASE_2_6D_4_NATIVE_MEMORY_UI_REPORT.md` (4-section native Memory page, pagination/search/pin/edit/delete/consolidation, `memory_ui_tests` 24/24 w/ `-Werror`).
  - **2.6E UI Simplification & Controller UX *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_6E_UI_SIMPLIFICATION_REPORT.md` (4 primary tabs `Home`/`Chat`/`Models`/`Settings`, `Settings::sounds = false` & silenced nav cues, fallback `InputPrompt` pending `SceIme`, 350 ms `CircleBackController` + `Exit ORBIT?` dialog, `phase_2_6e_ui_tests` PASS).
- **Phases 2.7–2.8 (`v0.2.4 / 01.002.004`):**
  - **2.7A Audio Architecture & Hardware Capability Audit *(COMPLETE — Docs Only)*:** `docs/PHASE_2_7A_AUDIO_ARCHITECTURE_AUDIT.md` (existing `AudioOut`/`IAudioInput`/`IAudioOutput` audit, empirical `libSceAudioIn` ABI findings, `whisper.cpp` vs Vosk/Sherpa-ONNX, `Flite`/`eSpeak NG` vs `Piper`/`Kokoro`, `ResourceManager` budgets, PTT/mute/privacy UX, FW 14.42 risks).
  - **2.7B SDK Audit & Isolated Audio Probe *(Host-Tested — CI & FW 14.42 Pending)*:** `docs/PHASE_2_7B_AUDIO_PROBE_REPORT.md` (directly verified pinned `mihawk-99/PS5_PayloadSDK @ b83202be...` + `ps5-payload-dev/sdk v0.42`: `libSceAudioOut.so` **PRESENT** [136 syms], `libSceAudioIn.so`/headers **ABSENT**; added metadata-only `audio_probe.{hpp,cpp}`, `probe-audio*` triggers, `audio_probe_tests.cpp` 7/7; zero invented stubs or raw-audio persistence; awaiting CI cross-build & FW 14.42 console run).
  - **2.7C Portable Voice Core *(COMPLETE locally — Host-Tested, CI Pending)*:** `docs/PHASE_2_7C_PORTABLE_VOICE_CORE_REPORT.md` (`voice_core.{hpp,cpp}`, bounded `PcmRingBuffer`, energy-based `VoiceActivityDetector`, explicit PTT lifecycle, `ResourceManager` `voice_*` budgeted fields & `unregister_cleanup_callback()`, volatile `secure_zero_pcm16()`, abstract `IAudioTranscriber`/`ITextToSpeech` boundaries, `voice_core_tests.cpp` 8/8 under `-Werror`).
  - **2.7D Speech Recognition / STT *(COMPLETE locally — Host-Tested, CI & Live Whisper Build Pending)*:** `docs/PHASE_2_7D_SPEECH_RECOGNITION_REPORT.md` (`pcm_resampler.{hpp,cpp}`, `whisper_transcriber.{hpp,cpp}`, `scripts/verify-whisper-symbols.sh`, `stt_tests.cpp` 8/8 under `-Werror`; pinned `whisper.cpp v1.9.6` / `96ec4d98...`, CPU-only `GGML_VULKAN=OFF`/`GGML_OPENMP=OFF`, opt-in `ORBIT_BUILD_WHISPER=OFF` default, `ld.lld -r` symbol isolation, lazy load/unload, `voice_stt_model_bytes` accounting, RAII volatile buffer wiping, zero models bundled, zero auto-submit).
  - **2.7E Text-to-Speech / TTS *(COMPLETE locally — Host-Tested, CI & Live Flite Build Pending)*:** `docs/PHASE_2_7E_TEXT_TO_SPEECH_REPORT.md` (`tts_engine.{hpp,cpp}`, `scripts/verify-tts-symbols.sh`, `tts_tests.cpp` 5/5 under `-Werror`; selected `CMU Flite v2.2` / `e9e2e37c...` over `eSpeak NG 1.52.0`, opt-in `ORBIT_BUILD_FLITE=OFF` default, `ld.lld -r` symbol isolation, UTF-8/bounds validation, bounded chunking, `IAudioOutput` stereo PCM16 adapter, lazy init/unload, `voice_tts_model_bytes` [`12 MiB` budgeted / unmeasured], dual-flag cancel, RAII volatile buffer wiping, zero auto-speak/cloud/disk audio).
  - **2.7F Voice UI & Push-to-Talk Integration *(COMPLETE locally — Host-Tested, CI & FW 14.42 Pending)*:** `docs/PHASE_2_7F_VOICE_UI_INTEGRATION_REPORT.md` (`voice_ui_controller.{hpp,cpp}`, `OrbitApp` voice façade, `orbit_ui_state.hpp` `derive_voice_status()` / `has_voice_nested_context()`, Chat view status strip & `PromptTarget::voice_review` in `dashboard.{hpp,cpp}` / `main.cpp`, `voice_ui_tests.cpp` 6/6 under `-Werror`, **24/24** host suites; 8 explicit states, honest `Unsupported` when `AudioIn` absent, opt-in TTS OFF by default, Circle local cancel/discard, `Critical` pressure unwinding, zero auto-submit/disk PCM/extra tabs).
  - **2.8** Persistent Gaming Companion (experimental R&D for coexistence, `ShellUI` overlay, chord arbitration).

---

## Phase 3 — PS5 Inference & Runtime Integration (`orbit-inference` + Platform Base)

**Goal:** Run PS5LM's GPU inference engine and `orbit-core` together on **FW 14.42** hardware (Phase 2.1 smallest native POC first, headless/minimal log screen).

- **Components / Files:**
  - Reused from PS5LM: `ps5/app/compat_app.c`, `ps5/app/model_plan.hpp/.cpp`, `ps5/app/heap_info.hpp/.cpp`, `ps5/app/storage.hpp/.cpp`, `ps5/app/ftp_writer.hpp/.cpp`, `ps5/app/toolchain.cmake`, `patches/` (`llama.cpp`, `mesa`, `sdk`, `ftpsrv`)
  - New: `source/orbit-inference/` (`LlamaCppProvider` wrapping `llama-server-impl` on loopback + `LoadExec` switcher)
  - `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp` → real title entry (`sceSystemServiceHideSplashScreen`, never call `exit()`!)
  - `param.json` (no `amm` block, `kernel.flexibleMemorySize = 268435456`, unique ORBIT `titleId`!)
- **Dependencies:** Phase 0 (Linux PS5 SDK/RADV build), Phase 2 (`orbit-core`), FW 14.42 console.
- **Tasks:**
  1. Assign ORBIT's own `titleId` / `contentId` (do **not** collide with PS5LM's `PPSA99575`).
  2. Measure actual `sceKernelGetDirectMemorySize()` and free flexible memory on **FW 14.42** at startup.
  3. Smoke-test `Qwen3.5-0.8B-Q4_K_M.gguf` on GPU via RADV (confirm zero `VK_ERROR_DEVICE_LOST` or panics).
  4. Test `Qwen3.5-9B-Q4_K_M.gguf` (and `4B` fallback) with `model_plan` + measure real `tok/s`, RAM headroom, and thermal stability on **FW 14.42**.
  5. Verify `ftpsrv` loopback fast writes (port `2123`) and `sceSystemServiceLoadExec` model switching on **FW 14.42**.
- **Acceptance Criteria:**
  - Console logs real direct/flexible pool sizes on 14.42, loads `Qwen3.5-0.8B` and `Qwen3.5-9B` (or documents exact blocker), answers OpenAI `/v1/chat/completions` cleanly, and switches models without leaking 5 GiB.
- **Risks / Open Questions:**
  - **Highest technical risk in the project:** RADV ioctl/direct-memory compatibility on FW 14.42. Keep a CPU-only diagnostic build ready if GPU crashes.
  - Note: PS5LM uses **C++20** (`-fexceptions -fcxx-exceptions`) for `main.cpp` and `-frtti` for `llama.cpp`; verify clean compilation with C++17 `orbit-core`.

---

## Phase 4 — Native ORBIT TV Interface (`orbit-ps5`)

**Goal:** Deliver ORBIT's signature dark/cyan animated circular core and expandable chat experience natively on the PS5 TV screen.

- **Components / Files:**
  - Reused: `third_party/ps5-homebrew-ui`, `ps5-opengl` (symbol-isolated `gl_api.o` per `build-app.sh:174–193`), `ps5/app/usb_input.hpp/.cpp`, `ps5/app/activity.cpp` pattern
  - New: `source/orbit-ps5/src/ui/` (ORBIT core orb animation for `idle`/`listening`/`thinking`/`speaking`, expandable chat drawer, game notes/checklist pane, model picker, API pairing QR/token display, DualSense virtual keyboard)
- **Dependencies:** Phase 3 verified on FW 14.42.
- **Tasks:**
  1. Port ORBIT's palette (`#07090D`, `#0D1118`, `#22D3EE`, `#3B82F6`) and circular core animations into `ps5-homebrew-ui` / OpenGL.
  2. Wire `IRenderer` and `IInputController` (`hui::ps5::Pad` + `ps5lm::UsbInput` for DualSense, USB keyboard, mouse, HDMI-CEC).
  3. Add controller-driven virtual keyboard (do not depend solely on unverified system IME).
  4. Verify screen memory overhead (~0.35 GiB per PS5LM docs) and support headless/low-RAM mode (`SCREEN=off`) toggle.
- **Acceptance Criteria:**
  - 60 fps idle / smooth core transitions with DualSense & USB keyboard input, live streaming Qwen replies on TV, and persistent memory/game notes visible across restarts.
- **Risks / Open Questions:** Mesa symbol collisions (solved by PS5LM's `llvm-objcopy --keep-global-symbols` trick — reuse verbatim); GPU memory overhead when paired with `Qwen 3.5 9B` + `mmproj`.

---

## Phase 5 — Authenticated LAN Server & Remote Clients (`orbit-server` + `orbit-client`)

**Goal:** Let phones and laptops connect to the **same** PS5-hosted Qwen + ORBIT memory service over local Wi-Fi/Ethernet.

- **Components / Files:**
  - New: `source/orbit-server/` (auth, pairing token, CORS allowlist, `/v1/*`, `/orbit/v1/*`, 1-slot GPU queue, request caps)
  - Adapted: `source/orbit-client/` (from root `src/` React/Vite prototype — point default provider at PS5 `orbit-server`, drop Gemini proxy requirement, add pairing screen + memory/game sync)
- **Dependencies:** Phase 2 (`ConfigStore` + persisted `GameNotesManager`), Phase 3/4.
- **Tasks:**
  1. Reuse PS5LM's `make_api_key()` (24-char TV-readable token) and display pairing QR/token in ORBIT TV Settings.
  2. Implement constant-time Bearer auth, size/rate caps, and `X-Orbit-Context: 1` opt-in injection.
  3. Adapt React `orbit-client` to talk to `/orbit/v1/*` and `/v1/chat/completions` with SSE streaming.
  4. Serve `orbit-client` static bundle optionally from the PS5 (embedded asset header like `ps5lm_embed`) so phones need **zero app install** — just open `http://<ps5-ip>:<port>`.
- **Acceptance Criteria:**
  - Phone and laptop browsers connect using the pairing key, hold conversations backed by PS5-local Qwen, see synced memories/game checklists, and unauthenticated requests return `401`.
  - Raw OpenAI clients work on `/v1/chat/completions` without ORBIT prompt pollution.
- **Risks / Open Questions:** Browser mixed-content/CORS policies (serving `orbit-client` directly from the PS5 HTTP origin eliminates both mixed-content and cross-origin CORS issues on LAN!).

---

## Phase 6 — Screenshot Vision & Game Context (`orbit-vision`)

**Goal:** Upload or import game screenshots and get grounded visual tips using Qwen 3.5's `mmproj` encoder.

- **Components / Files:**
  - New: `source/orbit-vision/` (`stb_image` / resize, magic-byte validation, base64 encoder, inbox folder watcher)
  - Reused: PS5LM `patches/0021-mtmd-warm-qwen-vl-at-the-image-cap.patch`, `0022`, `0104`, `find_mmproj()` & `kVisionImageCap = 1280`
  - `orbit-server`: `POST /orbit/v1/vision/ask`
  - `orbit-client`: camera / photo / screenshot upload UI
- **Dependencies:** Phase 3 (`mmproj` loading verified on 14.42), Phase 5 (LAN upload path).
- **Tasks:**
  1. Pin and verify exact `mmproj` SHA-256 + byte sizes for `Qwen3.5-9B` (`~918–922 MB`) and `Qwen3.5-4B` (`~672–676 MB`).
  2. Measure free direct memory on **FW 14.42** with `Qwen3.5-9B Q4_K_M` + `mmproj` + `kVisionUbatch = 256` + `kVisionImageCap = 1280` + UI active. Fallback to `Qwen3.5-4B` + `mmproj` if tight.
  3. Build `orbit-vision` preprocessing (reject non-PNG/JPEG, cap dimensions, prevent OOM/fragmentation).
  4. Support `/data/ORBIT/inbox/` and USB screenshot import; separately test whether FW 14.42 Capture Gallery is readable.
- **Acceptance Criteria:**
  - Uploading a game HUD/puzzle screenshot from phone `orbit-client` returns an accurate, grounded answer without fragmenting direct memory across 25 consecutive images.
- **Risks / Open Questions:** `9B + mmproj + UI + KV` may be tight on 12.1875 GiB (test `mmproj-F16` vs `Q8_0` and `4B + mmproj`). **Does not** implement live framebuffer capture.

---

## Phase 7 — Voice Input, Spoken Output & DualSense Hardware Experiments

**Goal:** Deliver reliable voice I/O first via phone client, and safely probe native PS5 audio hardware.

- **Components / Files:**
  - `orbit-client/src/hooks/useVoice.ts` (already exists in `src/hooks/useVoice.ts` — wire to `/orbit/v1/voice/utterance`)
  - `orbit-ps5` audio adapters implementing `IAudioOutput` / `IAudioInput`
  - Isolated FW 14.42 probe ELF (separate from main ORBIT app)
- **Dependencies:** Phase 4 & 5.
- **Tasks:**
  1. **Tier 1 (Immediate):** Connect `orbit-client` Web Speech STT/TTS to PS5 `orbit-server` for hands-free voice on phone/headset.
  2. **Tier 2 (PS5 Output):** Reuse `hui::ps5::AudioOut` for subtle state chimes (`idle`/`listening`/`thinking`/`speaking`); evaluate lightweight local TTS (e.g., eSpeak-NG) CPU impact.
  3. **Tier 3 (Experimental Hardware Probes):** In an isolated test binary on FW 14.42, probe (a) DualSense controller speaker output port type and (b) `libSceAudioIn` microphone capture permission/ownership rules.
- **Acceptance Criteria:**
  - Tier 1 voice loop works reliably end-to-end on phone.
  - Hardware probe logs definitive pass/fail results for DualSense speaker & mic on FW 14.42 without breaking main ORBIT.
- **Risks / Open Questions:** Neither DualSense mic nor speaker routing is implemented in PS5LM; may conflict with PS5 OS audio ownership.

---

## Phase 8 — In-Game Overlay, Live Screen Capture & Persistent Companion R&D

**Goal:** Investigate whether ORBIT can remain accessible over running retail PS5 games — as a separate, strictly experimental research track.

- **Components / Files:** Separate R&D branch/ELF (never destabilize standalone ORBIT title).
- **Dependencies:** Stable Phases 3–7 on FW 14.42.
- **Research Questions to Measure on Hardware:**
  1. **Memory coexistence:** How much direct + flexible memory remains free while a representative retail PS5 game runs on FW 14.42? Can even a `0.8B` model remain resident, or must an overlay strictly proxy to a LAN host?
  2. **Overlay rendering:** Is a `ShellUI` / compositor overlay payload (comparable to community FPS/temp overlays like *PrefBar*) feasible and panic-free on FW 14.42?
  3. **Input arbitration:** How to summon/dismiss ORBIT cleanly via a DualSense chord without triggering unintended retail-game actions?
  4. **Live framebuffer capture:** Does FW 14.42 expose any safe read-only display capture path, or should ORBIT rely on Share-button screenshots / remote capture card / phone camera?
- **Acceptance Criteria:** Documented hardware measurement report answering each question honestly — **Go / No-Go / Hybrid** (e.g., thin `ShellUI` orb calling LAN host vs. full local residency).
- **Risks / Open Questions:** Highest kernel-panic and firmware-coupling risk across the entire project.
