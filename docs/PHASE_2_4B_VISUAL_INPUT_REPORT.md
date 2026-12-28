# ORBIT Phase 2.4B — Controlled Visual Input Implementation Report

**Status:** Implemented & Host-Tested — **Hardened in Phase 2.4B.1 (`docs/PHASE_2_4B_1_HARDENING_REPORT.md`)** (awaiting review before GitHub sync or PS5 FW 14.42 hardware validation)
**Repository:** `toroidx/ORBIT-PS5`
**Current Version (intermediate dev):** `ORBIT_VERSION = "0.2.2"` · `param.json` `contentVersion = "01.002.002"` (next release target: `0.2.3` / `01.002.003`)
**Identity (unchanged):** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
**Architecture Mandate:** PS5 remains the **sole AI host**. Phone and laptop senders supply raw validated images over LAN only — **zero client-side inference**. No cross-process retail-game framebuffer capture is implemented or attempted.

> **Note:** Default bind host (`127.0.0.1`), CSPRNG token generation/rotation/invalidation, rate limiting, per-phase upload deadlines, RAII temp-file cleanup, full PNG CRC-32/DEFLATE/Adler-32 verification, strict JPEG Huffman/entropy-framing checks, and optional `ORBIT_HAVE_STB_IMAGE` pixel decoding were subsequently hardened in **Phase 2.4B.1** — see [`docs/PHASE_2_4B_1_HARDENING_REPORT.md`](PHASE_2_4B_1_HARDENING_REPORT.md). Plain HTTP remains **trusted private LAN only**.

---

## 1. Implementation Summary (Stages 2.4B.1 – 2.4B.5)

