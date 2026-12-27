# ORBIT Phase 2.4A — Gameplay Capture Feasibility and Hybrid Architecture Audit

**Status:** Audit & Architecture Only (no production code changes, no version bump, no Phase 2.4B implementation)
**Repository:** `toroidx/ORBIT-PS5`
**Target Console:** Jailbroken PS5 Digital Edition, Firmware **14.42**
**Current Identity & Release:** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01` · Title `ORBIT` · `ORBIT_VERSION` `0.2.2` · `param.json` `contentVersion` `01.002.002`
**Architecture Mandate:** PS5 is the **sole AI host**. Phone and laptop devices connect over the local network as thin clients or optional raw-frame senders — **no client-side inference models**.

---

## Executive Verdict

Direct cross-process capture of another running PS5 retail game's framebuffer from inside ORBIT's process is **not feasible under current constraints** (process-scoped `libSceVideoOut`, isolated GPU virtual address spaces/VRAM, OS suspension/lifecycle behavior, and near-total retail game consumption of the ~12.1875 GiB app direct memory pool).

To support ORBIT's **hybrid interaction model** (explicitly enabled background observation + highest-priority on-demand chat) honestly and safely without risking firmware 14.42 stability or modifying Target A / the 75 PS5LM patches:

1. Build a **replaceable `IGameplayCaptureAdapter` interface** inside `orbit-ps5` so the rest of the pipeline is completely decoupled from how frames arrive.
2. Start Phase 2.4B with **zero-risk, verifiable ingest paths**:
   - `NullCaptureAdapter` (honest default when no capture source is active).
   - `DirectoryWatcherCaptureAdapter` reading user-writable `/data/ORBIT/captures/` (safe end-to-end host & console pipeline POC without touching `/user/av_contents/` or retail game memory).
   - Optional **LAN Frame Ingest** endpoint (existing PS5 HTTP server) allowing an external HDMI capture card / laptop / phone to push raw downscaled JPEG frames **with zero client-side AI inference**.
   - Optional, **read-only, user-enabled probe** of PS5 Create-button screenshots under `/user/av_contents/photo/` on FW 14.42 (must be tested on hardware before claiming support).
3. Reuse existing **`OrbitApp`**, **`ResourceManager`**, and single-slot **`llama-server-impl` (`-np 1`)** — do **not** introduce duplicate inference servers, lifecycle managers, or resource managers.

---

## Deliverable 1 — Gameplay Capture Feasibility Report

Classification tiers:
- **Verified in current source/environment** — directly confirmed by files in this repository.
- **Documented but not tested** — known PS5 community or upstream `llama.cpp` behavior, not yet tested in ORBIT or on FW 14.42.
- **Theoretical or unsupported** — depends on undocumented/kernel hooks or fragile system exploits outside ORBIT's scope.
- **Not feasible under current constraints** — blocked by OS isolation, memory budget, or runtime architecture.

| Capture Method | Requirements | Limitations | Confidence | Classification |
| :--- | :--- | :--- | :--- | :--- |
| **1. Direct `libSceVideoOut` / foreign VRAM framebuffer read** | Foreign-process GPU/memory mapping, bypassing sandbox & ASLR/VA isolation | `libSceVideoOut` is strictly process-scoped; GPU VA spaces and VRAM are isolated per process. Retail AAA games consume nearly all app direct memory, CPU cores, and GPU queues, leaving little/no headroom for concurrent RADV LLM inference. | High | **Not feasible under current constraints** |
| **2. Kernel / `SceScreenShotDaemon` hook or injected game plugin** | Custom FW 14.42 kernel patch or per-game injection into `SceShellUI` / system daemon | High crash/stability/version-skew risk across firmware updates; requires privileged resident code outside ORBIT's app lifecycle. Violates safe Phase 2.4 scope. | Medium-High | **Theoretical or unsupported** |
| **3. PS5 Create-button media folder (`/user/av_contents/photo/` or `/user/av_content/photo/`)** | Jailbreak storage access allowing ORBIT to list/read photo files organized by system/Title ID (e.g., `NPXS40087`, `PPSAxxxxx`/`CUSAxxxxx`) | **Not real-time video** — captures only user-triggered screenshots (or clips in `video/`). Read access from ORBIT's sandbox on FW 14.42 is unverified. Typically used after switching to ORBIT (or polling periodically if allowed). | Medium | **Documented but not tested** |
| **4. External HDMI capture card → LAN frame push to PS5** | External USB/HDMI capture dongle on laptop/SBC pushing downscaled JPEG frames over LAN to ORBIT's HTTP server (PS5 stays sole AI host) | Requires external capture hardware. Zero client-side AI inference; zero retail game hook risk; supports true live frame delivery. Concurrent retail-game + ORBIT LLM execution still faces PS5 memory/lifecycle limits. | High (concept) | **Documented but not tested** |
| **5. Companion LAN upload / `ftpsrv` drop-in** | User/phone sends a screenshot or photo to ORBIT's LAN HTTP endpoint or `/data/ORBIT/captures/` via existing `ftpsrv` | Manual or semi-manual trigger; not automatic background gameplay capture. Lowest risk, works immediately with existing network model. | High | **Documented but not tested** |
| **6. Remote Play stream loopback → LAN frame push to PS5** | External host runs Remote Play decoder and forwards sampled JPEG frames to ORBIT over LAN | Adds network latency, compression artifacts, and an extra active device; shares the exact same LAN ingest adapter as Method 4. | Medium | **Documented but not tested** |
| **7. ORBIT own-window `glReadPixels` (`save_screen`)** | Existing OpenGL 4.6 context (`main.cpp:264–295`) | **Captures ORBIT's own UI window ONLY** — cannot see any retail game. Useful strictly for self-diagnostics and testing the downstream frame/vision pipeline end-to-end. | High | **Verified in current source/environment** |

### Safest Minimal POC
Implement `IGameplayCaptureAdapter` with:
1. `NullCaptureAdapter` (honest unavailable state when no source is configured or accessible).
2. `DirectoryWatcherCaptureAdapter` monitoring `/data/ORBIT/captures/` (safe, persistent, user-writable path outside the replaceable `title/PPSA94700/` directory). This validates downscaling, deduplication, rolling buffer eviction, priority scheduling, and `image_url` multimodal inference on desktop host **and** PS5 hardware before attempting any privileged path.
3. Only after that baseline works, add a **non-destructive, read-only, opt-in probe** for `/user/av_contents/photo/` on FW 14.42 and document the actual result.

---

## Deliverable 2 — Platform API and Source Audit

### 2.1 Existing Display, Graphics, and Capture Code
Inspected under `source/ps5lm/PS5LM-main/ps5/app/`:

- **Display stack (`display.hpp`, `display.cpp`):**
  - Uses `ps5-opengl` EGL (`eglGetDisplay(EGL_DEFAULT_DISPLAY)`, `eglSetDisplayModePS5`, `eglCreateWindowSurface(..., (EGLNativeWindowType) 0, ...)`, OpenGL 4.6 core profile, `eglSwapInterval(1)`).
  - Wraps `__wrap_sceAgcInit` (`display.cpp:30–43`) so `ps5-opengl` UI rendering and Mesa RADV compute share AGC initialization safely.
- **Vulkan compute (`main.cpp:89–106`):**
  - Static Mesa RADV (`PS5_Mesa` + `patches/mesa/0007..0010`) with no Vulkan loader.
  - `ggml-vulkan` computes directly on the GPU for the embedded `llama-server-impl` runtime.
- **System service imports (`main.cpp:108–114`):**
  - Only `sceSystemServiceHideSplashScreen`, `sceSystemServiceLoadExec`, `sceSystemServicePowerTick`, `sceKernelSendNotificationRequest`, and `sceKernelUsleep`.
- **Absent capture APIs:**
  - Zero occurrences of `libSceVideoOut`, `sceScreenShot`, `sceVideoRecording`, `sceShare`, or `sceRemote` anywhere in `ps5/app/`.
- **Existing `save_screen()` (`main.cpp:264–295`, triggered at `main.cpp:1160–1161` and `1865–1867`):**
  - Executes `glBindFramebuffer(GL_FRAMEBUFFER, 0); glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, ...)` and writes a 24-bit BMP to `data_path("screen.bmp")`.
  - **Scope warning:** reads only ORBIT's own OpenGL default framebuffer. It **cannot** observe another application's display output.

### 2.2 Cross-Process Isolation, Lifecycle, and GPU Ownership
- **Display ownership:** `libSceVideoOut` flip queues and display surfaces are owned per process. One user-space title cannot attach to or read back another title's frontbuffer.
- **System screenshot/clip path:** Official PS5 Create-button capture is owned by system-privileged daemons (`SceShellUI` / `SceScreenShotDaemon`), not exposed as a read-stream API to homebrew titles.
- **GPU synchronization & ownership:** Even within ORBIT's own process, `ps5-opengl` and Mesa RADV require explicit AGC initialization wrapping (`__wrap_sceAgcInit`). There is no safe synchronization primitive to read another process's live GPU render target mid-frame without risking GPU hangs or panics.
- **Suspend / interference / FW 14.42 restrictions:** Under standard PS5 OS lifecycle, launching a retail game suspends or severely restricts other user-space apps. Running ORBIT + `llama-server-impl` concurrently alongside an active retail game on firmware 14.42 is **UNVERIFIED**.
- **Direct memory coexistence reality (`docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md:87–99`):**
  - App direct memory budget is ~**12.1875 GiB** total.
  - `Qwen 3.8 27B` leaves ~**0.9–1.3 GiB** free (and `UD-IQ2_S` + `mmproj-F16` documented upstream with `1.47 GiB` free at `-ub 256` per `model_plan.hpp:128–130`) — effectively zero headroom for a retail game.
  - `Qwen 3.5 9B` + `mmproj` leaves ~**3.2–4.2 GiB** budgeted free — substantially safer for ORBIT standalone, yet still unlikely to coexist simultaneously with modern AAA PS5 titles unless memory is reclaimed or a much smaller model is active.

### 2.3 Pinned Runtime & Patch Baseline
- **75 PS5LM patches verified intact** (`source/ps5lm/PS5LM-main/patches`: 75 `.patch` files; 52 root, 10 fleet, 4 ftpsrv, 4 mesa, 5 sdk).
- **Pinned commits (`scripts/setup-ps5-deps.sh:51–80`):**
  - `llama.cpp`: `d2bceda3de6d61429b885f4f012bc983c6dcfd50`
  - `ps5-homebrew-ui`: `bf44d80384d5b8f8f4f213cf98d748887211328d`
  - `ftpsrv`: `dc45a4924789eb67905d5934eed3227b16e3dce8`
  - `PS5_Vulkan`: `f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed`
  - `PS5_PayloadSDK`: `b83202be73e930050e00de0f1b4d9ec46c0391bf`

---

## Deliverable 3 — Recommended Hybrid Capture Architecture

### 3.1 Logical Component Design (10 Components, Zero Duplicate Engines)

All new logic lives cleanly under `orbit-ps5` and wraps existing components — **no duplicate inference server, lifecycle manager, or `ResourceManager`**.

```text
  [External / Safe Sources]
  (Drop folder /data/ORBIT/captures | Opt-in /user/av_contents/photo | LAN JPEG push | Null)
                |
                v
   (1) Gameplay Capture Adapter  <-- Replaceable interface (IGameplayCaptureAdapter)
                |
                v
   (2) Frame Processor           <-- Decode, downscale, JPEG q75 encode (bounded scratch)
                |
                v
   (3) Rolling Frame Buffer      <-- Bounded ring buffer in host RAM (evicts oldest)
                |
                v
   (4) Scene Change Detector     <-- Perceptual hash / MSE diff deduplication
                |
                v
   (5) Visual Context Manager    <-- Curates key frames + timestamps + captions
                |                              ^
                v                              | (state, pause, off, mem pressure)
   (9) Game Session Context      <-- Reuses GameNotesManager + ConversationManager
                |                              |
                v                              |
   (8) Intelligence Orchestrator <-- Extends OrbitApp; enforces system-before-media order
                |                              ^
                v                              |
   (7) Inference Scheduler       <-- Thin priority gate wrapping ResourceManager (1 slot: -np 1)
                |                              ^
                v                              |
   Existing OpenAiHttpProvider -> Existing llama-server-impl (single process, -np 1)
                |
                v
   (6) Observation Controller    <-- Owns Active / Paused / Off / Suspended state machine
                |
                v
   (10) UI Observation Controls  <-- Compact badge in Dashboard::draw_status() + toggles
