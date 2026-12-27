# ORBIT-PS5 — Comparative Technical Source Audit

This audit is based directly on **both original ZIP archives** retrieved from `toroidx/ORBIT-PS5` and extracted without modification:

| Archive (Repo Root) | Size | Entries | Extracted Read-Only Directory |
| :--- | :---: | :---: | :--- |
| `PS5LM.zip` (`cobanov/PS5LM` `v0.13.0`) | 15,637,270 bytes (15.0 MB) | 391 | `source/ps5lm/PS5LM-main/` |
| `orbit-dec-27-2026-5-19-38-am (1).zip` | 339,470 bytes (332 KB) | 74 | `source/orbit-existing/` |

*Verification note:* `source/orbit-existing/` matches the live workspace files identically (plus `README.md`, which existed only inside the zip export). Neither original ZIP archive was modified, moved, or deleted.

**Evidence Labels Used Throughout:**
- **`VERIFIED IN SOURCE`** — Directly inspected in extracted repository files (exact path cited).
- **`DOCUMENTED BY UPSTREAM`** — Stated in upstream `README.md` / `docs/*.md` / comments inside the archive.
- **`EXTERNALLY REPORTED`** — Reported by public web sources outside the archives (must be verified independently).
- **`ESTIMATED`** — Derived engineering calculation (not benchmarked on target hardware).
- **`UNVERIFIED / REQUIRES HARDWARE TEST`** — Cannot be confirmed without running on the user's PS5 Digital Edition (FW **14.42**).

---

## 1. PS5LM Source Audit (`source/ps5lm/PS5LM-main/`)

### 1.1 Identity, Version & Missing Submodules
- **Version:** `PS5LM_VERSION "0.13.0"` — `VERIFIED IN SOURCE` (`ps5/app/version.hpp`).
- **Missing submodules in ZIP:** Because `PS5LM.zip` is a GitHub archive snapshot, `.gitmodules` lists **3 unpopulated submodules** (`VERIFIED IN SOURCE`, `.gitmodules:1–10`):
  1. `third_party/llama.cpp` → `https://github.com/ggml-org/llama.cpp`
  2. `third_party/ps5-homebrew-ui` → `https://github.com/Phononenom/ps5-homebrew-ui` *(mirror; original `BlackBearReloaded` repo is no longer on GitHub per `docs/BUILDING.md:64–66`)*
  3. `third_party/ftpsrv` → `https://github.com/drakmor/ftpsrv` (`1.16-ng-stable` per `docs/BUILDING.md:112`)
- **Additional external `.deps/src/` repos (not bundled):** `mihawk-99/PS5_Vulkan`, `mihawk-99/PS5_Mesa` (pinned at `1ba9874` per `patches/mesa/README.md:3`), `mihawk-99/PS5_PayloadSDK` (pinned at `b83202be73e930050e00de0f1b4d9ec46c0391bf` per `patches/sdk/BASE`), plus `ps5-opengl-sdk-1.0.0.tar.gz` mirror release (`docs/BUILDING.md:68–75`).

### 1.2 Exact `llama.cpp` Integration, Commit & Patch Stack
- **Pinned `llama.cpp` commit:** **`d2bceda3d`** (39 commits after `b12602`, dated `2026-11-22`) — `DOCUMENTED BY UPSTREAM` (`docs/PORTING.md:3`, `docs/MODELS.md:3`).
- **Total patches in archive:** **75 `.patch` files** (`VERIFIED IN SOURCE`, `find ... -name '*.patch'`):
  - `patches/` — **52** patches (core PS5 CPU defaults, affinity, Vulkan RDNA 2 shaders, `mtmd` Qwen-VL vision warm-up, disk prompt cache, APR streaming, system prompt cache, activity hooks, introspection, LAN host names, etc.).
  - `patches/fleet/` — **10** patches (RPC socket/graph/parking patches for experimental multi-console fleet).
  - `patches/ftpsrv/` — **4** patches (loopback-only `127.0.0.1:2123`, coalesced/async double-buffered `STOR`, `ps5w` persistent binary stream).
  - `patches/mesa/` — **4** patches (`0007` GPU-idle buffer destruction safety, `0008` optional submit thread, `0009` spin/sleep wait tuning, `0010` suppress submit-lock stats log stall).
  - `patches/sdk/` — **5** patches (`0001`–`0004` backported title-heap fixes from `mihawk-99/PS5_PayloadSDK` up to `55a2de04`, `0005` flexible-memory heap fallback keeping 64 MiB reserve).
  - *Doc discrepancy spotted:* `docs/PORTING.md:27` states "There are 60 by now", slightly behind the actual 62 `llama.cpp`+`fleet` patches (75 total) in this snapshot.