- **2.4B.1 — Replaceable Capture Adapter & Strict Validation (`visual_input.{hpp,cpp}`):**
  - Added `IVisualInputAdapter`, honest `NullVisualInputAdapter`, and `DirectoryVisualCaptureAdapter` targeting `/data/ORBIT/captures/` (`Ps5StoragePaths::capture_dir`).
  - Added binary header/structure validator (`validate_image_bytes`, `validate_image_file`) supporting **JPEG** (`FF D8` SOI, `SOF0`–`SOF3`/extended frame dimensions, `SOS`, trailing `FF D9` EOI) and **PNG** (8-byte signature, leading `IHDR` length 13, valid bit depth/color/compression/filter/interlace, terminating `IEND` chunk).
  - Enforces size cap (`4 MiB` default), dimension bounds (`1×1` to `3840×2160`, max `8.29 MP`), `lstat()` regular-file check (rejects symlinks/directories), and `is_safe_basename()` (rejects dotfiles, empty names, `/`, `\`, `..`, control chars).
  - Reuses single-allocation ownership via `std::move` into `std::shared_ptr<const std::vector<std::uint8_t>>` with zero redundant payload copies across adapter, buffer, and prompt builder.
- **2.4B.2 — Authenticated LAN Frame Ingestion (`lan_frame_ingest.{hpp,cpp}`):**
  - Added portable POSIX TCP HTTP/1.1 server exposing strictly two authenticated routes: `POST /v1/frames` (upload) and `GET /v1/frames/status` (minimal JSON counters with `"inference_host":"ps5_only"`, zero file paths or listings). All other routes return `404`.
  - Requires `Authorization: Bearer <token>` verified via **constant-time byte comparison**. **Fails closed** if token is empty or shorter than 16 characters. No hardcoded tokens, no wildcard CORS headers, `X-Content-Type-Options: nosniff`, `Cache-Control: no-store`.
  - Enforces `max_header_bytes = 16 KiB`, `max_upload_bytes = 4 MiB`, required non-chunked `Content-Length` (rejects `411`/`413`/`400`), `read_timeout_ms = 5000` (`408`), strict concurrency gate `max_concurrent_uploads = 2` (`503` before buffering), strict MIME-to-magic-header matching (`415`/`422`), and atomic write via server-generated filename only (`lan_<ms>_<seq>.<ext>`) strictly inside canonicalized `capture_dir`.
  - Automatically prunes oldest server-managed `lan_*` files when exceeding `max_stored_files = 16` or `max_stored_bytes = 32 MiB`.
- **2.4B.3 — Bounded Visual Context Buffer (`visual_input.{hpp,cpp}`):**
  - Implemented `VisualContextBuffer` with timestamp/source metadata, `enable()`, `pause()`, `resume()`, `clear()`, and `disable()`.
  - Integrated directly with existing `ResourceManager`: acquires/releases vision buffer accounting handles promptly on eviction, `clear()`, `disable()`, and `Critical` memory pressure, plus a registered `"visual_context_buffer"` cleanup callback inside `OrbitApp::init()`.
  - Defaults: `4` frames / `8 MiB` (`Normal`); automatically trimmed to `2` frames / `4 MiB` (`Elevated`); suspended and fully purged (`0` frames, `0` bytes) under `Critical` pressure.
- **2.4B.4 — Multimodal Inference Integration (`inference_provider.hpp`, `openai_http_provider.{hpp,cpp}`, `orbit_app.{hpp,cpp}`):**
  - Reuses the **existing single `llama-server-impl` slot (`-np 1`)** over loopback HTTP — **no second server, no model/projector downloads**.
  - Added `ImageAttachment` and `set_vision_supported(bool)` (defaults to `false` and resets to `false` whenever the serving endpoint stops so stale projector capability never leaks).
  - Returns explicit `EndpointState::ModelUnavailable` error when images are requested without a compatible loaded vision model/projector (`mmproj`).
  - Enforces exact prompt ordering compatible with `0104-sys-cache-mtmd.patch`: static text-only `system` message first, text-only historical messages next, and `image_url` base64 data URIs **strictly inside the trailing `user` message**.
- **2.4B.5 — Priority Scheduling & Cancellation (`inference_scheduler.{hpp,cpp}`, `http_transport.hpp`, `posix_http_transport.cpp`):**
  - Added thin `InferenceScheduler` **wrapping** (not duplicating) `ResourceManager`.
  - Interactive user requests call `acquire_interactive()`, immediately signaling cooperative cancellation on any active background visual job and waiting briefly for the single `-np 1` slot to unwind.
  - Background visual checks call `try_acquire_background()`, deferring immediately if interactive work is waiting, `unload_pending` is set, slot is busy, or memory pressure is `Critical`.
  - `PosixHttpTransport::execute()` polls cooperative `cancel_flag` in 100 ms slices during send/receive loops and `OpenAiHttpProvider` skips retries when cancelled.
- **Optional Read-Only Photo-Library Probe (`PhotoLibraryProbe`):**
  - Defaults to `opt_in_enabled = false`; never calls `opendir()` until explicitly enabled.
  - Strictly read-only directory open check on `/user/av_contents/photo/` — never enumerates, copies, uploads, or deletes private photos.
- **Minimal Native UI Readout (`orbit_ui_state.hpp`, `dashboard.cpp`):**
  - Added pure `derive_visual_status()` helper and compact `Observe:` badge in `Dashboard::draw_status()` using existing `kCyan` / `kAmber` / `kInk3` palette. Preserves all existing pages and controls.

---

## 2. Modified and Created Files

**Created:**
- `orbit-ps5/src/core/visual_input.hpp`
- `orbit-ps5/src/core/visual_input.cpp`
- `orbit-ps5/src/core/lan_frame_ingest.hpp`
- `orbit-ps5/src/core/lan_frame_ingest.cpp`
- `orbit-ps5/src/core/inference_scheduler.hpp`
- `orbit-ps5/src/core/inference_scheduler.cpp`
- `orbit-ps5/tests/visual_input_tests.cpp`
- `docs/PHASE_2_4B_VISUAL_INPUT_REPORT.md`

**Modified:**
- `orbit-ps5/src/providers/http_transport.hpp`
- `orbit-ps5/src/providers/posix_http_transport.cpp`
- `orbit-ps5/src/providers/inference_provider.hpp`
- `orbit-ps5/src/providers/openai_http_provider.hpp`
- `orbit-ps5/src/providers/openai_http_provider.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp`
- `source/ps5lm/PS5LM-main/scripts/build-app.sh`
- `orbit-ps5/Makefile`
- `orbit-ps5/CMakeLists.txt`
- `scripts/test-orbit-app-host.sh`

**Protected Baseline Confirmed Untouched:**
- Target A (`PPSA99575`) and backup archives untouched
- All **75 PS5LM `.patch` files** intact
- Title ID (`PPSA94700`), Content ID (`UP9000-PPSA94700_00-ORBITCOMPANION01`), `ORBIT_VERSION` (`0.2.2`), and `contentVersion` (`01.002.002`) unchanged
- **0 `.gguf` files** added

---

## 3. Unit Tests & 4. Host Regression Results

All suites compiled cleanly with `-std=c++17 -O2 -Wall -Wextra -Wpedantic` (and `orbit_ui_state.hpp` verified with `-std=c++20 -fsyntax-only`) with zero warnings:

| Suite | Result | Key Coverage |
| :--- | :--- | :--- |
| `orbit_tests` | **11 / 11 PASS** | JSON, memory store, game notes, config, HTTP/SSE, `/v1/models`, offline fallback |
| `resource_manager_tests` | **7 / 7 PASS** | Pressure hysteresis, KV clamping, exclusivity, vision buffers, re-entrancy |
| `visual_input_tests` | **6 / 6 PASS** | JPEG/PNG validation, symlink/traversal rejection, opt-in photo probe, rolling buffer & pressure purge, real loopback HTTP auth/limits/pruning, multimodal prompt ordering & gate, priority preemption |
| `orbit_app_ps5_host_test` | **8 / 8 PASS** | `OrbitApp` init, input, remember, offline fallback, secret-free config, SSE, async worker, shutdown |
| `orbit_ui_host_test` | **5 / 5 PASS** | Honest status derivation, tone presets, forget memory, live streaming |
| `test-version-consistency.sh` | **OK** | `orbit_version=0.2.2`, `contentVersion=01.002.002`, `titleId=PPSA94700` |
| `test-verify-orbit-artifact.sh` | **PASS** | Artifact validation script regression suite |
| `bash -n` on `build-app.sh` & `test-orbit-app-host.sh` | **OK** | Cross-build and host test script syntax |

---

## 5. Memory and Failure-Handling Report

- **No-copy ownership:** Validated bytes move once from disk/socket read into `std::shared_ptr<const std::vector<std::uint8_t>>`, shared read-only with `VisualContextBuffer` and `ImageAttachment`, and freed immediately when evicted/cleared/disabled/finished.
- **Buffer bounds:** Rolling frame buffer strictly capped at `4` frames / `8 MiB` (`Normal`), `2` frames / `4 MiB` (`Elevated`), and `0` frames / `0` bytes (`Critical`).
- **Disk quota:** LAN ingest stores files strictly under `/data/ORBIT/captures/` and prunes oldest `lan_*` files above `16` files or `32 MiB`.
- **Upload abuse controls:** Fail-closed Bearer auth (`>= 16` chars, constant-time compare), `401` on missing/bad token, `404` on unknown routes, `411`/`413`/`400` on missing/oversized/chunked/incomplete bodies, `408` on read timeout, `415`/`422` on spoofed MIME or malformed image headers, `503` above 2 concurrent uploads.
- **Failure isolation:** Normal text chat remains fully operational when visual input is `Disabled`, `Paused`, `Low mem`, missing a source, or running a text-only model.

---

## 6. Multimodal Integration Status (Tested vs. Untested)

| Capability | Status |
| :--- | :--- |
| Binary JPEG/PNG validation, dimension/size limits, symlink & traversal guards | **Host-tested** |
| Rolling `VisualContextBuffer` pause/resume/clear/disable & `ResourceManager` pressure purge | **Host-tested** |
| Authenticated LAN HTTP server (`POST /v1/frames`, `GET /v1/frames/status`) | **Host-tested (loopback)** |
| OpenAI `image_url` base64 JSON serialization & patch `0104` trailing-turn prompt order | **Host-tested (mock transport)** |
| Explicit rejection when no compatible vision model/projector is loaded | **Host-tested** |
| Priority `InferenceScheduler` preemption & cooperative HTTP `cancel_flag` | **Host-tested** |
| PS5 cross-build compilation (`build-app.sh` on GitHub Actions) | **Untested (no cross-compiler in container)** |
| Live `llama-server-impl` multimodal inference (`mmproj`) on PS5 FW 14.42 | **Untested on hardware** |
| Long-run `mmproj` memory drift across 25–100 photos on PS5 | **Untested on hardware** |
| LAN upload from phone/laptop over Wi-Fi/Ethernet to PS5 | **Untested on hardware** |
| Read-only `/user/av_contents/photo/` opt-in probe on PS5 FW 14.42 | **Untested on hardware** |
| Retail-game coexistence | **Unsupported / unverified** (do not claim) |

---

## 7. Proposed PS5 Hardware Test Procedure (FW 14.42)

1. **Cross-build verification (after review & sync):** Run GitHub Actions CI cross-build and verify Target A + Target B (`PPSA94700`, `0.2.2` / `01.002.002`) pass artifact verification.
2. **Baseline launch & text chat regression:** Install updated Target B title directory without modifying `/data/ORBIT/`. Confirm Dashboard displays `Observe: Off` and ordinary offline/local text chat works identically.
3. **Local capture folder test:** Place 2 small valid JPEG/PNG screenshots (`640×360`) and 1 corrupt `.jpg` in `/data/ORBIT/captures/`. Enable visual input and confirm valid frames ingest while corrupt file is rejected.
4. **LAN upload test:** Start LAN ingest with a strong runtime Bearer token (`>= 16` chars). Verify unauthenticated `curl` returns `401`, invalid file returns `415`/`422`, oversized payload returns `413`, and a valid JPEG returns `201` into `/data/ORBIT/captures/` as `lan_*.jpg`.
5. **Text-only vs. `mmproj` test:** Confirm asking a visual question with no model or a text-only model returns an explicit unavailable error. Then load a vision-capable model (`Gemma 4 E4B` / `MiniCPM-V 4.7 1B` or `Qwen 3.5 9B` + `mmproj`) and verify one image query responds accurately while recording direct/flexible memory deltas across 25–50 images.
6. **Priority & memory-pressure check:** Verify pause/clear/disable drop visual memory usage to zero immediately and interactive chat remains responsive.
7. **Optional read-only photo probe:** Only with explicit user opt-in, run `probe_photo_library_read_only()` and log whether `/user/av_contents/photo` is readable on FW 14.42 without reading/copying photos.
