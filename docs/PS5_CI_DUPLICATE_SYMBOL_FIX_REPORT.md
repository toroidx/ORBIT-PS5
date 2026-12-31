# ORBIT — PS5 CI Duplicate Symbol Fix Report (`stbi_zlib_decode_buffer`)

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Identity (unchanged):** `ORBIT_VERSION 0.2.3` · `contentVersion 01.002.003` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Status:** **PS5 Cross-Build PASSED in GitHub Actions Run #16 (`236b97b`, `20m 31s`, 2 artifacts)** · Host-verified (**18/18 suites · 180/180 checks · 0 warnings `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Werror`** + mock `libmtmd.a` symbol-isolation link test) · **Desktop Regression CI rerun pending** after fixing `-Werror=unused-result` on `std::system()` in 8 host test files (and `::symlink()` in `game_library_tests.cpp`)

---

## 1. Linker Diagnostic Investigated

From the attached CI failure screenshot (Target B `PPSA94700` build, `2026-12-28 16:50`):

```text
>>> mtmd-helper.cpp.o:
(.text.stbi_zlib_decode_malloc_guesssize_headerflag+0x0) in archive .../build/app-ps5/llama/tools/mtmd/libmtmd.a
ld.lld: error: duplicate symbol: stbi_zlib_decode_buffer
>>> defined at visual_input.cpp
>>> .../build/app-ps5/obj/orbit/core_visual_input.cpp.o:(stbi_zlib_decode_buffer)
>>> defined at mtmd-helper.cpp
>>> mtmd-helper.cpp.o:(.text.stbi_zlib_decode_buffer+0x0) in archive .../build/app-ps5/llama/tools/mtmd/libmtmd.a
```

Failed at `scripts/build-orbit-ps5.sh` line 131 (`bash "$FOUNDATION/scripts/build-app.sh"`).

---

## 2. Root Cause & Symbol Ownership

1. **Canonical global owner:** Upstream pinned `llama.cpp` (`d2bceda3d`) compiles `tools/mtmd/mtmd-helper.cpp` with `STB_IMAGE_IMPLEMENTATION` without `STB_IMAGE_STATIC`, so `libmtmd.a(mtmd-helper.cpp.o)` exports global `stbi_*` symbols (including `stbi_zlib_decode_buffer` and `stbi_zlib_decode_malloc_guesssize_headerflag`).
2. **Duplicate source in earlier CI build:** `source/ps5lm/PS5LM-main/scripts/build-app.sh` compiles `orbit-ps5/src/core/visual_input.cpp` with `-DORBIT_HAVE_STB_IMAGE -I "$llama/vendor/stb"` whenever `$llama/vendor/stb/stb_image.h` is present. When `visual_input.cpp` did not enforce internal (`static`) linkage on `stb_image.h`, `core_visual_input.cpp.o` also exported global `stbi_*` symbols, colliding directly with `libmtmd.a(mtmd-helper.cpp.o)`.
3. **Repository audit on current `main`:**
   - Searched all of `orbit-ps5/`, `scripts/`, `source/ps5lm/PS5LM-main/scripts/`, `source/ps5lm/PS5LM-main/ps5/`, and `source/ps5lm/PS5LM-main/patches/`: `orbit-ps5/src/core/visual_input.cpp` is the **only** ORBIT source file that includes `stb_image.h` or defines `STB_IMAGE_IMPLEMENTATION`.
   - Current `main` already contained `#define STB_IMAGE_STATIC` in `visual_input.cpp` and an `llvm-nm` guard in `build-app.sh`, which `docs/PHASE_2_5A_GAME_KNOWLEDGE_ARCHITECTURE_REPORT.md` noted had unblocked the Phase 2.4D CI cross-build.