- **How `llama-server` is linked:**
  - Native app (`scripts/build-app.sh:104`): builds static `llama-server-impl` target with `-DGGML_VULKAN=ON -DGGML_RPC=ON -DLLAMA_OPENSSL=OFF -DBUILD_SHARED_LIBS=OFF -DGGML_OPENMP=OFF` and AVX2/FMA/F16C/BMI2 enabled (AVX-512 off).
  - `ps5/app/main.cpp:80–81` calls `int llama_server(int argc, char ** argv);` on its own thread (default port `8081`, line `154`) and `void llama_server_terminate();` on shutdown.
  - `patches/0007-ps5lm-activity-hook.patch` inserts 3 weak C hooks (`ps5lm_activity_begin`, `ps5lm_activity_data`, `ps5lm_activity_end`) into `tools/server/server-http.cpp` so the native TV dashboard streams live requests/responses.
  - Legacy payload build (`ps5/CMakeLists.txt:13,51`, `scripts/build-llama.sh`): embeds `llama.cpp` via `add_subdirectory` and links `ps5lm` against `llama-server-impl cpp-httplib SceSystemService SceUserService` with mbedTLS 3.6.7 (no Vulkan, CPU-only).
- **Available API endpoints** (`DOCUMENTED BY UPSTREAM`, `README.md:48–52,172–187`):
  - `GET /v1/models`, `POST /v1/chat/completions`, `POST /v1/responses` (OpenAI-compatible; Codex works)
  - `POST /v1/messages` (Anthropic-compatible; Claude Code works)
  - `POST /v1/systemone` (Ollaya-compatible typed decision models: `choice`, `score`, `noul`)
  - `POST /v1/introspect` (opt-in logits/activations API, off by default in `settings.hpp:24`)
  - Built-in web chat UI (`http://<console>:8081`)

### 1.3 Vulkan, RADV & GPU Acceleration
- **No Vulkan loader:** `ps5/app/main.cpp:88–105` forwards `vkGetInstanceProcAddr` → `vk_icdGetInstanceProcAddr` and routes `vkGetDeviceProcAddr`, `vkGetPhysicalDeviceFeatures2`, `vkCmdCopyBuffer` directly to Mesa's `vk_common_*` functions (`VERIFIED IN SOURCE`).
- **Driver:** Custom PS5 port of Mesa 26.2 **RADV** (`PS5_Vulkan` + `PS5_Mesa`, `libvulkan_radeon.ps5.a`, Vulkan 1.4, ACO shader compiler on console) — `DOCUMENTED BY UPSTREAM` (`docs/RESEARCH.md:32`).
- **Key GPU limits (`docs/RESEARCH.md:32`):** Has Vulkan 1.2+, 16-bit storage, timeline semaphores, subgroup ops, fp16, `maxStorageBufferRange` of 4 GiB; **no cooperative matrix** and **no accelerated integer dot product** (falls back to fp16 shaders). Submissions stalled >10 s end in `VK_ERROR_DEVICE_LOST`.
- **On-device sampling & MTP (`docs/CONSOLE.md:132–196`):** Planner enables `--backend-sampling` (`patches/0018`, `0035`, `0036`) and auto-enables `--spec-type draft-mtp --spec-draft-n-max 2` when verified NextN/MTP tensors exist.
- **Required patch check:** `scripts/build-app.sh:37–40` hard-fails if `libvulkan_radeon.ps5.a` lacks `patches/mesa/0010` (`RADV_PS5_SUBMIT_STATS`), because printing stats with the submit lock held hung generation on blocked `app.log` writes.

