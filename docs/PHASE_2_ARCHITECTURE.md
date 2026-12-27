# ORBIT — Phase 2.0 Architecture & Unified PS5LM Integration Design

> **Status:** Integration audit and architecture specification only (Phase 2.0). Zero PS5, Vulkan, Mesa, or firmware source changes were made.  
> **Target Console:** PlayStation 5 Digital Edition · Firmware **14.42** (`UNVERIFIED / REQUIRES HARDWARE TEST`)  
> **Evidence Tags:** `VERIFIED IN SOURCE` · `DOCUMENTED BY UPSTREAM` · `EXTERNALLY REPORTED` · `ESTIMATED` · `UNVERIFIED / REQUIRES HARDWARE TEST`

---

## 1. Executive Summary

ORBIT will ship on PS5 as **one unified native homebrew title (`fSELF eboot.bin`)** combining:

1. **PS5LM's proven inference/runtime substrate** (`source/ps5lm/PS5LM-main/`): patched `llama.cpp` + `ggml-vulkan` + `RADV` + title-heap patches + POSIX compatibility shims + safe `LoadExec` lifecycle.
2. **ORBIT's portable C++17 core** (`orbit-ps5/src/core/` & `src/providers/`): `ConversationManager`, `PersonalityConfig`, `FileMemoryStore`, `GameNotesManager`, `ConfigStore`, `OpenAiHttpProvider`, `PosixHttpTransport`, and `OfflineFallbackProvider`.
3. **ORBIT's own native UI** (initially minimal log/orb screen, later `ps5-homebrew-ui` + symbol-isolated `ps5-opengl`).

**Architectural Recommendation:** **Approach 1 — Run PS5LM's `llama-server` in-process on a dedicated 16 MiB-stack thread and connect ORBIT Core via loopback HTTP/SSE (`127.0.0.1:<port>`).**  
It directly reuses Phase 1 & Phase 1.1 verified code (`OpenAiHttpProvider` + hardened `PosixHttpTransport`), preserves PS5LM's 52 `llama.cpp` patches, naturally serves future LAN phone/laptop clients from the same engine, and avoids re-implementing chat templating, KV/prompt disk caching, MTP speculative decoding, grammar sampling, and multimodal `mmproj` orchestration.

---

## 2. PS5LM Native Architecture Audit (14 Required Areas)

Every item below cites direct inspection of `source/ps5lm/PS5LM-main/`.

