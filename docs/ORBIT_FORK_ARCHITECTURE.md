# ORBIT — Fork Architecture (`PS5LM` → Unified `ORBIT-PS5`)

> **Phase:** 2.1A — Foundation Fork & Build Preparation  
> **Direction:** PS5LM is now ORBIT's working technical foundation — **not** a separate application. Original backup archives (`PS5LM.zip` and `orbit-dec-27-2026-5-19-38-am (1).zip`) remain untouched.

---

## 1. Repository Role Map

| Path | Role | Mutable? |
| :--- | :--- | :---: |
| `PS5LM.zip` (`15,637,270` bytes) | Pristine original PS5LM backup archive | **NO** |
| `orbit-dec-27-2026-5-19-38-am (1).zip` (`339,470` bytes) | Pristine original ORBIT web prototype archive | **NO** |
| `source/orbit-existing/` | Extracted web prototype reference (seed for future Phase 5 LAN client) | Reference |
| `source/ps5lm/PS5LM-main/` | **Active PS5 working foundation** (forked in-place from PS5LM `0.13.0`; **not a Git checkout**) | **YES** |
| `orbit-ps5/` | Portable C++17 ORBIT core, providers, CLI, and unit/loopback tests | **YES** |
| `ps5/` | Target native subsystem directory (`README.md` mapping Phase 2.1B→7 migration) | Progressive |
| `scripts/` | Reproducible PS5 build environment (`Dockerfile.ps5-build`, `setup-ps5-deps.sh`, `build-orbit-ps5.sh`) | **YES** |
| `docs/` | Architecture, identity, build environment, FW 14.42 compatibility, roadmap, status | **YES** |

> **Why we did not move all 40+ files into `ps5/` yet:** `source/ps5lm/PS5LM-main/scripts/build-app.sh`, `toolchain.cmake`, and patch scripts resolve relative paths inside `source/ps5lm/PS5LM-main/` and cannot be cross-compile-verified inside this container (LLVM 19 / SDK absent). Identity and safe branding changes were applied directly in `source/ps5lm/PS5LM-main/ps5/app/`, keeping **one** working foundation and zero speculative broken moves.

---

## 2. How PS5LM Runtime & ORBIT Core Become One Application

```
┌──────────────────────────────────────────────────────────────────────┐
│              ONE Native PS5 Title (ORBIT · PPSA94700)                │
│                                                                      │
│  ┌──────────────────────┐        ┌────────────────────────────────┐  │
│  │  ORBIT Native UI     │◄──────►│  ORBIT Core (orbit-ps5/src/)   │  │
│  │  (Phase 4: Orb+Chat) │        │  • ConversationManager         │  │
│  │  POC: Splash/Log/Dot │        │  • Personality / GameNotes     │  │
│  │  ps5-homebrew-ui +   │        │  • FileMemoryStore / Config    │  │
│  │  libps5lm_gl.a       │        │  • OpenAiHttpProvider (C++17)  │  │
│  └──────────┬───────────┘        │  • PosixHttpTransport          │  │
│             │                    └───────────────┬────────────────┘  │
│             │ DualSense/USB/CEC                  │ 127.0.0.1:8081    │
│             ▼                                    ▼ HTTP/SSE          │
│  ┌──────────────────────┐        ┌────────────────────────────────┐  │
│  │  Input & Audio       │        │  PS5LM Inference Runtime       │  │
│  │  Pad + UsbInput      │        │  (single in-process thread,    │  │
│  │  AudioOut (chimes)   │        │   16 MiB stack, model_plan,    │  │
│  └──────────────────────┘        │   llama-server-impl + 52       │  │
│                                  │   PS5 llama.cpp patches)       │  │
│                                  └───────────────┬────────────────┘  │
│                                                  │                   │
│  ┌───────────────────────────────────────────────▼────────────────┐  │
│  │  Shared Title Platform Layer (Retained from PS5LM)             │  │
│  │  • ggml-vulkan + patched RADV (patches/mesa/0007–0010)         │  │
│  │  • libps5lm_heap.a (patches/sdk/0001–0005, ps5_heap_trim)      │  │
│  │  • compat_app.c (POSIX shims) + cpp_runtime.cpp (bad_alloc)    │  │
│  │  • log_sink (non-blocking ring) + storage (/data ↔ /download0) │  │
│  │  • LoadExec("exit") & LoadExec("/app0/eboot.bin") lifecycle    │  │
│  └────────────────────────────────────────────────────────────────┘  │
└──────────────────────────────────────────────────────────────────────┘
```