### 1.4 Memory Allocation & Model-Loading Constraints (`VERIFIED IN SOURCE` / `DOCUMENTED BY UPSTREAM`)
- **Native Title vs. Payload:**
  - **Payload (`elfldr`):** `sys_budget_set(0)` → **0 direct memory**, `6.25 GiB` malloc ceiling, `6.00 GiB` largest block, only CPUs `9, 11, 13, 14, 15` (`0xea00`), background paging kills speed unless `mlock`ed (freezes at `2.7 GB` locked) — `docs/CONSOLE.md:18–35,58–62`.
  - **Native Title (`fSELF` / `PPSA99575`):** **`12.1875 GiB` direct memory** on PS5, **`13.375 GiB` on PS5 Pro** (was `11.4375 GiB` before removing `amm`/page-table blocks from `param.json` and setting `kernel.flexibleMemorySize = 268435456` / 256 MiB) — `ps5/app/sce_sys/param.json:22–24`, `docs/CONSOLE.md:116–122`.
  - **UI memory cost:** `ps5-homebrew-ui` + `ps5-opengl` consumes **~0.35 GiB** (`11.38 → 11.03 GiB` free; `PS5LM_SCREEN=off` reclaims it) — `docs/CONSOLE.md:230`.
  - **Unloading leak workaround:** Unloading in-place leaves **~5 GiB** held (`11.01 → 5.77 GiB` free). PS5LM writes `/data/PS5LM/model.txt` and calls `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` to restart cleanly (`ps5/app/main.cpp:1178,1539,1713–1714`, `docs/CONSOLE.md:226`).
  - **Title heap patches (`patches/sdk/0001–0005`):** 2 MiB non-coalescing segments, `ps5_heap_trim()` called 0.25 s after each request and every 10 s (`ps5/app/heap_info.cpp`), drawing from flexible memory first (64 MiB reserve).
  - **Title write-speed cliff:** Writes slow from 15–18 MB/s to **~1.2 MB/s after ~2.2 GB** (`#41`). Solved by shipping loopback `ps5lm-ftpsrv.elf` on `127.0.0.1:2123` (`ps5/app/ftp_writer.cpp`, `docs/CONSOLE.md:70–99`).

### 1.5 GGUF, Quantization & Vision (`mmproj`) Support
- **GGUF Metadata Planner (`ps5/app/model_plan.hpp/.cpp`):** Reads GGUF headers (even from first 16 MiB via HTTP range request), calculates hybrid attention/recurrent KV + state budgets (`qwen35`, `qwen35moe`, `qwen3next`, `qwen4exp`, SWA, MLA, `compact_kpool`), picks max context & best KV cache (`f16`, `q8_0`, `q8_0/q4_0`, `q4_0`), and auto-steps `-ub` through `{512, 256, 128, 64}`.
- **Vision / Multimodal IS ALREADY SUPPORTED (`VERIFIED IN SOURCE`):**
  - `find_mmproj()` (`model_plan.cpp:301`) auto-pairs `mmproj*.gguf` files beside models and validates `projection_dim` vs `n_embd`.
  - Passes `--mmproj <path>` (`model_plan.cpp:1487`).
  - `causal_projector()` (`model_plan.hpp:132–138`) detects Qwen causal mergers and uses `kVisionUbatch = 256` and `kVisionImageCap = 1280` (vs. 2048 wide ubatch for non-causal encoders like Gemma).
  - `patches/0021-mtmd-warm-qwen-vl-at-the-image-cap.patch` explicitly warms Qwen-VL at `ceil(sqrt(N))` (`36×36 = 1296` tokens for cap `1280`) to avoid compute-buffer fragmentation holes on the non-paging direct-memory pool!
  - `patches/0022-text-never-carries-the-media-marker.patch` & `patches/0104-sys-cache-mtmd.patch` further harden multimodal requests.