### 2.1 Native Entry Point & Lifecycle
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/main.cpp:909-1749`, `ps5/app/launch_app.c:1-42`, `docs/CONSOLE.md:126`)
- **Findings:**
  - `main(int, char**)` initializes storage (`open_data(title)`), starts the non-blocking `log_sink`, configures env vars (`radv_enable_unified_heap_on_apu=true`, `HOME`, `LLAMA_CACHE`, `LLAMA_ARG_CORS_ORIGINS=localhost`), loads `env.txt`, logs memory pools, opens `Display` (`1920x1080`) + `hui::gfx::Renderer` (unless headless), calls `sceSystemServiceHideSplashScreen()`, spawns `boot_then` on a 16 MiB-stack pthread to probe `ggml` devices and start `llama-server`, then enters a 60 Hz main loop paced by `display.swap()` (or `sceKernelUsleep(16667)` when headless).
  - **Titles must never call `exit()` or `_Exit()`** (`docs/CONSOLE.md:126` — causes `SIGSYS`). Shutdown runs `sceSystemServiceLoadExec("exit", nullptr)` (`main.cpp:254`).
  - `launch_app.c` is a tiny separate ELF payload sent to `elfldr` that calls `sceUserServiceGetForegroundUser()` and `sceLncUtilLaunchApp(TITLE_ID, NULL, &param)` because launching without a foreground user causes the system to terminate the title after ~20 s (`docs/BUILDING.md:94-96`).

### 2.2 Build System & Toolchain
- **Evidence:** `VERIFIED IN SOURCE` (`scripts/build-app.sh:1-379`, `ps5/app/toolchain.cmake`, `ps5/app/ps5cc`, `ps5/app/ps5cxx`)
- **Findings:**
  - Compiler wrappers `ps5cc`/`ps5cxx` invoke `$PS5_VULKAN_ROOT/tooling/prospero-clang18` (`PS5_CLANG_C`/`PS5_CLANG_CXX`).
  - `llama.cpp` is configured with `-DBUILD_SHARED_LIBS=OFF -DGGML_VULKAN=ON -DGGML_RPC=ON -DGGML_OPENMP=OFF -DLLAMA_OPENSSL=OFF`, x86 ISA flags `SSE42/AVX/AVX2/FMA/F16C/BMI2=ON`, **`AVX512=OFF`** (`build-app.sh:94-95`), and explicit `-fexceptions -fcxx-exceptions -frtti`.
  - App sources compile mostly C++20 with `-fexceptions -fcxx-exceptions` (`main.cpp` also enables `-frtti`); `app_crt.cpp` compiles `-fno-exceptions -fno-rtti`.
  - Final linking uses `$sdk/bin/prospero-lld` (`build-app.sh:297`) with `--wrap=sceAgcInit` (`build-app.sh:290`), `--wrap` on `printf/fprintf/vprintf/vfprintf/puts/fputs/fputc/putc/putchar/fwrite/abort` redirected to `log_sink.cpp`, and `--exclude-libs=ALL`.
  - **`--gc-sections` is intentionally omitted** on `prospero-lld` (`build-app.sh:294`) to protect RADV's weak dispatch table.
  - Title linking runs `ps5-native-tool link --module-sdk 0x02000009 --companion-sdk 0x08050001 --file-name eboot.elf` (`build-app.sh:317-320`), then signs **both** `eboot.bin` (`--magic 0x1D3D154F`) and `eboot-ppr.bin` (`--magic 0xEEF51454`) (`build-app.sh:329-330`).
  - Hard build gate (`build-app.sh:37-40`): aborts if `libvulkan_radeon.ps5.a` lacks `RADV_PS5_SUBMIT_STATS` (Mesa patch `0010`).

### 2.3 PS5 SDK Dependencies & Title Shims
- **Evidence:** `VERIFIED IN SOURCE` (`patches/sdk/BASE`, `patches/sdk/README.md`, `ps5/app/compat_app.c:1-286`, `scripts/build-app.sh:237-320`)
- **Findings:**
  - Pins `mihawk-99/PS5_PayloadSDK` at commit `b83202be73e930050e00de0f1b4d9ec46c0391bf`.
  - Generates 4 synthetic stub shared libraries (`libSceAgc.so`, `libSceAgcDriver.so`, `libSceAmpr.so`, `libSceMouse.so`) at build time (`build-app.sh:237-276`).
  - `compat_app.c` fills libc/POSIX symbols that resolve to `NULL` or fail inside a title: `execlp`, `pipe2`, `getpwuid`, `timegm`, `posix_madvise`, `isatty`, `fork`, `pathconf`, `readlink`, `link`, `symlink`, `mkstemp`, numeric-only `getnameinfo`, numeric-only `getaddrinfo`/`freeaddrinfo` (SDK's returns `EAI_FAIL`), `accept4` (with `errno` logging), `hui_release_splash`, and C-locale `localeconv()` returning `"."` (prevents `nlohmann::json` aborting on floats).
  - `cpp_runtime.cpp:42-45` modifies `operator new` failure to throw `std::bad_alloc()` instead of trapping, enabling `llama-server` (`patches/0014`) to return an HTTP error reply on OOM rather than crashing the console.
  - Note: ORBIT must assign its own unique `titleId` and `contentId` in `sce_sys/param.json` — **do not reuse `PPSA99575` / `UP9000-PPSA99575_00-PS5LMVULKAN00001`**.

### 2.4 Memory Configuration & Allocation
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/sce_sys/param.json:12-39`, `ps5/app/heap_info.cpp`, `patches/sdk/README.md`, `main.cpp:337-381`, `main.cpp:944`, `main.cpp:1408-1434`) · `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:116-122`)
- **Findings:**
  - `param.json` sets `"downloadDataSize": 16384` (16 GiB `/download0` app storage), `"kernel": { "flexibleMemorySize": 268435456 }` (256 MiB), and **omits** any `amm` block.
  - On FW 11.60–13.60 (upstream), this yields **12.1875 GiB** direct memory (13.375 GiB on PS5 Pro) vs 11.4375 GiB with the old `amm` block. Setting `radv_enable_unified_heap_on_apu=true` (`main.cpp:944`) exposes the full pool as one Vulkan heap instead of a 2/3 split.
  - Title heap patches `patches/sdk/0001`–`0005` are compiled into `libps5lm_heap.a` and linked **ahead of** `libps5platform.a` (verified with `--why-extract` in `build-app.sh:138, 310-311`): zero-clears fresh chunks, blocks contended arena locks, uses 2 MiB segments with 64 KiB gaps, enables `ps5_heap_trim()`, and draws segments from unused flexible memory first (keeping a 64 MiB reserve) to leave more direct memory for Vulkan.
  - `main.cpp:1408-1427` triggers `ps5_heap_trim()` **0.25 s after each request** and every **10 s**.
  - Headless mode (`PS5LM_SCREEN=off`) saves **~350 MiB** of direct memory (`main.cpp:977`, `docs/CONSOLE.md:230`).

