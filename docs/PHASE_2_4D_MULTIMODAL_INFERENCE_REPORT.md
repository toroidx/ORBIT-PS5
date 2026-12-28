# ORBIT — Phase 2.4D: Multimodal Inference Integration Report

> **Scope:** Local-only implementation & host verification (not committed, pushed, or synced to GitHub).  
> **Application Identity (Unchanged):** `ORBIT_VERSION 0.2.2` · `contentVersion 01.002.002` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
> **Target Hardware:** Jailbroken PS5 Digital Edition · Firmware **14.42** (`UNVERIFIED / REQUIRES HARDWARE TEST` for all model loading, `mmproj`, and multimodal inference)  
> **CI Workflow:** `.github/workflows/orbit-ps5-crossbuild.yml` set to **manual-only** (`workflow_dispatch:`).  
> **Mock Testing Disclosure:** All host multimodal tests use an in-process mock `IHttpTransport` or loopback mock HTTP server. **Passing host tests does NOT constitute real multimodal model inference or PS5 GPU verification.**

---

## 1. Pinned Runtime & Patch Audit

- **Pinned `llama.cpp` revision:** `d2bceda3de6d61429b885f4f012bc983c6dcfd50` (unchanged).
- **PS5LM patches preserved:** `75` `.patch` files intact under `source/ps5lm/PS5LM-main/patches/`.
- **GGUF / projector binaries in repo:** `0` `.gguf` files (zero models or projectors downloaded).
- **Original ZIP backups:** `PS5LM.zip` and `orbit-dec-27-2026-5-19-38-am (1).zip` untouched.
- **Target A (`PPSA99575`):** Preserved untouched; only Target B (`PPSA94700`) compiles ORBIT's portable C++17 core + `multimodal_adapter.cpp`.

### Key Multimodal Patches Verified in Source

| Patch | Role | Impact on ORBIT Architecture |
| :--- | :--- | :--- |
| `0021-mtmd-warm-qwen-vl-at-the-image-cap.patch` | Warms Qwen-VL (`Qwen2-VL`, `2.5-VL`, `3-VL`, `Ling3-VL`, `qwen35`/`qwen3vl_merger`) at `ceil(sqrt(cap))` square (`36x36 = 1296` for `--image-max-tokens 1280`) | Prevents compute-buffer growth holes in unpaged PS5 direct memory. |
| `0022-text-never-carries-the-media-marker.patch` | Strips literal media marker from text fields in `tools/server/server-common.cpp` | Prevents tokenization desynchronization when text references media markers. |
| `0104-sys-cache-mtmd.patch` | `server_sys_cache` refuses to cache any prefix containing media (`has_media_before(n)`) | **Requires** keeping the static system prompt and conversation history strictly text-only, attaching `image_url` data URLs **only** on the trailing user turn. |

---

## 2. Architecture & Integration Details

Phase 2.4D connects ORBIT's Phase 2.4B/2.4B.1 visual input pipeline and Phase 2.4C `ObservationController` to ORBIT's **single existing** `OpenAiHttpProvider` and **single `-np 1` `llama-server-impl` slot** (`127.0.0.1:8081/v1`). No second server, second model instance, or retail-game framebuffer capture was added.

### New Component: `MultimodalInferenceAdapter`
- Files: `orbit-ps5/src/providers/multimodal_adapter.hpp`, `orbit-ps5/src/providers/multimodal_adapter.cpp`
- **Honest Capability Model (`MultimodalCapability`):**
  - Tracks `server_serving`, `vision_model_loaded`, `projector_loaded`, `architecture_supported`, `image_input_supported`, `causal_projector`, `model_id`, `model_architecture`, `projector_id` (sanitized basename only — never full private path), `projector_type`, `projector_bytes`, `image_max_tokens`, and `reason`.
  - `is_vision_ready()` requires **all five** flags true simultaneously.
  - `update_capability()` automatically refreshes stale `"ready"` reasons via `derive_reason()` whenever vision capability drops (e.g., server stops or `mmproj` is stripped by the text-only fallback restart).
- **KV-Cache-Preserving Prompt Ordering:**
  1. Static text-only system prompt
  2. Text-only conversation history (`ConversationManager` is never mutated and never stores raw image bytes or base64 payloads)
  3. Trailing user turn containing metadata-only visual context (timestamps, frame ages in `ms`/`s`, `current/latest` vs `older` vs `stale` labels, optional chronological comparison instruction, or explicit empty/stale/fallback warnings prohibiting false real-time awareness) + validated `image_url` data URLs (`image/jpeg` or `image/png` only).