### 1.6 Entry Point, Rendering, Input, Audio & Network Shims
- **Entry point:** `ps5/app/main.cpp` (1,750 lines) compiled as C++20 with `-fexceptions -fcxx-exceptions`, linked with `PS5_Vulkan`'s `app_crt.cpp` (`build-app.sh:142,168`). **Never calls `exit()` or `_Exit()`** (triggers `SIGSYS` inside titles; waits for shell close or `/data/PS5LM/quit`).
- **Rendering:** `ps5-homebrew-ui` over `ps5-opengl` (EGL/OpenGL 4.6) linked inside the same process as RADV. Because the two Mesa builds share **4,399 symbol names** (`docs/BUILDING.md:19`, `docs/CONSOLE.md:230`), `build-app.sh:174–192` runs `ld.lld -r` + `llvm-objcopy --keep-global-symbols` into `libps5lm_gl.a` exporting only GL/EGL API symbols, wraps `sceAgcInit`, and stubs `_ZTH23_mesa_glapi_tls_Context`.
- **Controller & Peripheral Input:** DualSense via `hui::ps5::Pad` (`platform/ps5/pad.hpp`) + **USB keyboard (`libSceKeyboard.sprx`), mouse, and HDMI-CEC media remote (`scePadOpen` remote port)** via `ps5/app/usb_input.hpp/.cpp` (`VERIFIED IN SOURCE`).
- **Audio:** `hui::ps5::AudioOut` plays UI SFX cues (`ps5/app/main.cpp:1321–1326,1483`). **Zero** `libSceAudioIn` / microphone capture code exists, and **zero** DualSense controller-speaker routing code was found (`VERIFIED IN SOURCE`, grep returned no matches).
- **Network / Compatibility Shims (`ps5/app/compat_app.c`, `docs/CONSOLE.md:127–129`):** Fixes null stub imports (`isatty`, `getnameinfo`, `mkstemp`, `readlink`, `link`, `symlink`, `pathconf`, `fork`), broken `getaddrinfo` (supplies numeric resolver), `accept4` with `errno` logging, missing `HOME` env var. Uses `libSceHttp2`/`libSceSsl` for HTTPS downloads in the title (note: `libSceHttp2` fails inside payload processes, where mbedTLS is used instead).

### 1.7 Firmware Claims vs. Evidence
- **Explicitly documented supported range:** **FW 7.00 – 13.60** (5.50 reported in issue `#37`) — `DOCUMENTED BY UPSTREAM` (`README.md:105–106`).
- **Console tested in repo docs:** PS5 Slim (`CFI-2015`) on **FW 13.60** (`docs/CONSOLE.md:7`, `docs/AUDIT.md:316`). Note `docs/RESEARCH.md:32` cautions that `PS5_Vulkan`'s own measurements were mostly on **FW 6.02 – 12.70** (PS5 Pro).
- **FW 14.00 / 14.42 status:** `docs/RESEARCH.md:14` states *"Firmware 14.00 (16 September 2026) closes [Relapse]."* Public web reports (late Dec 2026, `EXTERNALLY REPORTED`) indicate newer 14.xx jailbreak chains (*ElNino*, `kstuff-ng`, `nexHEN`) cover 14.00–14.42 — **but neither PS5LM nor `PS5_Vulkan`/RADV has ANY verified test results on FW 14.42.** (`UNVERIFIED / REQUIRES HARDWARE TEST`).

---

## 2. Existing ORBIT Source Audit (`source/orbit-existing/`)

Total audited source across both prototypes inside `orbit-dec-27-2026-5-19-38-am (1).zip`: **7,239 lines**.

### 2.1 Native C++17 Foundation (`source/orbit-existing/orbit-ps5/`)

