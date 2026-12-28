# ORBIT Phase 2.4C — Observation Controller & Background Observation Report

**Status:** Implemented & Host-Tested locally (**not synced, committed, or pushed to GitHub**)
**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`
**Version (unchanged):** `ORBIT_VERSION = "0.2.2"` · `param.json` `contentVersion = "01.002.002"`
**Identity (unchanged):** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
**Target Hardware:** Jailbroken PS5, firmware `14.42`
**Architecture Mandate:** Single PS5-hosted inference runtime (`llama-server-impl`, `-np 1` slot) — **no second server, no second model, no retail-game framebuffer capture, no GGUF/mmproj downloads, no new TLS implementation**.

---

## 1. Created & Modified Files

**Created:**
- `orbit-ps5/src/core/observation_controller.hpp`
- `orbit-ps5/src/core/observation_controller.cpp`
- `orbit-ps5/tests/observation_controller_tests.cpp`
- `docs/PHASE_2_4C_OBSERVATION_CONTROLLER_REPORT.md`

**Modified:**
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp`
- `orbit-ps5/Makefile`
- `orbit-ps5/CMakeLists.txt`
- `source/ps5lm/PS5LM-main/scripts/build-app.sh`
- `scripts/test-orbit-app-host.sh`
- `orbit-ps5/tests/orbit_ui_host_test.cpp`
- `docs/BUILD_STATUS.md`
- `docs/ROADMAP.md`

**Protected Baselines Verified Intact:**
- Target A (`PPSA99575`) untouched
- All **75 PS5LM `.patch` files** untouched
- **0 `.gguf` files** in repository
- Title ID (`PPSA94700`), Content ID, `ORBIT_VERSION` (`0.2.2`), `contentVersion` (`01.002.002`) unchanged
- Phase 2.4B.1 visual-input and LAN ingestion security hardening preserved intact

---

## 2. Architecture & Lifecycle

- **Central Controller (`ObservationController`):** Wraps ORBIT's existing `ResourceManager`, `InferenceScheduler`, and `VisualContextBuffer` with six explicit states: `Disabled`, `Paused`, `Observing`, `Processing`, `Memory Limited`, and `Unavailable`.
- **Start / Pause / Resume / Stop:**
  - `start()` evaluates memory pressure, visual-source availability, and vision-model readiness honestly (transitioning to `Memory Limited` or `Unavailable` rather than pretending to observe). Arms the condition-variable-backed background worker thread.
  - `pause()` cancels active background work via `scheduler_.cancel_active_background("observation_paused")`, drops pending frame reference, pauses `VisualContextBuffer`, and transitions to `Paused`.
  - `resume()` re-evaluates conditions and resumes without discarding buffered history (unless under `Critical` pressure).
  - `stop()` cancels active background work, wakes and joins the worker thread outside internal locks, calls `VisualContextBuffer::disable()` to free all observation-owned frame bytes immediately, clears the signature/pending slot, and transitions to `Disabled` — **without touching `OrbitApp`'s user chat `ConversationManager`, `turn_mutex_`, or interactive chat path**.
- **Received vs. Processed Separation:** `frames_received` increments whenever a validated frame arrives; `frames_processed` increments **only** after the background analysis callback returns success without cancellation or error.
- **Deduplication & Basic Scene-Change Signals:** Streaming single-pass FNV-1a 64-bit hash rejects exact duplicate frames (`frames_deduplicated++`) without re-analysis or buffer copies. A 16-slice coarse byte-energy signature computes normalized delta in `[0.0, 1.0]`. Deltas meeting `scene_change_threshold` (`0.08f` default) emit metadata-only `EventCandidate` records (`kind = "scene_change_signal"`, `semantic_verified = false`, bounded deque max `64`) stored strictly separately from full image buffers.
- **Native PS5 Dashboard Controls (Zero Redesign):** Added a 9th category **`Observation`** inside the existing Settings page (`kCategoryCount = 9`, `kDiagnostics = 8`), navigable with DualSense D-pad / Cross / Circle:
  - Status (`Disabled` / `Paused` / `Observing` / `Processing` / `Memory Limited` / `Unavailable` + reason)
  - Frames (`Recv X · Proc Y`, help showing `Deduplicated · Scene changes · Events (signal only)`)
  - Timestamps (`R: HH:MM:SS · P: HH:MM:SS` UTC)
  - Sampling interval picker (`500 ms`, `1000 ms`, `2000 ms`, `5000 ms` — experimental 1–2 FPS defaults; displays effective interval + `(reduced)` under Elevated pressure)
  - Start observation, Pause / Resume observation, Stop observation
  - Top status badge (`derive_visual_status()`) updated to reflect all 6 states honestly.
- **Structured Diagnostics:** Bounded ring buffer (`128` entries) forwarded to `OrbitApp` logs for reception, rejection, deduplication, scene changes, scheduling, deferrals, cancellations, user preemptions (tracked per-job via preemption counter delta), pressure degradation, state transitions, and shutdown cleanup. Never logs image contents, Bearer tokens, Authorization headers, or secrets.

---

## 3. Memory & Scheduling Behaviour

