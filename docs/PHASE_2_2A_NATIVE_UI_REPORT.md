# Phase 2.2A Report — Native ORBIT Interface Foundation

**Baseline commit:** `597ee27c2e03fecaed131be2037a55b9426dbf3e` (Target A stock PS5LM passed, Target B ORBIT integrated-core passed, desktop tests & native cross-build passed)  
**Target console:** PS5 Digital Edition · Firmware **14.42** (**Launch & Native UI VALIDATED**; model loading/inference & retail-game coexistence **NOT YET VERIFIED**)  
**Scope:** Transform the forked PS5LM `Dashboard` into ORBIT's unified native PS5 application shell while preserving `OrbitApp`, the portable C++17 `orbit-ps5` core, `Ps5PlatformBridge`, `llama-server-impl`, all 75 PS5LM patches, Target A, and untouched original ZIP backups.

---

## 0. Real-Hardware Validation Milestone (PS5 FW 14.42)

Following GitHub Actions **Run #6 (`52134211606`, commit `4d505959d15ccf0311cba0f6422bdc7d9642c08a`)**, the Target B artifact (`PPSA94700`) was installed and launched on actual PS5 hardware (FW **14.42**). User-verified items:

- [x] ORBIT launches cleanly from the PS5 Home screen.
- [x] Native ORBIT dashboard renders properly at 1920×1080.
- [x] All 7 pages open: **Home, Chat, Models, Memory, Settings, Console, API**.
- [x] DualSense navigation works across tabs and controls.
- [x] Offline fallback responds cleanly in Chat when no model is loaded.
- [x] **Models** page displays its Suggested catalogue (including `Qwen 3.8 27B`).
- [x] **Console** page displays available system metrics.
- [x] **API** page displays network endpoint and OpenAI API documentation.

**Explicitly NOT yet verified on FW 14.42:**
- [ ] Model downloading/loading and GPU inference via RADV/Vulkan.
- [ ] Retail-game coexistence or in-game overlay.

---

## 1. Native UI Framework Audit

Because `source/ps5lm/PS5LM-main/third_party/ps5-homebrew-ui/` is fetched during CI rather than bundled locally, all UI work strictly uses APIs verified verbatim from `dashboard.hpp`, `dashboard.cpp`, `display.cpp`, `usb_input.hpp`, and `main.cpp`.

### Rendering & Lifecycle
- **Display:** 1920×1080 EGL / OpenGL 4.6 Core Profile via symbol-isolated `ps5-opengl` (`libps5lm_gl.a`), `eglSwapInterval(1)` (60 Hz vsync).
- **Renderer:** `hui::gfx::Renderer` (`init`, `begin`, `backdrop`, `draw`, `glass`, `present`).
- **Fonts:** `manrope-500` (regular), `manrope-600` (semibold), `manrope-200` (display), `dejavu-sans-mono` (mono/logs/endpoints) loaded from `/app0/assets/fonts/`.
- **Verified primitives:** `hui::gfx::DrawList` (`rounded_rect`, `bordered_rect`, `line`, `circle`, `ring`, `shadow`, `polygon`, `push_transform`/`pop_transform`, `push_opacity`/`pop_opacity`), `hui::tween::Spring`/`cubic_out`/`clamp01`, `hui::ui::text`, `hui::ui::draw_hints`, `hui::ui::InputPrompt`, `hui::ui::Feedback`.
- **Input:** DualSense (`hui::ps5::Pad` + `hui::InputTracker`) merged with USB keyboard, mouse, and HDMI-CEC (`ps5lm::UsbInput`). `hui::ui::InputPrompt` provides both a DualSense on-screen keyboard and live USB keyboard typing.

### Reusable vs. Replaced Components
- **Reused verbatim:** `Display`, `hui::gfx::Renderer`, `Fonts`, `UsbInput`, `Pad`, `InputTracker`, `Mixer`/`AudioOut`/`SoundBank`, `ui::InputPrompt`, `ui::draw_hints`, Models/Downloads/Console/API/Diagnostics/Storage/Report logic, `OrbitApp`, `Ps5PlatformBridge`, `llama-server-impl`.
- **Replaced / Extended:** Theme palette, wordmark & splash screen, dock ordering (7 tabs), Home layout (animated core emblem + honest status card + 2×2 nav grid), native **Chat** page connected to `OrbitApp`, native **Memory** page connected to `OrbitApp`, and an **ORBIT** category inside **Settings**.

---

## 2. Files Changed

- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp` *(new pure C++17/C++20 header, zero `hui::*` dependencies)*
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp`
- `source/ps5lm/PS5LM-main/scripts/build-app.sh` *(added `-I "$orbit_core/src"` only for `dashboard.cpp`)*
- `orbit-ps5/tests/orbit_ui_host_test.cpp` *(new Phase 2.2A host test suite)*
- `scripts/test-orbit-app-host.sh` *(runs `orbit_ui_host_test` + C++20 syntax check on `orbit_ui_state.hpp`)*
- `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`, `docs/PHASE_2_2A_NATIVE_UI_REPORT.md`

---