---

## 3. Component Disposition (Retain / Adapt / Replace / Remove)

| Layer / File (in `source/ps5lm/PS5LM-main/ps5/app/`) | Action | Target Mapping |
| :--- | :---: | :--- |
| `compat_app.c`, `cpp_runtime.cpp`, `launch_app.c`, `sce_sys/param.json` | **RETAIN** | `ps5/runtime/` (ORBIT title identity applied in Phase 2.1A) |
| `heap_info.*`, `log_sink.*`, `log.hpp`, `storage.*`, `patches/sdk/*` | **RETAIN** | `ps5/runtime/` (paths & log prefix updated to ORBIT) |
| `model_plan.*`, `patches/*.patch`, `patches/mesa/*`, `toolchain.cmake` | **RETAIN** | `ps5/inference/` (single inference engine — no second server) |
| `activity.cpp`, `stats.*`, `settings.*` (`make_api_key`, `write_whole`) | **ADAPT** | Wire request state hooks to `orbit::CoreState` (`Thinking`/`Speaking`) & Phase 5 pairing |
| `display.*`, `usb_input.*`, `libps5lm_gl.a` build step | **ADAPT** | `ps5/graphics/` & `ps5/input/` behind `IRenderer` / `IInputController` |
| `main.cpp` | **ADAPT → REPLACE** | Rebranded in 2.1A; Phase 2.1B mounts ORBIT core loop & entry point here |
| `dashboard.cpp` (134 KB) | **REPLACE** | Rebranded text in 2.1A as temporary fallback; replaced by ORBIT orb + chat drawer in Phase 4 |
| `market.cpp`, `fetch.cpp`, `ftp_writer.*`, `ps5-exporter` | **DEFER / OPTIONAL** | Not required for offline-first ORBIT MVP |
| `fleet_worker.*`, `rpc_*`, `patches/fleet/*` | **REMOVE / EXCLUDE** | Out of scope for single-console ORBIT companion (`kFleetWorker` path updated, excluded in POC) |

---

## 4. Key Runtime Contracts Mapped to ORBIT

1. **Inference Engine (`OpenAiHttpProvider` ↔ `llama-server-impl`):**
   - **Single inference runtime** bound to `127.0.0.1:8081` on a dedicated 16 MiB-stack pthread.
   - `orbit-ps5` connects via Phase 1.1 hardened `OpenAiHttpProvider` + `PosixHttpTransport` (no duplicate server).
   - `ps5lm_activity_begin/data/end` hooks drive both `heap_request_begun/ended()` and ORBIT UI state cues.
2. **Memory Management (`libps5lm_heap.a` ↔ ORBIT Core):**
   - Keep `patches/sdk/0001–0005` linked ahead of `libps5platform.a` (`--why-extract` verified).
   - Keep `ps5_heap_trim()` cadence (0.25 s post-request + every 10 s).
   - Model changes keep `LoadExec("/app0/eboot.bin", nullptr)` to avoid the documented ~5 GiB in-place unload leak.
3. **Entry Point Transition (`main.cpp` → `orbit::ps5`):**
   - Phase 2.1B replaces `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp`'s `return 0;` with the real title lifecycle (`open_data` → `log_sink_start` → `boot_then` → `llama-server` thread → ORBIT worker thread → 60 Hz UI loop → `LoadExec("exit")`).
4. **Deferred Internal Namespace Rename:**
   - `namespace ps5lm` and `PS5LM_*` env var names remain accepted temporarily (`ORBIT_*` prefix added in `main.cpp:957`, `PS5LM_VERSION` aliased to `ORBIT_VERSION`) to prevent unverified breakages before LLVM 19 cross-compilation is available.