4. **Remaining hardening gaps found during audit:**
   - `visual_input.cpp` defined `STB_IMAGE_STATIC` unconditionally (risking macro redefinition if passed via compiler flags) and did not force `#undef STBIDEF` / `#define STBIDEF static` before `#include "stb_image.h"`.
   - `build-app.sh` did not pass `-DSTB_IMAGE_STATIC` explicitly in `orbit_vis_flags`, and its guard (`if [ ... ] && "$sdk/bin/llvm-nm" ... | grep -qE '[[:space:]]stbi_'`) had two issues under `set -euo pipefail`: (a) a non-zero exit from `llvm-nm` would short-circuit `&&` and **silently skip** the check, and (b) `grep -qE` hid the exact leaking symbol names from CI logs.

No broad linker flags (such as `--allow-multiple-definition`) were added, and neither visual input nor `libmtmd.a` was disabled.

---

## 3. Exact Minimal Fix

### `orbit-ps5/src/core/visual_input.cpp`
- Documented `libmtmd.a(mtmd-helper.cpp.o)` as the global owner of `stbi_*` symbols.
- Guarded `STB_IMAGE_STATIC` and `STB_IMAGE_IMPLEMENTATION` with `#ifndef`, and explicitly set:
  ```cpp
  #ifndef STB_IMAGE_STATIC
  #define STB_IMAGE_STATIC
  #endif
  #undef STBIDEF
  #define STBIDEF static
  #ifndef STB_IMAGE_IMPLEMENTATION
  #define STB_IMAGE_IMPLEMENTATION
  #endif
  ```
  before `#define STBI_NO_STDIO`, `#define STBI_ONLY_JPEG`, `#define STBI_ONLY_PNG`, and `#include "stb_image.h"`.

### `source/ps5lm/PS5LM-main/scripts/build-app.sh`
- Passed `-DSTB_IMAGE_STATIC` explicitly alongside `-DORBIT_HAVE_STB_IMAGE -I "$llama/vendor/stb"` in `orbit_vis_flags`.
- Captured `stbi_nm_out="$("$sdk/bin/llvm-nm" --defined-only -g "$out_o")"` so an `llvm-nm` failure aborts immediately instead of silently skipping the check, matched `[[:space:]]_?stbi_`, and printed every offending symbol to `stderr` before exiting `2`.

---

## 4. Host Verification Results

### A. Symbol Inspection & Mock `libmtmd.a` Link Test (PASS)
Using a temporary mock `stb_image.h` + `mtmd-helper.cpp` → `libmtmd.a` in `/tmp/` (deleted after test):
- Mock `libmtmd.a` exported global `T` symbols: `stbi_failure_reason`, `stbi_image_free`, `stbi_load_from_memory`, `stbi_zlib_decode_buffer`, `stbi_zlib_decode_malloc_guesssize_headerflag`.
- Compiling `orbit-ps5/src/core/visual_input.cpp` with `-std=c++17 -O2 -ffunction-sections -fdata-sections -Wall -Wextra -Wpedantic -Werror -Wno-unused-function -DORBIT_HAVE_STB_IMAGE -DSTB_IMAGE_STATIC` (and even hostile `-DSTBIDEF=extern`) produced **0 global `stbi_*` symbols** in `core_visual_input.cpp.o`.
- The `nm --defined-only -g ... | grep -E '[[:space:]]_?stbi_'` guard correctly detected the leaking symbols on mock `mtmd-helper.cpp.o`.
- Final link against `resource_manager.o` and mock `libmtmd.a` succeeded with exit code `0` and **no** duplicate-symbol linker workaround flags.
- Note: Host `visual_input.o` built without `ORBIT_HAVE_STB_IMAGE` also has **0** global and **0** local `stbi_*` symbols.