| File | Lines | Status | Audit Findings |
| :--- | :---: | :--- | :--- |
| `src/core/types.hpp` | 143 | **Implemented** | Clean enums/structs (`CoreState`, `ChatMessage`, `MemoryEntry`, `GameProfile`, `EndpointState`, `ProviderConfig`). No `ImageAttachment` / `ModelSpec` / `ServerConfig` yet. |
| `src/core/json_min.hpp/.cpp` | 54 / 391 | **Implemented** | Strict bounded JSON parser/serializer (UTF-16 surrogates, finite numbers, safe escaping). Zero deps. |
| `src/core/personality.hpp/.cpp` | 39 / 95 | **Implemented** | 4 tones (`QuietJarvis`, `TacticalCoop`, `LoreArchivist`, `ConciseCoach`), 3 verbosity levels, system prompt builder. |
| `src/core/memory_store.hpp/.cpp` | 83 / 393 | **Implemented (SQLite untested here)** | `IMemoryStore` interface + `FileMemoryStore` (atomic temp-file `std::rename`) + compile-gated `SqliteMemoryStore` (`ORBIT_HAVE_SQLITE3`, parameterized `sqlite3_prepare_v2`/`sqlite3_bind_*` queries for `memories` and `messages`). |
| `src/core/game_notes.hpp/.cpp` | 49 / 348 *(Phase 1.1)* | **Hardened in Phase 1.1** | Added atomic JSON persistence (`open`/`load_from_file`/`save`/`save_to_file`), `find_game`, `get_notes`, `set_notes`, `append_note`, `clear_notes`, missing-file/malformed-JSON/schema safety, and auto-save when bound. SQLite game tables not yet added (`FileMemoryStore` / `SqliteMemoryStore` stay unchanged). |
| `src/core/conversation_manager.hpp/.cpp` | 81 / 202 | **Implemented** | Sliding window (`20` msgs / `12,000` chars), `/remember <fact>` shortcut, memory CRUD, explicit non-silent fallback to offline provider. Single `conversation_id` per instance. |
| `src/providers/inference_provider.hpp` | 43 | **Implemented** | Clean `IInferenceProvider` (`probe()`, `complete()` w/ `on_delta`). No image attachments or cancellation token yet. |
| `src/providers/http_transport.hpp` & `posix_http_transport.cpp` | 46 / 499 *(Phase 1.1)* | **Hardened in Phase 1.1** | Incremental RFC 7230 `ChunkedDecoder` + `LineEmitter` + preserved `HttpResponse::headers`. **Phase 1.1** enforces strict EOF completion: chunked responses must reach `State::Done`, `Content-Length` responses must receive all declared bytes, close-delimited responses remain allowed, and `LineEmitter::flush()` runs only after completion checks pass. **Portability note:** still calls `getaddrinfo()`, which requires `compat_app.c` on PS5 titles. |
| `src/providers/openai_http_provider.hpp/.cpp` | 49 / 385 *(Phase 1.1)* | **Hardened in Phase 1.1** | `GET /models`, `POST /chat/completions`, Bearer auth, retry/backoff, `Content-Type`-aware SSE vs JSON detection, empty-SSE error handling. **Phase 1.1** stores `discovered_model_` from `/v1/models`, uses it consistently in streaming and non-streaming requests/responses, reads SSE chunk `model` metadata when unprobed, preserves explicit `config_.model`, and clears stale discovered IDs on failed/empty/malformed probes or endpoint changes. |
| `src/providers/offline_fallback_provider.hpp` | *(small)* | **Implemented** | Deterministic offline memory + active game recall. |
| `src/providers/llamacpp_future_provider.hpp` | 40 | **Stub** | Honestly returns `EndpointState::ModelUnavailable`. |
| `src/platform/platform_interfaces.hpp` | 94 | **Stub / Interface** | Abstract `IRenderer`, `IInputController`, `IAudioOutput`, `IAudioInput`, dark/cyan palette constants. |
| `src/platform/ps5/ps5_entry_stub.cpp` | 88 | **Stub** | Honest `main()` with `NullAudioOutput`/`NullAudioInput`; zero invented `libSce*` calls. Verified compiling/linking cleanly with host `g++` against updated Phase 1.1 objects. Must be replaced with title entry (never `exit()`). |
| `src/app/main_cli.cpp` | 253 *(Phase 1.1)* | **Updated in Phase 1.1** | Loads `ConfigStore` JSON (`memory_path` + `games_path`), binds `GameNotesManager::open(cfg.games_path, ...)` (seeding sample game only when store loads empty), supports CLI flags/`--probe-only`/`--once`/`/tone`/`/remember`/`/status`, and reads `ORBIT_API_KEY` from env only. |
| `tests/orbit_core_tests.cpp` | 1,146 *(Phase 1.1)* | **Expanded in Phase 1.1** | **11 test groups** covering JSON, memory/game prompt, probe/auth, SSE/retry/fallback/stub, POSIX headers/refused/timeout, chunked/SSE framing, `ConfigStore`, all 4 tone presets, HTTP EOF completion edge cases (7 scenarios), `GameNotesManager` atomic JSON persistence, and automatic model identification. |

