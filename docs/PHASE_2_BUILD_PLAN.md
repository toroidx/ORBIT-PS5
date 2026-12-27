# ORBIT — Phase 2.0 Build & Execution Plan (Phase 2.1 → 2.x)

> **Purpose:** Actionable step-by-step plan to stand up the PS5 cross-build toolchain, construct the smallest unified native ORBIT-PS5 POC (Phase 2.1), measure FW 14.42 hardware behavior, and advance safely into full UI/LAN/vision phases.

---

## 1. Environment Preparation (Off-Container Linux Host)

The current audit container lacks `clang`, `lld`, `cmake`, `ninja`, `meson`, shader compilers, `libsqlite3-dev`, PS5LM submodules, `PS5_Vulkan`, and FW 14.42 hardware. Perform cross-builds on a dedicated x86-64 Linux host (or CI container matching `docs/CI.md:73`):

1. **Install toolchain packages** (Arch/CachyOS list from `PS5LM/docs/BUILDING.md:42-44`, or Debian `trixie` package list in `.github/workflows/native-build.yml`).
2. **Fetch pinned sources & verify hashes** (exact commands in `docs/PHASE_2_DEPENDENCIES.md` §5):
   - `third_party/llama.cpp` (commit `d2bceda3d`)
   - `third_party/ps5-homebrew-ui` (`Phononenom/ps5-homebrew-ui`)
   - `ps5-opengl-sdk-1.0.0.tar.gz` (SHA-256 `a3ce70a1...241053`)
   - `PS5_Vulkan` (`f410e67a...`), `PS5_PayloadSDK` (`b83202be...`), `PS5_Mesa` (`1ba9874f...` + `patches/mesa/0007–0010`)
3. **Verify unmodified PS5LM cross-build first (baseline sanity check):**
   - Run `LLVM_CONFIG=/usr/bin/llvm-config-19 BUILD_JOBS=2 source/ps5lm/PS5LM-main/scripts/test-native-build.sh`.
   - Confirm `build/app-ps5/title/PPSA99575` builds and passes static ELF/FSELF inspection before editing a single ORBIT PS5 line.
   - Optionally smoke-test stock PS5LM on FW 14.42 to isolate any FW/HEN issues *before* integrating ORBIT.
4. **Sync repository branch cleanly:**
   - Note: this workspace has **no `.git` directory**. When syncing to GitHub `toroidx/ORBIT-PS5`, apply Phase 2.0 documentation changes on branch `phase-2/ps5lm-integration-audit` while keeping `main` unchanged until reviewed.

---

## 2. Coding Sequence (Smallest POC First)

### Phase 2.1 — Minimal Unified Native Title POC (`orbit-ps5-poc`)
*Goal: prove Steps 1–8 of `docs/PHASE_2_ARCHITECTURE.md` §8 on FW 14.42 with zero UI bloat.*

1. **Assign ORBIT Title Identity:** Create `orbit-ps5/ps5/sce_sys/param.json` with a **unique** `titleId` (e.g., verify no collision with `PPSA99575`), `contentId`, `downloadDataSize: 16384`, `kernel.flexibleMemorySize: 268435456`, **no `amm` block**, `requiredSystemSoftwareVersion: "0x0000000000000000"`.
2. **Reuse PS5LM Runtime Base (Read-Only Reference Copy or Thin Wrapper):**
   - Build static libs for `compat_app.c`, `cpp_runtime.cpp`, `libps5lm_heap.a` (with `patches/sdk/0001–0005` + `--why-extract` check), `log_sink.cpp`, `heap_info.cpp`, `storage.cpp`, `model_plan.cpp`.
   - Keep `source/ps5lm/` and original ZIP archives **completely untouched**.
3. **Add `orbit-core` Static Library Target (`-std=c++17`)** to the PS5 CMake/build script:
   - Compile `json_min.cpp`, `personality.cpp`, `config_store.cpp`, `memory_store.cpp`, `game_notes.cpp`, `conversation_manager.cpp`, `openai_http_provider.cpp`, `posix_http_transport.cpp`.
   - Confirm clean link against C++20 PS5 `main` (`-fexceptions -fcxx-exceptions`).
4. **Replace `ps5_entry_stub.cpp` (or add `ps5_poc_main.cpp`)** implementing:
   - `open_data(title_id)` → `/data/ORBIT` fallback to `/download0/ORBIT`.
   - `log_sink_start()` + `log_memory("at start", false)` + `sceKernelGetSystemSwVersion()`.
   - Optional headless (`SCREEN=off`) default with `notify()` status toasts, leaving system splash up (`sceSystemServiceHideSplashScreen()` deferred until `Display` opens).
   - 16 MiB-stack pthread running `llama_server(argc, argv)` on `127.0.0.1:8081` using `model_plan` for `Qwen3.5-0.8B-Q4_K_M.gguf`.
   - 16 MiB-stack pthread running ORBIT `ConversationManager` → `OpenAiHttpProvider` against `http://127.0.0.1:8081/v1` with a single test prompt, logging TTFT, total tokens, `tok/s`, and memory deltas.
   - Clean quit handler polling `quit` file → `llama_server_terminate()` (10 s cap) → `log_sink_flush(1000)` → `sceSystemServiceLoadExec("exit", nullptr)`.