- **User-Request Priority & Cancellation:**
  - `infer_interactive()` acquires the interactive `-np 1` slot via `InferenceScheduler::acquire_interactive(..., true, wait_ms)`, preempting any active background observation job through its cooperative `cancel_flag`.
  - `infer_background()` assumes the caller (`ObservationController` or `OrbitApp::run_background_visual_check_sync`) holds the background slot, never uses text-only fallback, refuses under `Elevated` or `Critical` pressure, and checks `cancel_flag` before and during execution.
- **RAII Temporary Buffer Cleanup:**
  - `TempBufferGuard` and `ScheduledTicketGuard` release `ImageAttachment` vectors, `ResourceManager` vision scratch buffer handles, and `InferenceScheduler` tickets on every exit path (success, failure, rejection, cancellation) **before** sampling post-inference memory state.
- **Honest Usage Token Reporting:**
  - Extended `InferenceResponse` and `OpenAiHttpProvider` (`parse_sse_delta`, `extract_usage_tokens`) to parse `"usage": {"prompt_tokens", "completion_tokens"}` from JSON and SSE chunks. When the server omits usage, `usage_reported` remains `false` (never fabricated).
  - Added provider guard rejecting multimodal requests when zero valid `image/jpeg` or `image/png` attachments survive.

### Runtime Wiring (`OrbitApp` & `main.cpp`)
- **`source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}`:**
  - Removed pre-existing duplicate `ObservationController` declarations (`orbit_app.hpp:221-229`) and duplicate callback registration block (`orbit_app.cpp:290-341`).
  - Owned `std::unique_ptr<orbit::MultimodalInferenceAdapter> multimodal_` constructed in `OrbitApp::init()`, with a thread-safe `pre_request_sync_callback` copying `config_.provider` + in-memory `runtime_api_key_` (never persisted to disk, never holding `OrbitApp::mutex_` during HTTP I/O).
  - Wired `ObservationController::set_analyze_callback()` to `multimodal_->infer_background()` (metadata-only summary truncated to 120 chars; zero image bytes logged).
  - Propagated `MultimodalCapability` transitions on `sync_runtime_endpoint()` start/stop and added `set_multimodal_capability()`, `multimodal_capability()`, `ask_with_visual_context_full()`, `multimodal_diagnostics()`, `multimodal_aggregate_diagnostics()`, and `multimodal_adapter()`.
  - Kept `set_model_vision_capable(bool)` and `ask_with_visual_context_sync()` backwards-compatible (with strict `allow_text_only_fallback = false` for `ask_with_visual_context_sync()`).
  - Added multimodal fields (`projector_loaded`, `projector_id`, `vision_status_reason`, `multimodal_requests`, `multimodal_fallbacks`, `multimodal_cancelled`) to `OrbitUiSnapshot` and appended `multimodal_->diagnostics_report()` to `orbit_runtime_status.txt`.
- **`source/ps5lm/PS5LM-main/ps5/app/main.cpp`:**
  - Added `LoadedRuntimeMeta` (protected by `g_loaded_meta_mutex`) populated from `ModelInfo` + `Plan` inside `Models::args_for()` and from `app-args.txt` (`read_model_info()` + `stat()` for `--mmproj`).
  - Clears projector metadata whenever the `text-only` fallback restart strips `--mmproj` or when `--mmproj` is absent from `args`.
  - On `serving` transitions, derives `MultimodalCapability` honestly from live `g_server_args` (`--mmproj`, `--image-max-tokens`) and `ModelInfo`, populates `ModelBudget` (with budgeted image/temp/background overheads explicitly separated from measured telemetry), and calls `orbit_app.set_multimodal_capability()` + `set_model_budget()` / `clear_model_budget()`.

---

## 3. Model & Projector Compatibility Matrix

Sizes and properties below come strictly from `source/ps5lm/PS5LM-main/ps5/app/suggested.hpp`, `model_plan.hpp`, and `docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md` (budgeted figures — **not** measured on PS5 FW 14.42).