### 2.5 `llama.cpp` Integration & Model Planning
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/model_plan.hpp:1-173`, `ps5/app/main.cpp:734-810`, `patches/0001..0110`)
- **Findings:**
  - Built statically with 52 root patches + 10 fleet patches. Key runtime patches:
    - `0001`–`0002`: PS5 safe CPU thread defaults (`allowed_cpus - 2`, `--poll 0`) and `scePthreadSetaffinity`/`scePthreadSetprio`.
    - `0007`: weak C hooks `ps5lm_activity_begin/data/end` emitted from `tools/server/server-http.cpp`.
    - `0008`: non-blocking logging (`log_sink`).
    - `0014`: `std::bad_alloc` decode recovery.
    - `0018`, `0035`, `0036`: `--backend-sampling` with grammars/budgets/lazy outputs.
    - `0020`, `0043`–`0045`, `0110`: prompt cache disk spillover.
    - `0021`–`0022`, `0104`: Qwen-VL `mmproj` warming (`kVisionUbatch=256`, `kVisionImageCap=1280`).
    - `0029`: multi-turn hybrid state `seq_rm` fallback.
    - `0030`–`0033`: RDNA2 Vulkan matvec/IQ shader optimizations.
    - `0040`–`0042`: MoE streaming & APR prefetch/turbo.
    - `0094`–`0107`: hybrid compact state & system prompt caching.
  - `model_plan.hpp/.cpp` parses GGUF headers (local or 16 MiB range request) and computes optimal `ctx`, KV type (`f16`, `q8_0`, `q8_0/q4_0`, `q4_0`), `ubatch` (`kPromptUbatchAuto`: tries 512→256→128→64), `--backend-sampling`, and optional `--spec-type draft-mtp`.

### 2.6 Vulkan / RADV Integration
- **Evidence:** `VERIFIED IN SOURCE` (`patches/mesa/README.md`, `scripts/build-app.sh:37-40`, `docs/CI.md:76-77`) · `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:116-122`)
- **Findings:**
  - Uses `PS5_Vulkan` (`f410e67a...`) + `PS5_Mesa` (`1ba9874f...`) with 4 patches (`0007` deferred buffer free, `0008` submit thread opt-in, `0009` wait spin/sleep tuning, `0010` gated submit stats log).
  - **No Vulkan loader** — direct forwarding (`vkGetInstanceProcAddr` → `vk_icdGetInstanceProcAddr`, plus `vk_common_*`).
  - Upstream measured `PlayStation 5 GPU (RADV NAVI21), Vulkan 1.4` on FW 13.60.

### 2.7 Model Loading & Storage Lifecycle
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/main.cpp:219-241`, `main.cpp:812-879`, `main.cpp:1216-1289`, `ps5/app/storage.cpp`)
- **Findings:**
  - `open_data(title)` tries `/data/PS5LM/models` first; if unavailable, writes `{"PID":<pid>}` to `/download0/etahen_jailbreak` (OnionHEN request protocol), polls up to 10 s, and falls back to `/download0/PS5LM`. `find_sandbox()` scans `/mnt/sandbox/<TITLE>_000..050`.
  - Model switching **cannot** safely unload in place (leaks ~5 GiB of direct pool on 27B per `docs/CONSOLE.md:226`). Instead, PS5LM writes the next path (or `"none"`) to `model.txt`, waits 3 frames showing a busy screen, flushes `log_sink`, stops `llama_server`, and calls `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)`.
  - Writes >2.2 GB from a title suffer a severe platform throttle (~1.2 MB/s); PS5LM works around this by streaming large downloads through loopback `ftpsrv` (`127.0.0.1:2123`, `ps5lm-ftpsrv.elf`) or user `ftpsrv` on `2121` (`docs/CONSOLE.md:70-99`).