5. **Adapt `build-orbit-ps5.sh`** mirroring `PS5LM/scripts/build-app.sh`:
   - Enforce `RADV_PS5_SUBMIT_STATS` check (`build-app.sh:37`).
   - Omit `--gc-sections` on `prospero-lld`.
   - Sign both `eboot.bin` (`0x1D3D154F`) and `eboot-ppr.bin` (`0xEEF51454`).

### Phase 2.2 — Native Minimal Visual Core + Controller Input
*Gate: Phase 2.1 passes FW 14.42 smoke tests and model ladder logs are recorded.*
- Add symbol-isolated `libps5lm_gl.a` (`llvm-objcopy --keep-global-symbols`, `--wrap=sceAgcInit`, `_ZTH23_mesa_glapi_tls_Context` stub).
- Implement `Ps5GlRenderer` (dark `#07090D`, animated cyan `#22D3EE` circular orb reflecting `Idle`/`Thinking`/`Speaking`) and `Ps5InputController` (`hui::ps5::Pad` + `UsbInput`).
- Measure exact memory delta for UI (~`0.35 GiB` expected) and verify `SCREEN=off` toggle.

### Phase 2.3 — Model Ladder & `LoadExec` Switching
- Implement `model.txt` + `LoadExec("/app0/eboot.bin", nullptr)` switcher.
- Benchmark `Qwen3.5-0.8B`, `2B`, `4B`, `9B` (text-only) on FW 14.42.

### Subsequent Phases (Unchanged Macro Roadmap)
- **Phase 4:** Full expandable chat panel, game notes/checklists, virtual keyboard, settings UI.
- **Phase 5:** Authenticated LAN gateway (`orbit-server` + `make_api_key()`) & phone/laptop `orbit-client`.
- **Phase 6:** Screenshot vision (`mmproj` + `kVisionUbatch=256` + `kVisionImageCap=1280`).
- **Phase 7:** Phone voice loop + isolated FW 14.42 DualSense speaker/mic hardware probes.
- **Phase 8:** Experimental in-game overlay & live capture R&D.

---

## 3. FW 14.42 Hardware Measurement & Logging Checklist

Save `app.log` and `llama.log` after every test tier and record exact values (no estimates):

- [ ] Console model (`CFI-XXXX`), firmware string & hex (`sceKernelGetSystemSwVersion`)
- [ ] Jailbreak / HEN / `ShadowMountPlus` / `elfldr` versions and `/data` vs `/download0` storage result
- [ ] `memory at start`: direct pool total, free, largest block; flexible total & free; CPU heap mapped/in-use/segments
- [ ] `ggml` device name, Vulkan version, reported free/total GiB
- [ ] `Qwen3.5-0.8B-Q4_K_M`: load ms, TTFT ms, prompt `tok/s`, gen `tok/s`, free memory when ready & after 10 turns
- [ ] `Qwen3.5-2B-Q4_K_M`: same metrics
- [ ] `Qwen3.5-4B-Q4_K_M`: same metrics
- [ ] `Qwen3.5-9B-Q4_K_M`: same metrics (or exact OOM/failure line)
- [ ] `LoadExec("/app0/eboot.bin", nullptr)` restart: confirm direct-memory free returns to baseline
- [ ] `LoadExec("exit", nullptr)`: confirm clean return to PS5 Home without crash dialog
- [ ] Any `klog` panic/warning lines if failure occurs (`klogsrv` port `3232` / `etaHEN` `9081`)

---

## 4. Risk Mitigation & Rollback Strategy

| Risk | Likelihood | Mitigation / Rollback |
| :--- | :---: | :--- |
| **RADV crashes / `VK_ERROR_DEVICE_LOST` on FW 14.42** | Medium–High | Keep `-ngl 0` CPU-only fallback flag in POC `env.txt`; test `0.8B` first before larger models; capture `klog` immediately. |
| **Missing `/data` access on FW 14.42 HEN** | Medium | PS5LM's `open_data()` already falls back gracefully to `/download0/ORBIT` (16 GiB via `downloadDataSize`). |
| **Direct memory shortage with `9B` + UI** | Low–Medium | Fall back to `SCREEN=off` (~350 MiB saved), `q4_0` KV cache, or `Qwen3.5-4B-Q4_K_M` tier. |
| **Upstream `ps5-homebrew-ui` / `ps5-opengl` mirror disappears** | Medium | Archive fetched tarballs privately immediately after cloning on build host. |
| **Mesa / `ps5-opengl` symbol collision** | Solved by design | Reuse `build-app.sh:174-193` `--keep-global-symbols` & `--wrap=sceAgcInit` verbatim. |
| **ORBIT Core regression during PS5 port** | Low | Keep `orbit-ps5` core pure C++17 and run `make -C orbit-ps5 all && ./orbit-ps5/build/orbit_tests` after every core edit. |