| Model | Arch / Quant | Weights Size | Vision Projector (`mmproj`) | Projector Type | Image Input API | PS5 Cross-Build Status | FW 14.42 Hardware Status |
| :--- | :--- | :---: | :--- | :--- | :--- | :---: | :---: |
| **Qwen 3.8 27B UD-Q2_K_XL** (`unsloth/Qwen3.8-27B-GGUF`) | `qwen35` · `UD-Q2_K_XL` | `9.15 GiB` | Separate `mmproj-F16.gguf` (`0.86 GiB`, **not** in Suggested catalogue) | Causal (`qwen3vl_merger`, `-ub 256`, cap `1280`) | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** (very tight w/ `mmproj` on `12.19 GiB` pool) |
| **Qwen 3.8 27B UD-IQ2_S** (`unsloth/Qwen3.8-27B-GGUF`) | `qwen35` · `UD-IQ2_S` | `7.80 GiB` | Separate `mmproj-F16.gguf` (`0.86 GiB`) | Causal (`qwen3vl_merger`, `-ub 256`, cap `1280`) | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** (upstream PS5LM tested 1.47 GiB free at `-ub 256`) |
| **Qwen 3.5 9B Q4_K_M** (`unsloth/Qwen3.5-9B-GGUF`) | `qwen35` · `Q4_K_M` | `5.29 GiB` | Separate `mmproj-F16.gguf` (`0.86 GiB`, **not** in Suggested catalogue) | Causal (`qwen3vl_merger`, `-ub 256`, cap `1280`) | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** (recommended balanced multimodal candidate) |
| **Qwen3.5-9B HauhauCS** (uncensored) | `qwen35` · `Q4_K_M` | `5.24 GiB` | Separate BF16 `mmproj` (`0.86 GiB`) | Causal (`qwen3vl_merger`, `-ub 256`, cap `1280`) | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** (not in Suggested catalogue) |
| **Gemma 4 E4B Q4_0** | `gemma4` · `Q4_0` | In Suggested catalogue | `mmproj-gemma-4-E4B-it-Q8_0.gguf` (`0.52 GiB`) | **Non-causal** (`-ub 2048` wide batch) | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** |
| **MiniCPM-V 4.7 1B Q4_K_M** | `minicpmv` · `Q4_K_M` | In Suggested catalogue | `mmproj-MiniCPM-V-4_7-1B-f16.gguf` (`1.03 GiB`) | Non-causal / vision encoder | `/v1/chat/completions` (`image_url` data URL) | Code wired; CI rerun pending | **UNVERIFIED** (upstream 205 tok/s) |
| **Qwen 3.5 0.8B Q4_K_M** | `qwen35` · `Q4_K_M` | Text-only baseline | None paired by default | N/A without `mmproj` | Text-only until paired `mmproj` present | Code wired; CI rerun pending | **UNVERIFIED** |
| **Decision models** (`d1 Omni 600M`, `d1 3B`, `Clef Flash`) | Decision variants | In Suggested catalogue | N/A for chat | Decision head | `/v1/systemone` (**not** `/v1/chat/completions`) | Excluded from multimodal chat | **UNVERIFIED** |

---

## 4. Memory & Performance Implications

All figures below are explicitly categorized as **Budgeted** (configured/planned caps) vs. **Measured** vs. **Unmeasured**:

| Category | Value | Classification | Notes |
| :--- | :--- | :---: | :--- |
| PS5 direct memory pool | `~12.1875 GiB` | Upstream reference (PS5LM ≤13.60) | **Unmeasured** on ORBIT FW 14.42; must log `sceKernelGetDirectMemorySize()` on console. |
| Model weights & `mmproj` | From `ModelInfo::file_bytes` / `stat()` | Budgeted (exact file sizes when present) | e.g., `Qwen3.5-9B Q4_K_M` `5.29 GiB` + `mmproj-F16` `0.86 GiB`. |
| Planner reserve | `0.75 GiB + state_gib + (mmproj ? 0.25 : 0) + (wide \|\| causal_vision ? 0.50 : 0) + ub_extra` | Budgeted (`model_plan.cpp`) | Vision models keep `-cram 0` (no Tier-1 RAM cache) and `-np 1` single slot. |
| Native UI overhead | `350 MiB` | **Budgeted** (`main.cpp`) | Estimate from PS5LM docs; not yet measured on FW 14.42. |
| Rolling visual context buffer cap | `8 MiB` | **Budgeted** (`VisualContextConfig`) | Enforced by `VisualContextBuffer` and purged on `Elevated`/`Critical` pressure. |
| Temp multimodal inference staging | `16 MiB` (when `--mmproj` active) | **Budgeted** (`main.cpp`) | RAII-released immediately after `provider_.complete()`. |
| Background observation allowance | `8 MiB` (when `--mmproj` active) | **Budgeted** (`main.cpp`) | Deferred immediately under `Elevated`/`Critical` pressure. |
| Image encode / decode / TTFT / tok/s | — | **Unmeasured** | Requires real GGUF + `mmproj` on PS5 FW 14.42. |