### 2.8 Inference Request / Response Flow
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/main.cpp:655-674`, `main.cpp:812-858`, `ps5/app/activity.cpp:234-315`, `ps5/app/stats.hpp:169-178`)
- **Findings:**
  - `run_server()` invokes `int llama_server(int argc, char** argv)` inside a `try/catch` block on a dedicated 16 MiB-stack pthread, listening on port **`8081`**.
  - Request telemetry hooks (`ps5lm_activity_begin/data/end`) stream into `activity.cpp` (which skips `introspect` payloads to avoid buffering tens of MB of logits) and trigger `heap_request_begun()` / `heap_request_ended()`.
  - `ask_self()` posts loopback JSON requests to `/v1/chat/completions` (`stream: true`, `enable_thinking: false`) or `/v1/systemone`.
  - Exposes standard OpenAI endpoints (`/v1/models`, `/v1/chat/completions`, `/metrics`, `/slots`, `/v1/systemone`).

### 2.9 HTTP / Server Implementation
- **Evidence:** `VERIFIED IN SOURCE` (`main.cpp:832-841`, `main.cpp:949`, `ps5/app/compat_app.c:150-265`, `docs/BUILDING.md:24`)
- **Findings:**
  - `llama-server` uses its embedded `cpp-httplib` HTTP server over POSIX sockets backed by `compat_app.c`'s numeric `getaddrinfo`/`getnameinfo` and `accept4`.
  - API keys come from `LLAMA_API_KEY` env var (never logged — `redact_secrets()` masks them in `main.cpp:844`).
  - CORS defaults to `LLAMA_ARG_CORS_ORIGINS=localhost`.
  - Outbound HTTPS downloads (in `market.cpp`/`fetch.cpp`) use Sony's `libSceHttp2` + `libSceSsl` (not needed for offline ORBIT inference).

### 2.10 Threading & Synchronization
- **Evidence:** `VERIFIED IN SOURCE` (`main.cpp:682-732`, `main.cpp:852-893`, `main.cpp:1084-1103`, `main.cpp:1290-1313`)
- **Findings:**
  - **Every heavy thread requires explicit 16 MiB stack** (`pthread_attr_setstacksize(&attr, 16u << 20)`): `run_server`, `boot_then`, and fleet RPC worker.
  - Background model rescans, debug reports, and probes use detached `std::thread` with `std::mutex` + `std::atomic` flags.
  - Main UI loop stays strictly non-blocking at 60 Hz; `stats.snapshot()` copies `Live` under a mutex.
  - CPU pinning (`patches/0001`, `0002`) is critical: spinning on all payload-visible CPUs starved system services and caused console shutdowns (`docs/CONSOLE.md:32`).

### 2.11 Controller & Peripheral Input
- **Evidence:** `VERIFIED IN SOURCE` (`main.cpp:1316-1327`, `main.cpp:1372-1380`, `main.cpp:1443-1478`, `ps5/app/usb_input.hpp`)
- **Findings:**
  - DualSense via `hui::ps5::Pad` (`libScePad`) fed into `hui::InputTracker`.
  - USB keyboard (`libSceKeyboard.sprx`, up to 8 ports, 96 B samples), USB mouse (`libSceMouse`, up to 4 ports, 40 B samples), and HDMI-CEC remote via `UsbInput`, merged with `merge_input()`.
  - Remote testing hook: writing button names (`cross`, `circle`, `l1`, etc.) to `data_path("press")` injects actions without a controller.

### 2.12 Rendering / UI Framework
- **Evidence:** `VERIFIED IN SOURCE` (`ps5/app/display.hpp/.cpp`, `main.cpp:986-1029`, `scripts/build-app.sh:174-193`, `docs/CONSOLE.md:230`)
- **Findings:**
  - `ps5-homebrew-ui` renders over `ps5-opengl` (EGL 4.6 core profile via `eglSetDisplayModePS5`, `eglSwapInterval(1)`).
  - **Critical symbol isolation:** `ps5-opengl` and `RADV` share **4,399 Mesa symbol names**. `build-app.sh:188` links `ps5-opengl` into a single relocatable object (`gl_all.o`), runs `llvm-objcopy --keep-global-symbols`, wraps `sceAgcInit` with an atomic once-guard, and stubs `_ZTH23_mesa_glapi_tls_Context`.
  - Manrope & DejaVu fonts are baked as `.huifont` textures in `/app0/assets/fonts/`.

### 2.13 Audio
- **Evidence:** `VERIFIED IN SOURCE` (`main.cpp:1320-1327`, `main.cpp:1479-1488`)
- **Findings:**
  - Uses `hui::ps5::AudioOut` + `hui::audio::Mixer` + `SoundBank` solely for short UI SFX chimes (`SoundSet::glass`), paired with `pad.rumble()`.
  - **No `libSceAudioIn` microphone capture, no DualSense speaker port routing, and no TTS engine exist in PS5LM.**

### 2.14 Shutdown, Crash Diagnostics & Restart Handling
- **Evidence:** `VERIFIED IN SOURCE` (`main.cpp:250-255`, `main.cpp:388-398`, `main.cpp:472-508`, `main.cpp:860-879`, `main.cpp:1535-1540`)
- **Findings:**
  - Safe quit: consumes `quit` request file, flushes `fflush(nullptr)` and `log_sink_flush(1000)`, calls `sceSystemServiceLoadExec("exit", nullptr)`.
  - Model restart: calls `llama_server_terminate()`, waits up to **10 s** (100 × 100 ms) because active generation can block HTTP threads, flushes logs, calls `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)`.
  - Rest-mode guard: calls `sceSystemServicePowerTick()` every 30 s while work is active (`main.cpp:388-398`), preventing OS suspend (on jailbroken consoles controllers do not reconnect after rest mode).
  - Diagnostics: optional `debug-report.txt` copies last 256 KiB of `app.log`/`llama.log` and optionally polls `klogsrv` (port `3232`) or `etaHEN` klog (`9081`), saving to data root and `/mnt/usb0`/`/mnt/usb1`.

---

## 3. PS5LM Reuse / Adapt / Exclude Matrix

| PS5LM Component | Decision | Rationale |
| :--- | :---: | :--- |
| `scripts/build-app.sh` pipeline (symbol isolation, stub `.so`, `--wrap`, `fSELF` signing) | **REUSE** | Proven solution to Mesa symbol collisions, missing title stubs, and dual `eboot.bin`/`eboot-ppr.bin` signing. |
| `ps5/app/compat_app.c` & `cpp_runtime.cpp` | **REUSE** | Fixes title-breaking `isatty`, `getaddrinfo`, `accept4`, `localeconv`, and `std::bad_alloc` behavior. |
| `patches/sdk/0001–0005` (`libps5lm_heap.a`) | **REUSE** | Prevents fragmentation, zeroes direct memory chunks, trims heap after each request, uses flex memory first. |
| `patches/mesa/0007–0010` + `patches/0001..0110` (`llama.cpp`) | **REUSE** | Essential GPU safety, non-blocking logs, RDNA2 kernels, safe CPU defaults, `mmproj` & activity hooks. |
| `ps5/app/model_plan.hpp/.cpp` | **REUSE** | Accurate GGUF header parsing and memory-budget planning for Qwen 3.5 hybrid models. |
| `ps5/app/heap_info.hpp/.cpp`, `log_sink.hpp/.cpp`, `storage.hpp/.cpp` | **REUSE** | Prevents `/data` write stalls, tracks exact direct/flexible pools, handles `/data` vs `/download0` fallback. |
| `ps5/app/display.hpp/.cpp` & `usb_input.hpp/.cpp` | **ADAPT** | Reuse EGL/OpenGL setup & DualSense/USB/CEC input; pair with ORBIT's orb/chat renderer instead of `dashboard.cpp`. |
| `ps5/app/activity.cpp` & `stats.hpp/.cpp` | **ADAPT** | Reuse `heap_request_begun/ended` hook pattern and memory/load telemetry; wire state transitions to ORBIT Core (`Thinking`/`Speaking`). |
| `ps5/app/settings.hpp` (`make_api_key`, `write_whole`) | **ADAPT** | Reuse 24-char token generator for LAN pairing in Phase 5; keep ORBIT `ConfigStore` schema. |
| `ps5/app/ftp_writer.hpp/.cpp` & `patches/ftpsrv` | **ADAPT (Optional)** | Reuse only if ORBIT later downloads >2 GB models directly on console. |
| `ps5/app/dashboard.cpp` (134 KB) | **EXCLUDE** | PS5LM's benchmark/library UI; replace with ORBIT's minimalist dark/cyan core + expandable panel. |
| `ps5/app/market.cpp` (Hugging Face downloader) | **EXCLUDE (for POC)** | Not needed for offline-first ORBIT MVP; reconsider post-Phase 4. |
| `ps5/app/fleet_worker.cpp`, `rpc_*`, `patches/fleet/*` | **EXCLUDE** | Multi-PS5 RPC clustering is out of scope for ORBIT. |
| `ps5/app/probes.cpp` / `report.cpp` | **ADAPT (Minimal)** | Borrow memory-logging lines (`log_memory`) for FW 14.42 bring-up POC; omit full report UI. |
| `third_party/ps5-exporter` | **EXCLUDE (for POC)** | Optional telemetry payload (temp/fan/drive space); not required for inference POC. |

---

## 4. Unified Architecture Comparison: Approach 1 vs Approach 2

| Criterion | **Approach 1: In-Process `llama-server` + Loopback HTTP/SSE** *(Recommended)* | **Approach 2: Direct `llama.cpp` C API (`llama_init_from_model` / `llama_decode`)** |
| :--- | :--- | :--- |
| **Memory overhead** | Slightly higher (~50–120 MiB `ESTIMATED` for `cpp-httplib` + JSON buffers + loopback socket buffers). | Lowest baseline (no HTTP stack for local turns), though a LAN server still needs an HTTP layer in Phase 5. |
| **Code complexity** | **Low.** Directly reuses ORBIT's Phase 1/1.1 `OpenAiHttpProvider` + hardened `PosixHttpTransport` and PS5LM's `run_server()`. | **High.** Must manually implement tokenization, chat templates, KV/recurrent slot reuse, samplers, grammars, stopping, streaming, cancellation, and `mmproj`. |
| **Patch maintenance** | **Minimal.** Keeps all 52 PS5LM `llama.cpp` patches intact (`activity` hooks, `disk-cache`, `draft-mtp`, `seq_rm` fallback, `mmproj` warming). | **High.** Bypasses `tools/server/*` patches; must re-implement fixes directly against shifting `llama.h` APIs. |
| **Portability (Desktop ↔ PS5)** | **Identical transport** on desktop Linux, macOS, and PS5 (`127.0.0.1:<port>`). | Requires separate provider implementation + test harness for desktop vs PS5. |
| **Inference performance** | Virtually identical `tok/s` (`ESTIMATED` <1–2 ms loopback overhead per turn vs hundreds/thousands of ms model inference). | Marginally lower first-token dispatch latency (<1 ms), negligible for chat. |
| **LAN sharing readiness** | **Native.** Same `llama-server` engine backs both local ORBIT and authenticated LAN gateway. | Requires building an entire OpenAI-compatible server layer from scratch. |
| **POC implementation effort** | **Lowest** — smallest delta from Phase 1.1 verified code. | **Highest** — weeks of extra C API glue and edge-case debugging before first response. |

### Recommendation
**Adopt Approach 1 (`llama-server` in-process on `127.0.0.1:8081` + ORBIT loopback `OpenAiHttpProvider`).**  
Revisit direct C API hooks *only* if hardware profiling on FW 14.42 proves loopback memory overhead blocks a required target model — which is unlikely given Qwen 3.5 9B's ~6–7 GiB footprint inside ~12.19 GiB direct memory (`ESTIMATED` headroom >4 GiB).

---

## 5. Unified ORBIT-PS5 Architecture Diagram

```mermaid
flowchart TB
    subgraph PS5["Single Native PS5 Title (fSELF eboot.bin · Unique Title ID)"]
        UI["ORBIT UI Layer<br/>(POC: Minimal Status Log → Phase 4: Animated Orb + Panel)<br/>ps5-homebrew-ui + symbol-isolated libps5lm_gl.a"]
        INPUT["Input Adapter<br/>DualSense (libScePad) · USB KB/Mouse · HDMI-CEC"]
        CORE["ORBIT Portable Core (C++17)<br/>ConversationManager · Personality · FileMemoryStore<br/>GameNotesManager · ConfigStore"]
        PROV["OpenAiHttpProvider + PosixHttpTransport<br/>(Phase 1.1 hardened chunked/SSE + EOF checks)"]
        FALLBACK["OfflineFallbackProvider<br/>(Honest degraded mode)"]
        SRV["PS5LM llama-server Thread (16 MiB stack)<br/>127.0.0.1:8081 · OpenAI /v1/* · model_plan"]
        HOOKS["Activity & Heap Hooks<br/>ps5lm_activity_* → heap_request_begun/ended → ps5_heap_trim"]
        GPU["ggml-vulkan + Patched RADV (0007–0010)<br/>Unified APU Direct Memory Heap"]
        SHIM["Title Runtime Base<br/>compat_app.c · cpp_runtime.cpp · libps5lm_heap.a<br/>log_sink · storage (/data ↔ /download0) · LoadExec"]
        LAN["(Phase 5) Authenticated LAN Gateway<br/>Pairing Key · CORS · /orbit/v1/*"]
    end

    MODEL[("GGUF Model + optional mmproj<br/>/data/ORBIT/models or /download0/ORBIT/models")]
    MEM[("orbit_memory.json / orbit_games.json<br/>orbit_config.json")]
    REMOTE["Phone / Laptop Client<br/>(Future Phase 5)"]

    INPUT --> UI --> CORE
    CORE <--> MEM
    CORE --> PROV
    PROV -. "On failure" .-> FALLBACK
    PROV <-->|"Loopback HTTP/SSE<br/>127.0.0.1:8081"| SRV
    SRV --> HOOKS --> SHIM
    SRV --> GPU
    MODEL --> SRV
    SHIM --> UI
    REMOTE -. "Phase 5 Bearer Auth" .-> LAN -.-> CORE
```

---

## 6. Threading, Synchronization & Memory Model

- **Main Thread (60 Hz loop):** Owns `Display`, `hui::gfx::Renderer`, `Pad`/`UsbInput`, `AudioOut`, and calls `ps5_heap_trim()` 0.25 s post-request + every 10 s. Never blocks on disk logs or inference.
- **Boot Thread (16 MiB stack, joined):** Probes `ggml` Vulkan devices, reads free direct/flexible memory, parses GGUF headers via `model_plan`, starts `llama-server`.
- **`llama-server` Thread (16 MiB stack):** Runs `llama_server(argc, argv)` on `127.0.0.1:8081`. Uses `patches/0001` safe thread count (`allowed_cpus - 2`, `--poll 0`).
- **ORBIT Inference Worker Thread (16 MiB stack):** Executes `ConversationManager::send_message_stream()` so blocking `PosixHttpTransport` SSE reads never stall the 60 Hz TV render loop. Streams token deltas into a mutex-protected queue / atomic `CoreState` (`Idle`/`Thinking`/`Speaking`).
- **Memory Budget Notes:**
  - Direct memory (`param.json` with `flexibleMemorySize: 256 MiB`, no `amm`): `12.1875 GiB` on FW 13.60 (`DOCUMENTED BY UPSTREAM`); **must be re-measured on FW 14.42**.
  - Flexible memory: `256 MiB` configured (`111–148 MiB` free on FW 11.60 upstream); `patches/sdk/0005` keeps a `64 MiB` reserve before falling back to direct memory.
  - Display + UI overhead: `~0.35 GiB` (`DOCUMENTED BY UPSTREAM`). Headless POC mode (`SCREEN=off`) frees that `~0.35 GiB`.
  - Model switching: always write next model to `model.txt`, flush `log_sink`, terminate server (10 s cap), and restart via `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)`.

---

## 7. ORBIT Platform Abstraction Gap Analysis

Inspected directly in `orbit-ps5/src/platform/platform_interfaces.hpp` (94 lines) and `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp` (88 lines):

| Interface / Area | Current State in `orbit-ps5/` | Gap to Bridge for Native PS5 Title |
| :--- | :--- | :--- |
| **`main()` lifecycle** | `ps5_entry_stub.cpp:86` returns `0`. | Replace with PS5 title loop + `sceSystemServiceHideSplashScreen()` + `LoadExec("exit")` / `LoadExec("/app0/eboot.bin")` + `sceSystemServicePowerTick()`. |
| **Storage paths** | Hardcoded `/data/orbit/orbit_memory.json` (`ps5_entry_stub.cpp:49`). | Wire PS5LM's `open_data()` fallback (`/data/ORBIT` → `/download0/etahen_jailbreak` probe → `/download0/ORBIT`). |
| **Default provider config** | Hardcoded `192.168.1.50:8080` (`ps5_entry_stub.cpp:64-65`). | Default to `127.0.0.1:8081` (in-process `llama-server`) with optional LAN override via `ConfigStore`. |
| **Cancel / busy-state signal** | Not on `InferenceProvider`. | Add optional cancellation token or stop flag so user can abort a long generation cleanly. |
| **`IRenderer`** | Clean interface (`init`, `render`, `shutdown`), no PS5 impl. | Add `Ps5LogRenderer` (POC) and `Ps5GlRenderer` (Phase 4 via `ps5-homebrew-ui` + `libps5lm_gl.a`). |
| **`IInputController`** | Clean enum `InputAction`, no PS5 impl. | Map `hui::ps5::Pad` + `UsbInput` actions (plus optional `press` file hook for headless testing). |
| **`IAudioOutput` / `IAudioInput`** | Honest `NullAudioOutput` / `NullAudioInput`. | Keep `NullAudioInput` until FW 14.42 mic probe; Phase 4 can wire `hui::ps5::AudioOut` chimes. |
| **C++ standard mismatch** | `orbit-ps5` builds `-std=c++17`. | Verify `-std=c++20` compatibility (or compile `orbit-core` as C++17 static lib linked into C++20 PS5 main). |
| **POSIX networking shim** | Uses standard `getaddrinfo`/`poll`/sockets. | Link against PS5LM `compat_app.c` so `getaddrinfo("127.0.0.1", "8081", ...)` succeeds in title mode. |
| **`std::filesystem` & logging** | `FileMemoryStore`/`GameNotesManager` use `fopen`/`rename`. | Route diagnostic `fprintf(stderr, ...)` through PS5LM's `--wrap` `log_sink` so writes never stall Vulkan submits. |

---

## 8. Smallest Native Proof of Concept (POC — Phase 2.1 Target)

Eight strictly sequential steps with zero extra features (no dashboard, no LAN, no vision, no voice, no overlay):

1. **Launch** as a minimal unique-`titleId` native PS5 title (`fSELF eboot.bin`, `param.json` without `amm`, `flexibleMemorySize: 256 MiB`).
2. **Initialize platform**: `open_data()`, non-blocking `log_sink`, `compat_app.c`, `libps5lm_heap.a`, log exact FW version + direct/flexible memory sizes + sandbox status.
3. **Initialize inference**: start `ggml-vulkan` / patched `RADV` with `radv_enable_unified_heap_on_apu=true`; spawn `llama-server` thread (16 MiB stack) bound to `127.0.0.1:8081`.
4. **Load smallest Qwen**: `Qwen3.5-0.8B-Q4_K_M.gguf` via `model_plan` (`-ngl 999 -lm none --reasoning off`).
5. **Send single prompt**: run ORBIT `ConversationManager` → `OpenAiHttpProvider` → `PosixHttpTransport` against `http://127.0.0.1:8081/v1` (verify `/v1/models` + streaming SSE `/v1/chat/completions`).
6. **Receive & log response**: capture first-token latency, total tokens, `tok/s`, post-request direct/flexible memory, and full text to `app.log`.
7. **Minimal native display**: either keep system splash with `notify()` toasts (`SCREEN=off` baseline) or clear screen dark `#07090D` + single cyan `#22D3EE` status dot/text line.
8. **Clean exit**: call `llama_server_terminate()`, wait up to 10 s, flush `log_sink`, exit via `sceSystemServiceLoadExec("exit", nullptr)` (never `exit()`).

---

## 9. Qwen Model Ladder & Hardware Measurement Plan

No model weights are downloaded or committed in Phase 2.0. Evaluate sequentially on FW 14.42:

| Tier | Model | Role | Upstream PS5 ≤13.60 Ref | Status on FW 14.42 |
| :---: | :--- | :--- | :--- | :---: |
| 1 | `Qwen3.5-0.8B-Q4_K_M.gguf` | First bring-up / smoke test | `207 tok/s` (`DOCUMENTED BY UPSTREAM`, `BUILD_STATUS.md`) | **UNVERIFIED** |
| 2 | `Qwen3.5-2B-Q4_K_M.gguf` | Low-memory fallback | Not listed at 2B GPU in `CONSOLE.md` (payload CPU: `8.5–9.2 tok/s` mlocked) | **UNVERIFIED** |
| 3 | `Qwen3.5-4B-Q4_K_M.gguf` | Balanced target (+ future `mmproj`) | Fits comfortably inside 12 GiB (`ESTIMATED`) | **UNVERIFIED** |
| 4 | `Qwen3.5-9B-Q4_K_M.gguf` | Primary target (+ future `mmproj` check) | `55 tok/s` (`DOCUMENTED BY UPSTREAM`, `BUILD_STATUS.md`); `Ornith-1.5-9B`: `50.4 tok/s` gen, `5.04–5.27 GiB` free (`CONSOLE.md:168-170`) | **UNVERIFIED** |

**Metrics to log per tier on FW 14.42:** FW string/hex, direct pool total/free/largest block, flex pool total/free, CPU heap mapped/in-use/segments, model load time (ms), prompt eval `tok/s`, generation `tok/s`, TTFT (ms), 10-turn drift in free direct memory, and `LoadExec` clean restart recovery.
