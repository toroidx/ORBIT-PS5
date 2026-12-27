# ORBIT — Build & Verification Status

This document tracks **exactly** what builds, what has been tested on desktop, what is stubbed, what upstream PS5LM verified on ≤13.60, and what still requires testing on your **PS5 Digital Edition (Firmware 14.42)**.

> **Phase 1 Desktop Verification Complete.** All `orbit-ps5` host builds, 8/8 automated test groups, `ps5_entry_stub.cpp` host link check, and live `llama-server b12602` + `Qwen3.5-0.8B-Q4_K_M.gguf` tests were executed in this container. No PS5 FW 14.42 hardware tests have been run.

---

## 1. Environment Snapshot (Current Audit Container)

| Tool / Dependency | Present? | Notes |
| :--- | :---: | :--- |
| `g++` (GCC 12.2, C++17) / `make` | Yes | Built `orbit_cli`, `orbit_tests`, and `ps5_entry_stub.cpp` cleanly with zero warnings. |
| Node.js `v22.24.0` / npm / Vite 8 / TS | Yes | Used to verify root React prototype prior to native pivot. |
| CPU / RAM / Disk | 2 cores / 4.0 GiB / 283 GB free | Sufficient for `Qwen3.5-0.8B-Q4_K_M` CPU verification (~1.16 GiB peak RSS). |
| `clang` / `lld` / `cmake` / `ninja` / `meson` | **No** | Required for PS5 cross-compilation (`docs/BUILDING.md`). |
| `libsqlite3-dev` / `libcurl` | **No** | `SqliteMemoryStore` is compile-gated (`ORBIT_HAVE_SQLITE3`). |
| `PS5_PAYLOAD_SDK` / `PS5_Vulkan` / `PS5_Mesa` | **No** | Must be provisioned on an x86-64 Linux build machine. |
| `PS5LM` git submodules (`third_party/*`) | **No** | Not bundled inside `PS5LM.zip`. |
| PS5 Digital Edition (FW **14.42**) | **No** | Hardware tests must be executed on user's console. |

---

## 2. Component Status Matrix

| Component / Target | Host Build | Host Tests | PS5 Cross-Build | PS5 ≤13.60 (Upstream) | PS5 **14.42** (ORBIT) | Notes |
| :--- | :---: | :---: | :---: | :---: | :---: | :--- |
| **`orbit-ps5` Core (`json_min`, `personality`, `config_store`, `FileMemoryStore`, `game_notes`, `conversation_manager`)** | **Built cleanly** (0 warnings) | **8/8 groups passed** | Not run | N/A | **Untested** | `-std=c++17 -O2 -Wall -Wextra -Wpedantic`. `ConfigStore` never persists API keys. Game notes are still in-memory only. |
| **`orbit-ps5` `SqliteMemoryStore`** | **Not built** (no `libsqlite3-dev`) | **Untested** | Not run | N/A | **Untested** | Compile-gated by `ORBIT_HAVE_SQLITE3`. Parameterized queries verified in source. |
| **`orbit-ps5` `OpenAiHttpProvider` + `PosixHttpTransport`** | **Built cleanly** (0 warnings) | **Passed (mock + loopback TCP)** | Not run | N/A | **Untested** | Both audited bugs **fixed & tested** (incremental RFC 7230 chunked decode before SSE emission + preserved response headers). |
| **`orbit-ps5` `main_cli` + `llama-server b12602` + `Qwen3.5-0.8B-Q4_K_M.gguf`** | **Built cleanly** (0 warnings) | **Live CPU test passed** | N/A | N/A | **Untested** | Load `3,331 ms`, prompt eval `43.35 tok/s`, gen `12.51 tok/s`, RSS `933–1,188 MiB` (`2` cores, `-ngl 0`, `--reasoning off`). Streaming, non-stream JSON, `/remember`, `/tone`, and offline fallback verified. |
| **`orbit-ps5` `LlamaCppFutureProvider`** | Header stub | Tested returns `ModelUnavailable` | N/A | N/A | **Untested** | Honest stub — no in-process `llama.cpp` linked yet. |
| **`orbit-ps5` `ps5_entry_stub.cpp`** | **Compiled & linked w/ host `g++`** (0 warnings) | N/A | Not run (`prospero-clang++` missing) | N/A | **Untested** | Honest stub with `NullAudioOutput`/`NullAudioInput` and no `libSce*` calls. |
| **`orbit-ps5/CMakeLists.txt`** | **Not executed** (no `cmake`) | N/A | Not run | N/A | N/A | Updated with `config_store.cpp` & `Threads::Threads`; `Makefile` used for host build. |
| **Root React/Vite Prototype (`src/`, `server.ts`)** | `vite build` + `tsc --noEmit` passed* | Manual/dev only | N/A (not for PS5) | N/A | N/A | Reference UI & future seed for `orbit-client` (untouched in Phase 1). |
| **PS5LM `v0.13.0` (`source/ps5lm/PS5LM-main/`)** | **Not built** (missing submodules/deps) | **Not run** | **Not run** | **Verified by upstream** (`docs/CONSOLE.md`, `docs/AUDIT.md`, FW 13.60) | **Unverified** | Upstream tested `Qwen3.5 9B` (55 tok/s), `0.8B` (207 tok/s), `Ornith-1.5-9B`, `Qwen3.8-27B`, `ftpsrv`, `LoadExec`. |
| **Unified `orbit-inference` (ORBIT + PS5LM `llama.cpp`)** | Phase 1 HTTP bridge done | Phase 1 passed | Not started | Not started | **Unverified** | Native PS5 RADV integration planned in Phase 3. |
| **Unified `orbit-server` (Authenticated LAN API)** | Not started | Not started | Not started | Not started | **Unverified** | Planned Phase 5. |
| **Unified `orbit-vision` (`stb_image` + `mmproj`)** | Not started | Not started | Not started | PS5LM `mmproj` verified on Gemma/MiniCPM-V/d1 | **Unverified** | Planned Phase 6. |
| **DualSense Audio Out (speaker) / Audio In (mic)** | Not started | Not started | Not started | **Absent in PS5LM** (TV/standard `AudioOut` cues only) | **Unverified** | Planned Phase 7 hardware probe. |
| **In-Game Overlay / Live Framebuffer Capture** | Not started | Not started | Not started | Absent in both repos | **Unverified** | Planned Phase 8 R&D. |

*\*React prototype was verified prior to the Phase 1 C++ milestone and was not modified in Phase 1.*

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