`ResourceManager::ModelBudget` now tracks `image_buffer_bytes`, `temp_inference_bytes`, and `background_observation_bytes` separately from measured `MemorySnapshot` fields and labels them `(budgeted)` in `diagnostics_report()`.

---

## 5. Verification Status (4-Tier Matrix)

| Tier | Status | Details |
| :--- | :---: | :--- |
| **1. Implemented & Host-Tested** | **PASS (0 warnings)** | `orbit_tests` (11/11), `resource_manager_tests` (7/7), `visual_input_tests` (6/6), `observation_controller_tests` (6/6), **`multimodal_adapter_tests` (10/10, MOCK transport)**, `orbit_app_ps5_host_test` (9/9, incl. Phase 2.4D capability & zero-leak check), `orbit_ui_host_test` (6/6), `test-version-consistency.sh` (OK), `test-verify-orbit-artifact.sh` (9/9), `bash -n build-app.sh` (OK). Compiled with `-std=c++17 -O2 -Wall -Wextra -Wpedantic`. |
| **2. Cross-Build Verified** | **PENDING** | CI workflow is manual-only (`workflow_dispatch:`). `main.cpp` and `build-app.sh` changes have **not** yet been compiled with `prospero-clang++`/`prospero-lld` (toolchain absent in this container). |
| **3. Runtime Tested on PS5 FW 14.42** | **PRIOR LAUNCH ONLY** | Phase 2.2A UI launch passed previously (Run #6). **Phase 2.4D code has NOT been deployed or run on PS5.** |
| **4. Still Unverified** | **OPEN** | Live `llama-server` GGUF loading on FW 14.42, `mmproj` loading/compatibility, real multimodal image inference, token/sec & VRAM measurements, direct-memory fragmentation over repeated frames, LAN upload E2E on console, retail-game coexistence. |

**Note on local script check:** `scripts/test-crossbuild-logging.sh` passed 7/8 checks and flagged `missing +x bit: source/ps5lm/PS5LM-main/scripts/apply-patches.sh` due to local container checkout file modes (`Dec 28 08:16`, `.git` absent in container). No unrelated files were modified.

---

## 6. Remaining Blockers for Actual PS5 Multimodal Inference

1. **PS5 cross-build verification:** Trigger manual GitHub Actions workflow (`workflow_dispatch`) to confirm `main.cpp`, `orbit_app.cpp`, and `multimodal_adapter.cpp` compile and link cleanly with `prospero-clang++`/`prospero-lld` into Target B (`PPSA94700`).
2. **Console GPU & memory baseline on FW 14.42:** Record real `sceKernelGetDirectMemorySize()`, free flexible memory, and `Qwen3.5-0.8B` text-only inference stability (`VK_ERROR_DEVICE_LOST` check).
3. **Real model + `mmproj` provisioning:** Copy a compatible vision model and matching `mmproj` (recommended first test: `Qwen3.5-9B-Q4_K_M.gguf` + `mmproj-F16.gguf`, or `MiniCPM-V 4.7 1B` for minimal VRAM) to `/data/ORBIT/models/` on the console.
4. **Live multimodal smoke test & fragmentation check:** Confirm `orbit_runtime_status.txt` reports `projector_available: yes`, send 20+ sequential screenshots via authenticated LAN ingest, and verify free direct memory remains stable with `0` leaked vision buffers.
5. **Non-causal projector pressure testing:** Verify `Gemma 4 E4B` (`-ub 2048`) and `Qwen 3.8 27B UD-IQ2_S + mmproj` headroom on real hardware before recommending them in the UI.

## 7. Recommended Next Step

Run a **manual `workflow_dispatch` PS5 cross-build** on the updated code (once you choose to sync/commit locally), deploy `PPSA94700` to FW 14.42, measure the text-only `Qwen3.5-0.8B` → `9B` baseline, and then pair `mmproj-F16.gguf` for the first real multimodal inference verification.