### 2.2 React/Vite Web Reference (`source/orbit-existing/src/` + `server.ts`)
- **UI Components (3,755+ lines):** `App.tsx` (1,003), `SettingsView.tsx` (847), `GamesView.tsx` (546), `FloatingChatDock.tsx` (467), `DevicesView.tsx` (226), `OrbitCore.tsx` (186), `MessageText.tsx` (102), `ConnectionIndicator.tsx` (75).
- **Services & Hooks:** `src/services/ai/*` (offline, OpenAI-compatible, Gemini proxy), `src/services/storage.ts` (180), `src/hooks/useVoice.ts` (242, Web Speech STT/TTS with voice deduplication), `src/utils/promptBuilder.ts` (57), `src/data/defaults.ts` (389).
- **Express Backend (`server.ts`, 184 lines):** Dev/prod static host + optional `/api/chat` Gemini Interactions API proxy (`gemini-helium`). **Not usable on PS5**; useful only as a temporary dev harness until `orbit-server` exists.

---

## 3. Comparative Integration Evaluation: Approach A vs. Approach B

| Criterion | Approach A: Standalone Native ORBIT Reusing PS5LM Components | Approach B: Direct Fork/Modification of PS5LM App Layer |
| :--- | :--- | :--- |
| **Product Identity** | Clean **ORBIT** repository, branding, `titleId`, UI, and modules from day one. | Inherits PS5LM's dashboard UX, naming (`ps5lm::`), and settings schema; harder to make feel like ORBIT. |
| **Complexity** | Medium — requires wiring PS5LM's build pieces (`compat_app.c`, `libps5lm_gl.a`, `llama-server-impl`, `patches/`) cleanly into ORBIT's build. | Low initially — faster first boot because `build-app.sh` already packages `PPSA99575`. |
| **Maintainability** | **High** — `orbit-core` stays pure C++17 & host-testable; upstream PS5LM patches/driver updates stay isolated in `third_party/` + `patches/`. | **Low over time** — ORBIT features get tangled inside PS5LM's 1,750-line `main.cpp` and dashboard code; painful rebases. |
| **Performance** | Identical — same `llama.cpp` + `ggml-vulkan` + RADV + `LoadExec` + `ftpsrv` runtime. | Identical. |
| **Compatibility / Risk** | Low if we copy PS5LM's exact tested link flags (`--keep-global-symbols`, `--wrap=sceAgcInit`, `libps5lm_heap.a`, `compat_app.c`). | Slightly lower initial bring-up risk on ≤13.60. |
| **Competing Servers?** | **None** — single `llama-server-impl` on loopback behind `orbit-server`. | **None** — single `llama-server-impl`, though harder to layer ORBIT auth/memory cleanly. |