### B. Full Host Build, Syntax & Test Suites (PASS, 0 warnings `-Wall -Wextra -Wpedantic -Werror`)
- C++17 & C++20 `-fsyntax-only` on `core/visual_input.hpp` and `providers/multimodal_adapter.hpp`: **PASS**
- Rebuilt `orbit-ps5/build/src/core/visual_input.o` and relinked all dependent suites: **PASS**
- `visual_input_tests`: **6/6 PASS**
- `observation_controller_tests`: **6/6 PASS**
- `multimodal_adapter_tests`: **10/10 PASS**
- `knowledge_inference_integration_tests`: **6/6 PASS**
- `memory_retrieval_tests`: **6/6 PASS**
- `episodic_lifecycle_tests`: **16/16 PASS**
- `episodic_consolidation_tests`: **19/19 PASS**
- `orbit_tests`: **11/11 PASS**
- `resource_manager_tests`: **8/8 PASS**
- `knowledge_store_tests`: **9/9 PASS**
- `knowledge_retriever_tests`: **6/6 PASS**
- `knowledge_importer_tests`: **6/6 PASS**
- `memory_store_v2_tests`: **6/6 PASS**
- `orbit_app_ps5_host_test`: **11/11 PASS**
- `orbit_ui_host_test`: **8/8 PASS**
- `game_library_tests`: **16/16 PASS**
- `memory_cutover_tests`: **6/6 PASS**
- `memory_ui_tests`: **24/24 PASS**
- **Total:** **18/18 suites · 180/180 checks PASS**
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **OK**
- `scripts/test-version-consistency.sh`: **OK** (`0.2.3` / `01.002.003` / `PPSA94700`)
- `scripts/test-verify-orbit-artifact.sh`: **PASS** (`All 9 verify-orbit-artifact.sh self-tests passed!`)

### C. Invariants Preserved
- `ORBIT_VERSION 0.2.3`, `contentVersion 01.002.003`, `PPSA94700`, Content ID unchanged
- Target A (`PPSA99575`) untouched
- `PATCH_COUNT=75`, `GGUF_COUNT=0`
- Persistent memory architecture and Memory UI untouched

---

## 5. CI Verification Results & Remaining Pending Checks

- **GitHub Actions Run #16 (`236b97b`, `main`):**
  - **`PS5 Cross-Build (Stock PS5LM Baseline + ORBIT Foundation)`:** **PASSED** in `20m 31s` (2 artifacts uploaded). This confirms Target A (`PPSA99575`) and Target B (`PPSA94700`) cross-compiled and linked with `libmtmd.a` without the `stbi_zlib_decode_buffer` duplicate-symbol error.
  - **`ORBIT C++17 Desktop Regression Tests`:** **FAILED** after `1m 7s` (`Build and run orbit-ps5 tests`, `59s`, exit code `2`) on `ubuntu-24.04` due to `-Werror=unused-result` on `(void)std::system(cmd.c_str())` in `orbit-ps5/tests/episodic_lifecycle_tests.cpp:66` (`make: *** [Makefile:75: test] Error 1`).
- **Local Desktop Regression Fix (applied, CI rerun pending):**
  - Replaced `(void)std::system("rm -rf ...")` with `std::error_code ec; std::filesystem::remove_all(dir, ec);` across all 8 affected test files (`episodic_lifecycle_tests.cpp`, `memory_ui_tests.cpp`, `memory_cutover_tests.cpp`, `memory_retrieval_tests.cpp`, `game_library_tests.cpp`, `visual_input_tests.cpp`, `orbit_ui_host_test.cpp`, `orbit_app_ps5_host_test.cpp`), matching the existing repository convention.
  - Changed `(void)::symlink(...)` to `assert(::symlink(...) == 0)` in `game_library_tests.cpp`.
  - Verified all **18/18** host test suites (`make -C orbit-ps5 all` + remaining 5 PS5 host suites) pass cleanly under `-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`, along with `scripts/test-version-consistency.sh` and `scripts/test-verify-orbit-artifact.sh` (`9/9`).
- **Remaining:** Push and rerun GitHub Actions to confirm `ORBIT C++17 Desktop Regression Tests` turns green alongside `PS5 Cross-Build`. PS5 FW 14.42 hardware runtime testing for Phase 2.5B–2.5F and Phase 2.6B–2.6D.4 remains **NOT YET VERIFIED**. No push to GitHub or PS5 deployment was performed here.
