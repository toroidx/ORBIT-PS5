# ORBIT — Phase 2.0 Firmware 14.42 Compatibility Matrix

> **CRITICAL DISCLAIMER:**  
> PS5LM upstream documents hardware testing **up to Firmware 13.60** (PS5 Slim CFI-2015, Relapse + kstuff-lite 1.11 + ShadowMountPlus 1.7beta2 + etaHEN 2.5B; `docs/CONSOLE.md:7-9`).  
> **Target:** PS5 Digital Edition · **Firmware 14.42**.  
> **Zero FW 14.42 hardware tests have been executed.** Every assumption beyond desktop/source verification is explicitly categorized below. Never treat upstream ≤13.60 or desktop CI results as proof of FW 14.42 compatibility.

---

## 1. Compatibility Categories Summary

| Category | Meaning |
| :--- | :--- |
| **Confirmed compatible** | Verified on target platform or pure portable host code with zero PS5 firmware coupling. |
| **Potentially compatible but untested** | Standard public/title APIs or upstream ≤13.60 implementations with no known FW 14.42 breaking change, **not yet run on FW 14.42**. |
| **Known incompatible** | Proven broken/prohibited in PS5 title processes or incompatible with target architecture (must avoid or shim). |
| **Unknown / requires hardware testing** | Firmware-sensitive kernel, GPU driver, HEN, loader, memory, or hardware behavior where breakage on FW 14.42 is plausible or unmeasured. |

---

## 2. Detailed Component Compatibility Matrix

### Confirmed compatible (Host / Pure Portable Logic Only)
- **ORBIT C++17 Core logic** (`json_min`, `personality`, `config_store`, `FileMemoryStore`, `game_notes`, `conversation_manager`, `offline_fallback_provider`): pure ISO C++17 + POSIX file I/O; zero PS5 syscalls. *(Still requires cross-compilation with `prospero-clang18` and storage-path verification on FW 14.42.)*
- **ORBIT `OpenAiHttpProvider` + `PosixHttpTransport`**: verified against desktop loopback TCP & live `llama-server b12602` (`11/11` test groups passing). *(Socket/title behavior on FW 14.42 is listed separately below.)*
- **GGUF header planning (`model_plan.hpp/.cpp`)**: pure metadata parser (`DOCUMENTED BY UPSTREAM` host unit test).

### Potentially compatible but untested (on FW 14.42)
- **Title `fSELF` dual signing (`--magic 0x1D3D154F` / `0xEEF51454`, `--module-sdk 0x02000009`, `--companion-sdk 0x08050001`)**: standard parameters used by `PS5_Vulkan` and `PS5LM` (`build-app.sh:317-330`).
- **Clean-room `libc.prx` + `compat_app.c` POSIX shims** (`isatty`, `getaddrinfo`, `getnameinfo`, `accept4`, `localeconv`, `mkstemp`, etc.): designed specifically to avoid missing WebKit/system imports across title processes.
- **`cpp_runtime.cpp` throwing `std::bad_alloc()`**: standard C++ exception behavior (`-fexceptions -fcxx-exceptions`).
- **`patches/sdk/0001–0005` (`libps5lm_heap.a`)**: uses standard direct/flexible memory syscalls (`sceKernelAllocateDirectMemory`, etc.); verified upstream on FW 11.60–13.60.
- **`sceSystemServiceHideSplashScreen()`, `sceSystemServicePowerTick()`, `sceKernelGetSystemSwVersion()`**: stable retail title APIs, untested by us on FW 14.42.
- **`sceSystemServiceLoadExec("exit", nullptr)` & `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)`**: standard title exit & self-restart used by PS5LM on FW 13.60 (`docs/CONSOLE.md:226`).
- **DualSense input (`libScePad` / `hui::ps5::Pad`) & USB keyboard/mouse (`libSceKeyboard.sprx` / `libSceMouse`)**: standard peripheral APIs; `usb_input.hpp` verified on FW ≤13.60 upstream.
- **`AudioOut` UI chimes (`hui::ps5::AudioOut`) & `pad.rumble()`**: standard output APIs; untested on FW 14.42.
- **`llama.cpp` `AVX/AVX2/FMA/F16C/BMI2` (no `AVX512`) + `patches/0001` CPU thread defaults**: Zen 2 ISA is fixed across all PS5 revisions (digital/slim).
- **`ps5-homebrew-ui` + symbol-isolated `libps5lm_gl.a` (`ps5-opengl` EGL 4.6)**: verified on FW ≤13.60 upstream; depends on `sceAgcInit` / AGC driver compatibility below.

