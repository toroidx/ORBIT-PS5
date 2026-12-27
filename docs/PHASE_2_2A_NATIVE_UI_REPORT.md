# Phase 2.2A Report — Native ORBIT Interface Foundation

**Baseline commit:** `597ee27c2e03fecaed131be2037a55b9426dbf3e` (Target A stock PS5LM passed, Target B ORBIT integrated-core passed, desktop tests & native cross-build passed)  
**Target console:** PS5 Digital Edition · Firmware **14.42** (`UNVERIFIED / REQUIRES HARDWARE TEST`)  
**Scope:** Transform the forked PS5LM `Dashboard` into ORBIT's unified native PS5 application shell while preserving `OrbitApp`, the portable C++17 `orbit-ps5` core, `Ps5PlatformBridge`, `llama-server-impl`, all 75 PS5LM patches, Target A, and untouched original ZIP backups.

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

- **Supported today (code-level):** Full DualSense navigation (D-pad/left stick, Cross, Circle, Square, Triangle, L1/R1, L2/R2), DualSense on-screen keyboard via `hui::ui::InputPrompt`, USB keyboard typing, and USB mouse hover/click/wheel.
- **Not claimed / Not implemented:**
  - No retail-game overlay or live framebuffer capture.
  - No DualSense speaker or microphone hardware access.
  - No browser-based UI substitute.
  - **No FW 14.42 hardware testing has been executed.**
  - **Local container lacks `clang`/`prospero-lld`/`ps5-homebrew-ui` headers:** `dashboard.cpp` and `main.cpp` require a GitHub Actions cross-build run (`.github/workflows/orbit-ps5-crossbuild.yml`) to verify final Target B linking.

---

## 6. Verification Results (Local Host Container)

- `make -C orbit-ps5 clean && make -C orbit-ps5 all && ./orbit-ps5/build/orbit_tests`: **PASSED (11/11 groups, 0 warnings)**
- `bash scripts/test-orbit-app-host.sh`: **PASSED (0 warnings)**
  - `orbit_app_ps5_host_test`: **8/8 passed**
  - `orbit_ui_host_test`: **5/5 passed** (honest `derive_runtime_status()` states, tone helpers & `OFFLINE` badge, `set_tone()` roundtrip, `forget_memory()` persistence, live mid-stream `ui_snapshot().streaming_text` observation)
  - C++20 `-Wall -Wextra -Wpedantic -fsyntax-only` check on `orbit_ui_state.hpp`: **0 warnings**
- `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh`: **PASSED**
- `bash scripts/test-crossbuild-logging.sh`: **PASSED (8/8 checks)**
- Untouched backups verified: `PS5LM.zip` (`15,637,270` bytes), `orbit-dec-27-2026-5-19-38-am (1).zip` (`339,470` bytes), `GGUF_FILES=0`.

---

## 7. Remaining Work Before PS5 FW 14.42 Hardware Testing

1. ~~Run GitHub Actions `.github/workflows/orbit-ps5-crossbuild.yml` on `main` to confirm Target A (`PPSA99575`) and updated Target B (`PPSA94700` with Phase 2.2A native UI) compile and pass ELF/FSELF inspection cleanly.~~ *(**PASSED** in Run #6 `52134211606`, commit `4d505959d15ccf0311cba0f6422bdc7d9642c08a`; pre-hardware deployment audit tracked in `docs/PHASE_2_2B_DEPLOYMENT_READINESS.md`.)*
2. Optionally run `scripts/preview-app-ui.sh` on a Linux host with Mesa surfaceless EGL + populated `ps5-homebrew-ui` submodule to visually inspect rendered 1920×1080 PNG screenshots of all 7 pages before console deployment.
3. Execute the **no-model** FW 14.42 first-launch checklist in `ps5/FIRST_LAUNCH_CHECKLIST.md` before copying any Qwen GGUF model or running the full checklist in `docs/BUILD_STATUS.md`.