- **Zero redundant payload copies:** Frames move into immutable `std::shared_ptr<const std::vector<std::uint8_t>>`; the pending slot holds a lightweight `shared_ptr` reference released immediately on dispatch, `pause()`, `stop()`, or `Critical` pressure.
- **Single-slot exclusivity:** Background worker calls `scheduler_.try_acquire_background("bg_observation", requires_gpu_slot)` and never starts a second inference if the `-np 1` slot is occupied or an interactive user question is waiting.
- **User priority & cooperative preemption:** Interactive chat calls `scheduler_.acquire_interactive()`, signaling cooperative `cancel_flag` immediately on any in-flight background job. Cancelled jobs do not count as `frames_processed`.
- **Pressure degradation:**
  - `Elevated`: doubles effective sampling interval (e.g. `1000 ms → 2000 ms`, `500 ms → 1000 ms`) and trims `VisualContextBuffer` retention (`4 → 2` frames / `8 → 4 MiB`).
  - `Critical`: cancels active background inference, transitions to `Memory Limited`, suspends acceptance, drops pending frame, and purges `VisualContextBuffer` (`0` frames, `0` bytes).
  - Recovery to `Normal` restores defaults without re-enabling a `Disabled` or `Paused` session.
- **No busy loops:** Worker sleeps on `std::condition_variable::wait_for()` bounded by effective sampling interval and `idle_wait_ms` (`250 ms`).

---

## 4. Test Results & Compiler Warnings

All targets compiled cleanly under `-std=c++17 -O2 -Wall -Wextra -Wpedantic` (and `orbit_ui_state.hpp` verified under `-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic`) with **zero compiler warnings**:

| Suite | Result | Key Coverage |
| :--- | :--- | :--- |
| `orbit_tests` | **11 / 11 PASS** | Core JSON, memory store, game notes, config, HTTP/SSE, `/v1/models`, offline fallback |
| `resource_manager_tests` | **7 / 7 PASS** | Pressure hysteresis, KV clamping, exclusivity, vision buffers, unlocked cleanup re-entrancy |
| `visual_input_tests` | **6 / 6 PASS** | Full Phase 2.4B.1 PNG/JPEG hardening, symlinks, CSPRNG `0600` tokens, rotation/invalidation, rate limit, concurrency, cleanup |
| `observation_controller_tests` | **6 / 6 PASS** | State transitions & lifecycle, deduplication/scene changes/eviction, user preemption & cancellation, Elevated/Critical pressure degradation & recovery, mid-processing shutdown & 10× start/stop cycles, secret-free diagnostics |
| `orbit_app_ps5_host_test` | **8 / 8 PASS** | `OrbitApp` init, input, remember, offline fallback, secret-free config, SSE, async worker, shutdown |
| `orbit_ui_host_test` | **6 / 6 PASS** | Runtime & all 6 `ObservationState` badges, timestamp formatting, tone/memory/streaming, normal text chat with observation `Disabled` |
| `test-verify-orbit-artifact.sh` | **9 / 9 PASS** | Artifact structure, modes, SHA-256 & manifest checks |
| `test-version-consistency.sh` | **OK** | `orbit_version=0.2.2`, `contentVersion=01.002.002`, `titleId=PPSA94700` |
| `bash -n` (`build-app.sh`, `test-orbit-app-host.sh`) | **OK** | Script syntax verification |

---

## 5. Implemented vs. Unverified

| Capability | Status |
| :--- | :--- |
| `ObservationController` state machine, worker lifecycle & `OrbitApp` integration | **Host-tested** |
| Exact hash deduplication, coarse scene-change signal & bounded metadata event candidates | **Host-tested** |
| User-priority preemption, cooperative cancellation & Elevated/Critical pressure degradation | **Host-tested** |
| Secret-free structured diagnostics & zero-copy buffer release on stop/shutdown | **Host-tested** |
| Native `Dashboard` Settings → Observation rows & DualSense action dispatch | **Code complete (compile & UI tests on PS5 CI pending)** |
| PS5 cross-build compilation (`build-app.sh`, `dashboard.cpp`, `main.cpp` via `prospero-clang++`) | **NOT YET VERIFIED** (no cross-compiler in container) |
| Live background `mmproj` inference, sampling latency (1–2 FPS) & thermal/memory impact on PS5 FW 14.42 | **NOT YET VERIFIED on hardware** |
| Actual semantic gameplay event understanding | **NOT implemented / NOT claimed** (requires verified multimodal model inference) |
| Direct retail-game framebuffer capture / coexistence | **NOT supported / NOT implemented** |

---

## 6. Issues Requiring Architectural Decisions

1. **Coarse compressed-byte delta vs. decoded perceptual hash:** Because standalone host builds lack a full JPEG pixel decoder, `compute_frame_signature()` computes a streaming 16-slice energy signature over encoded bytes (honestly marked `signal_type = "scene_change_signal"`, `semantic_verified = false`). Once CI verifies whether `ORBIT_HAVE_STB_IMAGE` is available, decide whether to add an optional downsampled luma-grid hash (`16×16` or `32×32`) for stronger visual scene-change sensitivity on JPEGs.
2. **Event candidate persistence & consumption:** Event candidates currently live only in a bounded in-memory ring (`64` entries) and are displayed as counts in Settings → Observation. Decide in Phase 2.4D/2.5 whether candidates should remain ephemeral or optionally be promoted into persistent memory / an interactive event feed once multimodal verification is live on FW 14.42.
3. **Experimental sampling interval & auto-start:** Sampling defaults to `1000 ms` (`1 FPS`, selectable `500–5000 ms`) and observation always starts `Disabled` on launch. Confirm whether observation should remain manual-start-only after FW 14.42 thermal/latency measurements.
4. **LAN upload transport security:** Phase 2.4B.1 plain HTTP remains **trusted private LAN only** (no server-side TLS stack in `orbit_core`). Decide when to introduce TLS (e.g., terminating via an existing supported mbedTLS server configuration) before expanding LAN exposure.
5. **Next release timing:** Confirm when to sync Phase 2.4B.1 + 2.4C to `main` and whether to cut release `0.2.3` / `01.002.003` after CI cross-build validation.
