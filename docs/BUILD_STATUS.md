# ORBIT — Build & Verification Status

This document tracks **exactly** what builds, what has been tested on desktop, what is stubbed, what upstream PS5LM verified on ≤13.60, and what still requires testing on your **PS5 Digital Edition (Firmware 14.42)**.

> **Phase 2.2B Pre-Hardware Deployment Readiness (`docs/PHASE_2_2B_DEPLOYMENT_READINESS.md`).** GitHub Actions **Run #6 (`52134211606`, commit `4d505959d15ccf0311cba0f6422bdc7d9642c08a`) PASSED** both **ORBIT C++17 Desktop Regression Tests** and **PS5 Cross-Build (Target A `PPSA99575` + Target B `PPSA94700`)**. Phase 2.2B preserves the ShadowMountPlus artifact layout, fixes the `bc7enc_rdo` missing-`origin` Git message in `scripts/setup-ps5-deps.sh`, adds automated artifact/ZIP/checksum verification (`scripts/verify-orbit-artifact.sh`), and adds `ps5/DEPLOYMENT_README.md` + `ps5/FIRST_LAUNCH_CHECKLIST.md` for no-model FW 14.42 testing.  
> **Build Boundary:** **Desktop:** `orbit_tests` **11/11** + `orbit_app_ps5_host_test` **8/8** + `orbit_ui_host_test` **5/5** + `test-verify-orbit-artifact.sh` **8/8** passing, 0 warnings (`SQLITE=1` untested). **Target B CI:** Run #6 passed prior to Phase 2.2B CI verification updates; rerun on `main` to confirm zero Git `origin` fatal lines and emit `SHA256SUMS.txt`. **Zero FW 14.42 hardware tests have been run.**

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
| **Unified `OrbitApp` + `Ps5PlatformBridge` (`ps5/app/orbit_app.*`, `orbit_ps5_adapter.*`)** | **Built cleanly** (0 warnings) | **8/8 host checks passed** | **Pending CI rerun** (baseline `b0e77a6` passed before 2.1B) | N/A | **Unverified** | Integrates `orbit-ps5` core into Target B over loopback `127.0.0.1:8081/v1` with in-memory Bearer key sync, `/v1/models` auto-discovery, SSE streaming, offline fallback, honest audio stubs, and `orbit-ask`/`orbit-remember`/`orbit-status` diagnostic files. |
| **Unified `orbit-server` (Authenticated LAN API)** | Not started | Not started | Not started | Not started | **Unverified** | Planned Phase 5. |
| **Unified `orbit-vision` (`stb_image` + `mmproj`)** | Not started | Not started | Not started | PS5LM `mmproj` verified on Gemma/MiniCPM-V/d1 | **Unverified** | Planned Phase 6. |
| **DualSense Audio Out (speaker) / Audio In (mic)** | Not started | Not started | Not started | **Absent in PS5LM** (TV/standard `AudioOut` cues only) | **Unverified** | Planned Phase 7 hardware probe. |
| **In-Game Overlay / Live Framebuffer Capture** | Not started | Not started | Not started | Absent in both repos | **Unverified** | Planned Phase 8 R&D. |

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

- [ ] Minimal native title (`fSELF`, no `amm` block, `flexibleMemorySize: 256 MiB`) launches from Home on FW 14.42 and logs `sceKernelGetDirectMemorySize()` and free flexible memory.
- [ ] `compat_app.c` POSIX shims (`getaddrinfo`, `accept4`, `poll`) pass loopback + LAN socket tests on FW 14.42.
- [ ] Loopback `ps5lm-ftpsrv.elf` (port `2123`) writes a >2.5 GB test file cleanly without the ~1.2 MB/s title write cliff.
- [ ] `libvulkan_radeon.ps5.a` (built with `patches/mesa/0007–0010`) initializes Vulkan 1.4 on FW 14.42 and passes `Qwen3.5-0.8B-Q4_K_M` inference without `VK_ERROR_DEVICE_LOST`.
- [ ] `Qwen3.5-9B-Q4_K_M` (text-only, then + `mmproj`) loads, generates tokens, and logs exact `tok/s` and free direct memory.
- [ ] `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` restarts ORBIT cleanly and restores the full direct-memory pool.
- [ ] `ps5-homebrew-ui` + `ps5-opengl` symbol-isolated `libps5lm_gl.a` renders alongside RADV on FW 14.42 without crashing.
- [ ] DualSense (`libScePad`), USB keyboard (`libSceKeyboard`), and `AudioOut` SFX chimes work on FW 14.42.
- [ ] Isolated probe tests DualSense **speaker** port routing and `libSceAudioIn` **microphone** access safely.