```

| # | Component | Responsibility | Existing Component Reused |
| :--- | :--- | :--- | :--- |
| 1 | **Gameplay Capture Adapter** | Replaceable source interface returning timestamped raw/encoded frames + source status (`Unavailable`, `Ready`, `Error`). | New interface; integrates with `/data/ORBIT/` storage conventions. |
| 2 | **Frame Processor** | Validates format/dimensions, downscales before ingestion, re-encodes to bounded JPEG buffer, rejects oversized inputs. | Uses `ResourceManager::acquire_vision_buffer()` / `release_vision_buffer()`. |
| 3 | **Rolling Frame Buffer** | Fixed-capacity ring buffer with byte cap; evicts oldest frame deterministically on push or purge. | Managed under `ResourceManager` memory budget & cleanup callbacks. |
| 4 | **Scene Change Detector** | Fast thumbnail hash / mean-squared-error comparison; drops near-identical frames before queuing LLM work. | Pure CPU helper in `orbit-ps5/src/core/`. |
| 5 | **Visual Context Manager** | Keeps compact rolling timeline of notable frames/brief observations (text summaries + optional pinned keyframes). | Stores durable text context in `GameSessionContext`; purges raw frames on disable. |
| 6 | **Observation Controller** | State machine: `Off` / `Paused` / `Active` / `Suspended (no model)` / `Suspended (memory)` / `Unavailable (no source)`. | Subscribes to `ResourceManager::PressureLevel` callbacks & `OrbitApp` lifecycle. |
| 7 | **Inference Scheduler** | Enforces **single-slot (`-np 1`)** priority: `Interactive` > `Diagnostic` > `Background`. Defers or cancels in-flight/queued background jobs when a user asks a question. | **Wraps** existing `ResourceManager::try_acquire_inference()` (does **not** replace it). Note: today `try_acquire_inference()` only rejects busy without preemption/queueing, so the scheduler adds the pending-interactive flag and HTTP cancel hook. |
| 8 | **Intelligence Orchestrator** | Builds prompt ordering: **static system prompt + personality + memory + game notes FIRST, images strictly in the trailing user turn** (preserves patch `0104` text prefix cache). | **Extends `OrbitApp`**, `ConversationManager`, `Personality`, `OpenAiHttpProvider`. |
| 9 | **Game Session Context** | Tracks active game label/Title ID (if known from metadata/user), session notes, and rolling text event log. | **Reuses `GameNotesManager` & `MemoryStore`** under `/data/ORBIT/`. |
| 10 | **UI Observation Controls** | Displays honest live state (`Observe: Active` / `Paused` / `Off` + reason) and Pause/Resume/Disable controls. | **Reuses `Dashboard::draw_status()`** (`y = 72`) & `orbit_ui_state.hpp` palette. |

### 3.2 Scheduling and Memory Behavior (Experimental Initial Targets)

*Note: All numeric thresholds below are **experimental starting points** to validate on desktop host tests first and tune on PS5 FW 14.42 hardware.*

| Parameter | Initial Experimental Target | Rationale |
| :--- | :--- | :--- |
| Polling / ingest interval | `1.0 – 2.0 s` (configurable; slower under `Elevated`) | Limits CPU/GPU churn while catching meaningful screen transitions. |
| Frame downscale target | `640×360` or `512×288` JPEG (`q75`) | Cuts encode latency & visual token count (`~224–288 tokens/frame` est. vs `1280` cap). |
| Rolling frame buffer | Max `4–6` frames, hard cap `4–8 MiB` host RAM | Bounded, predictable footprint independent of session length. |
| Deduplication threshold | Thumbnail MSE / perceptual hash delta > experimental `8–12%` | Suppresses idle menus, pause screens, and static loading frames. |
| Concurrent background vision jobs | **Max `1`** (`llama-server-impl` runs `-np 1`) | Matches single-slot server and `KvPolicy::max_vision_images_in_flight = 1`. |
| User question arrives during background job | Mark `Interactive` pending → cancel HTTP background request (best-effort abort / drain) → dispatch `Interactive` immediately | Guarantees user questions always take priority. |
| `Elevated` memory pressure | Double polling interval, cap rolling buffer to `2` frames, keep only 1 image in prompt | Smooth degradation before hitting critical threshold. |
| `Critical` memory pressure | **Suspend observation immediately**, trigger `purge_idle_vision_buffers()`, clear transient frame buffer, retain permitted text notes | Protects active chat and avoids OOM/panic. |
| **Pause** semantics | Stops capture & background inference; retains permitted rolling context and game notes | Instant resume without losing context. |
| **Off / Disable** semantics | Stops capture & cancels background job; **clears all transient visual buffers immediately** | Zero idle visual memory footprint; ordinary chat stays fully usable. |
| No model loaded (or text-only model) | **Never queue inference.** Transition honestly to `Paused/Unavailable` (`No model` / `Text-only model`). | Prevents wasted decoding or misleading active status. |

### 3.3 Multimodal Model Compatibility

- **Pinned vision patches verified in `source/ps5lm/PS5LM-main/patches/`:**
  - `0021-mtmd-warm-qwen-vl-at-the-image-cap.patch`: Qwen-VL (`Qwen2-VL`, `2.5-VL`, `3-VL`, `Ling3-VL`) warms at a square derived from `ceil(sqrt(custom_image_max_tokens))` (`36×36 = 1,296` tokens for cap `1,280`) to avoid compute-buffer rebuild fragmentation on non-paging PS5 memory.
  - `0022-text-never-carries-the-media-marker.patch`: guards media markers inside plain text.
  - `0104-sys-cache-mtmd.patch`: system prompt cache refuses prefixes containing media (`has_media_before(n)`). **Mandatory prompt ordering:** place system prompt, game notes, and durable memory **before** any image block so text prefixes stay cacheable.
- **Runtime flags & memory reserves (`model_plan.hpp:132–138`, `model_plan.cpp:1076–1102, 1457–1491`):**
  - Causal projectors (`projector_type` starting with `"qwen"`): `kVisionUbatch = 256`, `batch_arg = kVisionImageCap = 1280`, `--mmproj <path>`, `--image-max-tokens 1280`.
  - Non-causal projectors (Gemma, MiniCPM-V, d1): wide `-ub 2048`, no `--image-max-tokens`.
  - `cram` forced to `0` for vision models (`model_plan.cpp:1435,1444`).
  - Single-slot server: `-np 1` (`model_plan.cpp:1462`).
  - Vision reserve in `model_plan.cpp:1101`: `+0.25 GiB` encoder buffer estimate + `+0.50 GiB` headroom. **Drift warning:** inline source comment documents free memory shrinking **~0.5 GiB over 100 photos** on console (`Qwen 3.8 27B`, `-ub 256`). Long-running observation **must** monitor heap/free memory via `ResourceManager` and enforce periodic model/process recovery or automatic suspend on drift.
- **Catalogue models (`suggested.hpp:34–90`):**
  - `Qwen 3.8 27B` (`unsloth/Qwen3.8-27B-GGUF` `UD-Q2_K_XL`): **text-only in current catalogue (`mmproj: {}`)**; `UD-IQ2_S` + `mmproj-F16` documented upstream with only `1.47 GiB` free at `-ub 256`.
  - `Qwen 3.5 9B` (`unsloth/Qwen3.5-9B-GGUF` `Q4_K_M`): **text-only in current catalogue (`mmproj: {}`)**; compatible `mmproj-F16` (~0.86 GiB) noted in Phase 2.3 report — best balanced multimodal candidate once paired.
  - Models **with pinned `mmproj` already in `suggested.hpp`**: `Gemma 4 E4B` (`mmproj-gemma-4-E4B-it-Q8_0.gguf`, 534 MiB), `MiniCPM-V 4.7 1B` (1.03 GiB mmproj), `d1 Omni 600M`, `d1 3B`, `Clef Flash`.
- **Current `orbit-ps5` provider gap (`inference_provider.hpp:11–17`, `openai_http_provider.cpp:207–212`):**
  - `ChatMessage` / `InferenceRequest` are **text-only today** (`content` serialized strictly as a JSON string).
  - Phase 2.4B must extend `ChatMessage` with optional image attachments and serialize OpenAI-compatible multimodal arrays: `[{ "type": "text", "text": "..." }, { "type": "image_url", "image_url": { "url": "data:image/jpeg;base64,..." } }]`.
- **Multi-frame & video input status:**
  - **Multi-frame:** Supported by `/v1/chat/completions` as multiple `image_url` blocks in a single turn. All tokens count against `-c` context (e.g., 3 frames at `1,280` cap = up to `3,840` tokens; downscaled `512×288` frames cut this dramatically).
  - **Video container input:** Upstream `llama.cpp` `libmtmd` includes FFmpeg support (`mtmd-helper-video-ffmpeg.cpp`), **but FFmpeg is NOT referenced or linked in PS5LM's `build-app.sh` / `build-llama.sh`**. **Sampled JPEG/PNG `image_url` frames are the only supported multimodal path on the PS5 runtime today.**

### 3.4 Compact UI Observation Controls Design

Reuses the existing ORBIT top status bar (`Dashboard::draw_status()`, `y = 72`, `dashboard.cpp:1497–1530`) and `orbit_ui_state.hpp` palette — **zero new screens or layout clutter**:

- **Top bar compact badge** (between left wordmark/`rv.title` and right telemetry/`v0.2.2`):
  - `Observe: Active` (`kOrbitCyanHex`) — actively ingesting from a verified source with a vision-capable model loaded.
  - `Observe: Paused` (`kOrbitAmberHex`) — user paused (or auto-deferred during interactive chat).
  - `Observe: Off` (`kOrbitInk3Hex`) — disabled; transient visual buffers cleared.
  - Honest fault/guard states (`kOrbitAmberHex` / `kOrbitRedHex`): `Observe: No source`, `Observe: No model`, `Observe: Text-only`, `Observe: Low mem`.
- **Controls (Settings + Chat quick toggle):**
  - Mode selector: `Off` / `Paused` / `Active`.
  - Source selector: `None` / `Drop folder (/data/ORBIT/captures)` / `LAN stream` / `PS5 photos (experimental, read-only)`.
  - Single-line readout showing last frame age, rolling buffer count/bytes, and active source status (honest, never simulated).

---

## Deliverable 4 — Failure and Fallback Strategy

| Failure Condition | Detection | Safe Behavior / Fallback | User-Visible Status |
| :--- | :--- | :--- | :--- |
| No capture source configured / available | `NullCaptureAdapter` or probe returns `Unavailable` | Do not poll; normal text chat unaffected | `Observe: No source` |
| `/user/av_contents/photo/` unreadable on FW 14.42 | `opendir` / permission failure | Latch read-only probe as unavailable; fall back to `/data/ORBIT/captures/` or manual upload | `Observe: Photos unavailable` |
| No model loaded | `!has_model` in `OrbitApp` / server health | Stop background inference immediately; keep ordinary offline fallback chat | `Observe: No model` |
| Loaded model lacks `mmproj` (text-only) | Model metadata reports no projector | Disable image submission; allow text-only chat and capture-frame staging only if requested | `Observe: Text-only` |
| Elevated memory pressure | `ResourceManager::PressureLevel::Elevated` | Slow polling, shrink rolling buffer to 2 frames, max 1 image per prompt | `Observe: Active (reduced)` |
| Critical memory pressure | `ResourceManager::PressureLevel::Critical` | Suspend observation, cancel background job, purge vision buffers & rolling frame buffer, retain text notes | `Observe: Low mem` |
| Long-run `mmproj` memory drift (~0.5 GiB / 100 photos risk) | Monotonic free-memory drop across vision calls | Suspend observation at safety floor; offer/trigger clean `UnloadStrategy::RestartProcessLoadExec` | `Observe: Memory guard` |
| Background inference timeout / error | HTTP timeout or non-200 from `llama-server-impl` | Drop stale frame, exponential backoff, preserve interactive chat path | `Observe: Backoff` |
| Retail game launch suspends ORBIT | OS suspend / wake gap (`dt >> interval`) | Flush stale pending capture queue on resume; re-check memory pressure before restarting polling | `Observe: Paused (resumed)` |
| LAN frame sender disconnects | Heartbeat / last-frame timeout (`> 10 s`) | Stop waiting for frames; keep last permitted text summary; resume cleanly on reconnect | `Observe: Waiting for source` |

---

## Deliverable 5 — Proposed Phase 2.4B Implementation Plan

Ordered to validate everything on the **desktop host test suite** before introducing any console risk:

1. **Core Capture & Pipeline Primitives (host-only):** Add `IGameplayCaptureAdapter`, `NullCaptureAdapter`, `DirectoryWatcherCaptureAdapter`, `FrameProcessor` (downscale/validate/JPEG bounds), `RollingFrameBuffer`, `SceneChangeDetector`, and unit tests.
2. **Observation Controller & Priority Scheduler (host-only):** Add `ObservationController` state machine (`Off` / `Paused` / `Active` / `Suspended`) and thin `InferenceScheduler` wrapping `ResourceManager::try_acquire_inference()` with `Interactive` preemption/deferral and `Critical`-pressure purge hooks.
3. **Multimodal Provider Extension (host-only):** Extend `ChatMessage` / `InferenceRequest` with optional image attachments and update `OpenAiHttpProvider` to emit OpenAI-compatible `image_url` base64 JSON arrays, enforcing system-before-media prompt ordering (`0104` cache preservation). Add JSON serialization tests.
4. **Native UI Observation Badge & Controls:** Extend `orbit_ui_state.hpp` and `Dashboard::draw_status()` (`dashboard.cpp`) plus Settings/Chat toggles to expose honest `Observe:` state and source selection. Verify clean cross-build via CI.
5. **Opt-In Hardware Probes (PS5 FW 14.42):**
   - Validate `/data/ORBIT/captures/` drop-folder observation with a `mmproj`-equipped model (e.g., `Gemma 4 E4B` or `MiniCPM-V 4.7 1B`, then `Qwen 3.5 9B` + `mmproj` if paired).
   - Measure actual free memory delta across 25–100 frames to quantify `mmproj` drift.
   - Run a single, logged, read-only probe of `/user/av_contents/photo/` on FW 14.42.
6. **Optional LAN Raw-Frame Ingest Endpoint:** Add a lightweight authenticated/LAN-only JPEG upload route on ORBIT's existing HTTP server (no second server, no client-side AI) for external HDMI capture card / companion device testing.

---

## Deliverable 6 — Files Requiring Creation / Modification in Phase 2.4B

**New files (proposed, under `orbit-ps5/src/`):**
- `orbit-ps5/src/core/capture_adapter.hpp` (`IGameplayCaptureAdapter`, `NullCaptureAdapter`, `DirectoryWatcherCaptureAdapter`)
- `orbit-ps5/src/core/frame_processor.{hpp,cpp}` (validation, downscale, bounded buffer handling)
- `orbit-ps5/src/core/rolling_frame_buffer.{hpp,cpp}` (bounded ring buffer + cleanup hook)
- `orbit-ps5/src/core/scene_change_detector.{hpp,cpp}` (thumbnail hash / MSE deduplication)
- `orbit-ps5/src/core/observation_controller.{hpp,cpp}` (state machine + `ResourceManager` pressure wiring)
- `orbit-ps5/src/core/inference_scheduler.{hpp,cpp}` (priority wrapper around `ResourceManager`)
- Host test suites under `orbit-ps5/tests/` (or existing host test script targets)

**Existing files to modify in Phase 2.4B:**
- `orbit-ps5/src/providers/inference_provider.hpp` (optional image attachment vector on `ChatMessage` / `InferenceRequest`)
- `orbit-ps5/src/providers/openai_http_provider.cpp` (OpenAI multimodal `content` array serialization + cancellation support)
- `orbit-ps5/src/core/resource_manager.{hpp,cpp}` (optional cancellation/pending-interactive helper fields if needed — no replacement)
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}` (wire `ObservationController`, `InferenceScheduler`, `GameSessionContext` metadata, and prompt ordering)
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp` (observation state enum & display label helper)
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp` (compact `Observe:` badge in `draw_status()` + controls in Settings/Chat)
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp` (connect `OrbitApp` observation tick/lifecycle hooks without altering existing `save_screen()`)
- `scripts/test-orbit-app-host.sh` (include new capture/scheduler/multimodal serialization tests)

**Explicitly untouched (protected baseline):**
- Target A (`PPSA99575`) and original backup archives
- All **75 PS5LM patch files** under `source/ps5lm/PS5LM-main/patches/`
- Title ID `PPSA94700`, Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
- `ORBIT_VERSION` (`0.2.2`) and `param.json` `contentVersion` (`01.002.002`) during intermediate development
- `/data/ORBIT/` user data separation (new capture drop folder lives inside `/data/ORBIT/captures/`)

---

## Deliverable 7 — Verified vs. Unverified Matrix

| Area | Status | Notes |
| :--- | :--- | :--- |
| Existing `ps5-opengl` + Mesa RADV display/compute stack | **Verified in source** | `display.hpp`, `display.cpp:30–43`, `main.cpp:89–106`. |
| `save_screen()` captures ORBIT's own GL window only | **Verified in source** | `main.cpp:264–295` (`glReadPixels` on default framebuffer 0). |
| Absence of `libSceVideoOut` / `sceScreenShot` / `sceVideoRecording` / `sceShare` / `sceRemote` calls in `ps5/app/` | **Verified in source** | Repository search returned zero references. |
| Single-slot server (`-np 1`), vision caps (`kVisionUbatch=256`, `kVisionImageCap=1280`), patches `0021`/`0022`/`0104` | **Verified in source** | `model_plan.hpp:132–138`, `model_plan.cpp:1076–1102, 1457–1491`, `patches/`. |
| `orbit-ps5` provider is currently text-only | **Verified in source** | `inference_provider.hpp:11–17`, `openai_http_provider.cpp:207–212`. |
| `ResourceManager` single-slot gate, pressure hysteresis, vision buffer accounting, non-deadlocking cleanup | **Verified in source & host tests** | `orbit-ps5/src/core/resource_manager.{hpp,cpp}` (7/7 host tests). |
| FFmpeg video input not linked in PS5LM build | **Verified in source** | Absent from `build-app.sh` / `build-llama.sh`; JPEG/PNG `image_url` frames only. |
| Version & baseline integrity (`0.2.2`, `01.002.002`, 75 patches, 0 `.gguf` files) | **Verified in repo** | Confirmed during this audit. |
| PS5 launch, native UI rendering, DualSense navigation, offline fallback | **Verified on FW 14.42 hardware** | Confirmed in Phase 2.2A milestone. |
| Model loading & inference on FW 14.42 | **Unverified** | Not yet validated on user's console. |
| Multimodal (`mmproj`) inference & long-run memory drift on FW 14.42 | **Unverified** | Upstream notes ~0.5 GiB drop over 100 photos; must be measured on hardware. |
| ORBIT read access to `/user/av_contents/photo/` on FW 14.42 | **Unverified** | Community-documented path; requires opt-in read-only console probe. |
| Retail-game + ORBIT concurrent execution / memory coexistence | **Unverified (unlikely for 9B/27B)** | Direct memory pool (~12.1875 GiB) and OS suspension impose severe limits. |
| External HDMI capture card → LAN raw-frame push latency & throughput | **Unverified** | Proposed architecture path; not yet implemented or benchmarked. |