**Recommendation: Approach A (Standalone Unified ORBIT Application Reusing PS5LM's Inference & Runtime Layers)** — using PS5LM's `scripts/build-app.sh` link recipe, `compat_app.c`, `model_plan`, `heap_info`, `storage`, `ftp_writer`, `usb_input`, `patches/`, and `llama-server-impl` verbatim as reusable infrastructure. Do **not** rewrite `llama.cpp`, RADV, or `compat_app.c`.

---

## 4. Qwen Model Feasibility Analysis

> Direct-memory budget assumed below: **12.1875 GiB** (PS5 non-Pro native title with `param.json` configured per PS5LM `v0.13.0`, **minus ~0.35 GiB** when UI screen is active → **~11.8 GiB**, less system/heap overhead → plan safely for **~10.5–11.0 GiB** usable). **All FW 14.42 numbers are `UNVERIFIED / REQUIRES HARDWARE TEST`.**

| Model (Official HF Repo) | Quant & File | Approx. Size | Vision `mmproj` Available? | Context / KV Notes | PS5LM Source Support | Speed (PS5 Slim) | Role in ORBIT |
| :--- | :--- | :---: | :--- | :--- | :--- | :--- | :--- |
| **`Qwen/Qwen3.5-9B`** (`unsloth/Qwen3.5-9B-GGUF`) | `Q4_K_M` (`Qwen3.5-9B-Q4_K_M.gguf`) | **5.29 GiB** (`5,680,522,464 B`, `suggested.hpp:63`) | **Yes** (`mmproj-BF16.gguf` ~922 MB / `mmproj-F16.gguf` ~918 MB on HF; **not pinned** in `suggested.hpp:64`) | Hybrid `qwen35` (1/4 full-attn layers). Fits **64K `q8_0` KV** text-only (~5 GiB free reported on sibling `Ornith-1.5-9B`, `CONSOLE.md:168`). With `mmproj` (~0.9 GiB) + UI (~0.35 GiB), cap `ctx` at **8K–32K** `q8_0`/`q4_0` (`ESTIMATED`). | **YES** (`VERIFIED IN SOURCE`: `suggested.hpp:61–64`, `model_plan.cpp:267,995`, `patches/0021`) | **55 tok/s** text-only (`DOCUMENTED BY UPSTREAM`, `README.md:67`, `suggested.hpp:61`) | **Primary target** |
| **`Qwen/Qwen3.5-4B`** (`unsloth/Qwen3.5-4B-GGUF`) | `Q4_K_M` | **~2.4–2.7 GiB** (`EXTERNALLY REPORTED`) | **Yes** (`mmproj-F16.gguf` ~672 MB / `mmproj-BF16.gguf` ~676 MB) | Huge headroom (~7–8 GiB left) for 32K–64K context + vision tensors + SQLite + UI (`ESTIMATED`). | **Likely YES** (`qwen35` arch supported; **not listed** in `suggested.hpp`) | `UNVERIFIED` (faster than 9B) | **Best balanced / vision-headroom fallback** |
| **`Qwen/Qwen3.5-2B`** (`unsloth/Qwen3.5-2B-GGUF`) | `Q4_K_M` | **~1.2–1.4 GiB** (`ESTIMATED`) | **Yes** (`~0.4 GiB` `ESTIMATED`) | Fits easily even in constrained memory modes; note CPU payload `mlock` ran 8.5–9.2 tok/s (`CONSOLE.md:62`). | **YES** (`qwen35` arch; tested in payload per `CONSOLE.md:60–62`) | 8.5–9.2 tok/s CPU payload (`CONSOLE.md:62`); GPU `UNVERIFIED` | **Low-memory / CPU fallback** |
| **`Qwen/Qwen3.5-0.8B`** (`unsloth/Qwen3.5-0.8B-GGUF`) | `Q4_K_M` (`Qwen3.5-0.8B-Q4_K_M.gguf`) | **508 MiB** (`532,517,120 B`, `suggested.hpp:76`) | **Yes** (separate `mmproj`, ~0.3 GiB `ESTIMATED`) | Trivial footprint; ideal bring-up & smoke test. | **YES** (`VERIFIED IN SOURCE`: `suggested.hpp:74–77`) | **207 tok/s** GPU (`README.md:66`); 13.1–14.2 tok/s CPU (`CONSOLE.md:45,53`) | **FW 14.42 smoke test** |
| **`Qwen3.8-27B`** (`unsloth/Qwen3.8-27B-GGUF`) | `UD-Q2_K_XL` | **9.15 GiB** (`9,828,981,664 B`, `suggested.hpp:39`) | Text-only in `suggested.hpp:40` | 64K `q4_0` KV leaves ~1.0–1.26 GiB free (`CONSOLE.md:163–166`). Very tight for UI + vision + ORBIT server. | **YES** (`VERIFIED IN SOURCE`) | **~20 tok/s** (`README.md:68`, `CONSOLE.md:163`) | Optional "heavy text-only" preset |
| **`Gemma 4 E4B`** (`ggml-org/gemma-4-E4B-it-GGUF`) | `Q4_0` + `mmproj Q8_0` | **4.28 GiB + 534 MiB** (`suggested.hpp:67–68`) | **Yes** (pinned in `suggested.hpp:68`) | Non-causal encoder uses wide `-ub 2048` (`model_plan.hpp:121–122`). | **YES** (`VERIFIED IN SOURCE`) | Not measured in `suggested.hpp` (`tps: 0`) | Verified vision reference baseline |

### Retail-Game Coexistence Note (Do Not Dismiss Without Testing)
Because retail PS5 games run alongside OS services inside the 16 GB unified memory pool, **how much free memory remains while a specific retail game runs on FW 14.42 is `UNVERIFIED / REQUIRES HARDWARE TEST`**. A 5.29 GiB `Qwen3.5-9B` model will very likely exceed whatever remains beside a demanding AAA title, whereas a smaller model (`0.8B`–`2B`) or hybrid LAN-hosted inference during gameplay warrants actual hardware measurement in Phase 8 rather than assumption.