## 3. ORBIT Visual Identity & Navigation

- **Palette (`orbit_ui_state.hpp`):** Obsidian background `#07090D`, surface `#0D1118`, raised focus `#151D2B`, hairline `#222E42`, primary ink `#E6EDF5`, secondary `#8A98AC`, muted `#5A677A`, cyan `#22D3EE`, blue `#3B82F6`, green `#34D399`, amber `#FBBF24`, red `#EF4444`.
- **Core Emblem (`draw_orbit_core`):** Concentric rings with three orbiting nodes and subtle pulsing glow driven by `clock_`. Motion and accent reflect real `RuntimeSeverity` (`ok`, `active`, `loading`, `offline`, `error`).
- **Branding:** Replaced `"PS5LM"` header and busy splash with the ORBIT core ring emblem and `"ORBIT"` wordmark.
- **Dock (7 tabs, `kDockPitch = 132.0f`, safely clear of right-aligned action hints):**
  1. **Home (0):** Core orb, honest `RuntimeStatusView`, active model/ctx/size, loopback endpoint, tone preset, memory count, generation speed, loading bar / error strip, 2×2 focusable cards (**Chat, Models, Memory, Settings**), and latest activity preview.
  2. **Chat (1):** Conversation history backed directly by `OrbitApp::ui_snapshot().visible_messages`, live streaming assistant reply bubble (`active_prompt` + `streaming_text` + pulsing dot while `busy == true`), explicit amber **`OFFLINE`** badge on fallback messages, error banner, D-pad scrolling, Cross/Triangle input prompt, and Square quick prompt.
  3. **Models (2):** Existing local/suggested/search/downloads model manager rethemed to ORBIT colors.
  4. **Memory (3):** Saved persistent memories from `FileMemoryStore` (`category`, pinned cyan dot, text), Cross/Triangle to add (`Request::orbit_remember`), two-press Square confirm to delete (`Request::orbit_forget`).
  5. **Settings (4):** Added **ORBIT** category at top with **Personality tone** picker (`quiet_jarvis`, `tactical_coop`, `lore_archivist`, `concise_coach` → `Request::orbit_tone`), read-only loopback endpoint status, and memory backend summary; preserved all existing categories and Diagnostics logs.
  6. **Console (5):** Existing SoC thermal/power/load charts (2 min / 1 hr via L2/R2).
  7. **API (6):** Existing loopback/LAN OpenAI endpoint documentation.

---

## 4. `OrbitApp` Connections (Single Runtime, Zero Duplication)

- Added copyable `OrbitUiSnapshot` struct and `OrbitApp::ui_snapshot() const` (never blocks on HTTP I/O or `turn_mutex_`).
- Live streaming SSE deltas append into `streaming_text_` inside `ask_sync()`'s `wrapped_delta` callback under `mutex_`, then clear cleanly and append the finalized message once the turn completes.
- Added `OrbitApp::forget_memory(id, error_out)` and `OrbitApp::tone() const`.
- Updated `main.cpp` to push `dash.set_orbit_snapshot(orbit_app.ui_snapshot())` every frame and route `Request::orbit_ask`, `Request::orbit_remember`, `Request::orbit_forget`, and `Request::orbit_tone` directly through `orbit_app`.

---

## 5. Input Capabilities & Known Limitations

- **Supported today:** Full DualSense navigation (D-pad/left stick, Cross, Circle, Square, Triangle, L1/R1, L2/R2), DualSense on-screen keyboard via `hui::ui::InputPrompt`, USB keyboard typing, and USB mouse hover/click/wheel.
- **Not claimed / Not implemented:**
  - No retail-game overlay or live framebuffer capture.
  - No DualSense speaker or microphone hardware access.
  - No browser-based UI substitute.
  - **Model loading/inference and retail-game coexistence on FW 14.42 remain NOT YET VERIFIED.**

---

## 6. Verification Results (Local Host Container)

- `make -C orbit-ps5 clean && make -C orbit-ps5 all && ./orbit-ps5/build/orbit_tests`: **PASSED (11/11 groups, 0 warnings)**
- `bash scripts/test-orbit-app-host.sh`: **PASSED (0 warnings)**
  - `orbit_app_ps5_host_test`: **8/8 passed**
  - `orbit_ui_host_test`: **5/5 passed**
  - C++20 `-Wall -Wextra -Wpedantic -fsyntax-only` check on `orbit_ui_state.hpp`: **0 warnings**
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **PASSED**
- `bash scripts/test-crossbuild-logging.sh`: **PASSED (8/8 checks)**
- Untouched backups verified: `PS5LM.zip`, `orbit-dec-27-2026-5-19-38-am (1).zip`, `GGUF_FILES=0`.

---

## 7. Next Hardware Gates

1. Proceed to Phase 2.3 (`docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md`): rerun GitHub Actions with the new Resource Manager, then run ascending FW 14.42 model-loading benchmarks (`0.8B` → `9B` → `27B`).
2. Test `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` recovery and confirm `/data/ORBIT/` survives updates (`docs/RELEASE_AND_UPDATES.md`).