### Known incompatible (Do NOT Use / Already Replaced)
- **Calling `exit()` or `_Exit()` from a PS5 title**: triggers `SIGSYS` (`DOCUMENTED BY UPSTREAM`, `docs/CONSOLE.md:126`). Always use `sceSystemServiceLoadExec("exit", nullptr)`.
- **Unpatched SDK `getaddrinfo()`**: returns `EAI_FAIL` in PS5 titles (`compat_app.c:206`). Must use numeric `compat_app.c` override.
- **Direct calls to `isatty`, `getnameinfo`, `mkstemp`, `readlink`, `link`, `symlink`, `pathconf`, `fork`**: resolve to `NULL` in title context (crash on jump to `0x0`, `docs/CONSOLE.md:127`). Must link `compat_app.c`.
- **In-place `llama-server` model unloading**: leaks `~5 GiB` of direct memory pool (`docs/CONSOLE.md:226`). Must restart via `LoadExec("/app0/eboot.bin", nullptr)`.
- **Large (>2.2 GB) direct title writes to `/data`**: platform throttles title writes to `~1.2 MB/s` (`docs/CONSOLE.md:70-74`). Use `ftpsrv` loopback helper if downloading models on-console.
- **Running inference in a standalone `elfldr` payload (`>4–5 GiB`)**: payloads receive `sys_budget_set(0)` (zero direct memory, `0x80020023`, `docs/CONSOLE.md:21-25`) and suffer OS paging of un-mlocked models (`docs/CONSOLE.md:58-62`). **Must be a native title.**
- **Unmodified `libvulkan_radeon.ps5.a` (without Mesa patch `0010`)**: printing submit stats under submit lock stalls generation (`build-app.sh:37-40`).
- **Spinning `--poll 50` on all payload-visible CPUs**: starves system services and shuts down the console (`docs/CONSOLE.md:32`). Must keep `patches/0001` (`--poll 0`, `cpus - 2`).
- **Linking `ps5-opengl` and `RADV` without symbol isolation**: 4,399 Mesa symbols collide (`docs/CONSOLE.md:230`).
- **Keeping `amm` block in `param.json`**: shrinks direct pool from `12.1875 GiB` to `11.4375 GiB` (`docs/CONSOLE.md:122`).
- **Reusing PS5LM's `titleId` (`PPSA99575`)**: collides if both apps are installed.

### Unknown / Requires Hardware Testing on FW 14.42
- **Direct & flexible memory pool sizes on FW 14.42**: `sceKernelGetDirectMemorySize()` and `sceKernelAvailableFlexibleMemorySize()` with `flexibleMemorySize: 256 MiB` and no `amm` block (upstream got `12.1875 GiB` on 13.60 — FW 14.42 could differ slightly).
- **`PS5_Vulkan` / `PS5_Mesa` RADV ioctl & AGC driver compatibility on FW 14.42**: **HIGHEST RISK.** `PS5_Vulkan` was measured on FW `6.02–12.70` and `PS5LM` on `13.60`. Any FW 14.42 kernel/AGC ioctl or memory-mapping change could fail `vkCreateDevice` or cause `VK_ERROR_DEVICE_LOST` / kernel panic.
- **Stub `.so` symbol resolution (`libSceAgc.so`, `libSceAgcDriver.so`, `libSceAmpr.so`, `libSceMouse.so`)** against FW 14.42 system libraries.
- **User's FW 14.42 jailbreak/loader stack (`kstuff` / `ShadowMountPlus` / `elfldr` / `HEN`):**
  - Whether `/download0/etahen_jailbreak` (`{"PID":<pid>}`) works on the user's FW 14.42 HEN, or whether `/data` is already open / requires a different HEN config (`app_jailbreak.exact_title_ids`).
  - Whether `ShadowMountPlus` registers ORBIT's custom `titleId` cleanly without `stale cave bridge detached` (`docs/CONSOLE.md:232`).
  - Whether `ps5-native-tool` `eboot.bin` vs `eboot-ppr.bin` magic is required by the FW 14.42 loader.
- **`LoadExec("/app0/eboot.bin", nullptr)` memory recovery & pool preservation** on FW 14.42.
- **Optional `ps5lm-ftpsrv.elf` (port `2123`) & `ps5-exporter.elf` (sensors/disk)** on FW 14.42.
- **`mmproj` Qwen-VL vision + `9B Q4_K_M` peak memory coexistence** with UI active on FW 14.42.
- **DualSense built-in speaker output routing & `libSceAudioIn` microphone capture** from a homebrew title (absent in PS5LM; requires isolated hardware probe).
- **In-game overlay / retail game memory coexistence / live framebuffer capture** (strictly Phase 8 R&D).

---

## 3. FW 14.42 Hardware Smoke-Test Order (Stop on First Failure)

1. **Bare Title Boot:** Unique `titleId`, no Vulkan, no `llama.cpp` — log FW version, `/data` vs `/download0` result, sandbox path, direct/flexible memory sizes, then test `LoadExec("exit")`.
2. **Loopback POSIX Socket Test:** Verify `compat_app.c` `getaddrinfo`/`accept4` + `PosixHttpTransport` against an in-process mock HTTP/SSE thread.
3. **RADV Init Test:** Initialize `ggml-vulkan` / RADV (`radv_enable_unified_heap_on_apu=true`), log device name, Vulkan version, heap size; run zero-model exit check.
4. **Qwen 0.8B Inference POC:** Load `Qwen3.5-0.8B-Q4_K_M.gguf`, execute one ORBIT streaming prompt over `127.0.0.1:8081`, log `tok/s` and memory deltas.
5. **LoadExec Restart Test:** Trigger self-restart via `LoadExec("/app0/eboot.bin", nullptr)` and confirm direct-memory free bytes return to Step 1 baseline.
6. **UI Coexistence Test:** Enable `libps5lm_gl.a` + minimal ORBIT orb, verify `~0.35 GiB` overhead and zero Mesa symbol faults.
7. **Model Ladder:** Step up `2B` → `4B` → `9B` (recording exact metrics for each).
