# Phase 2.6E — UI Simplification & Controller UX Report

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Version (unchanged):** `ORBIT_VERSION "0.2.3"` · `contentVersion "01.002.003"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target:** PS5 Digital Edition · Firmware **14.42**  
**Scope:** Simplify the native UI before Phase 2.7 (Voice & Audio). No Phase 2.7 work, no voice features, no inference/provider/memory/knowledge architecture changes, no version bumps.

---

## 1. Navigation Map: Old (8 Tabs) → New (4 Tabs)

The bottom dock now exposes exactly **4 primary tabs** (`orbit::ps5::ui_state::kPrimaryTabCount = 4`):

| # | Old 8-Tab Dock | New 4-Tab Dock | Relocated Features & Entry Points |
| :-: | :--- | :--- | :--- |
| 0 | `Home` | **`Home`** | Concise hub: active game, observation status, saved knowledge, personality, and 4 quick tiles (`Chat`, `Models`, `Memory`, `Game Library`) plus Square observation toggle |
| 1 | `Chat` | **`Chat`** | Conversation + **`Memory`** sub-view (`ChatSubView::Memory`, opened via Triangle in Chat or the Home `Memory` tile; Circle unwinds back to Conversation) |
| 2 | `Models` | **`Models`** | 5-item rail: `Local`, `Suggested`, `Search`, `Downloads`, **`Game Library`** (`ModelsSection::GameLibrary`, containing Games + Inbox) |
| 3 | `Library` | *(moved)* | Relocated under **`Models → Game Library`** (also reachable directly from Home `Game Library` tile) |
| 4 | `Memory` | *(moved)* | Relocated under **`Chat → Memory`** (also reachable directly from Home `Memory` tile) |
| 5 | `Settings` | **`Settings`** | Reorganized into **6 categories** (`General`, `Observation`, `Model`, `Storage`, `Connectivity`, `Advanced`) |
| 6 | `Console` | *(moved)* | Relocated under **`Settings → Advanced → Console monitor`** (`SettingsSubView::ConsoleMonitor`) |
| 7 | `API` | *(moved)* | Relocated under **`Settings → Connectivity → API reference`** (`SettingsSubView::ApiReference`) |

`Diagnostics & Logs` lives under **`Settings → Advanced → Diagnostics & logs`** (`SettingsSubView::Diagnostics`), alongside `Debug report`, `Logits API`, and the read-only exit hint (`2x Circle on Home`).

---

## 2. Navigation Sounds Removed

- `Settings::sounds` now defaults to **`false`** (`SoundPolicy::default_sounds_enabled() == false`).
- `SoundPolicy::allow_navigation_cue()` always returns **`false`**.
- `main.cpp` lazily initializes audio output/sounds only when `models.settings.sounds` is explicitly enabled (`bool audio_ready = false;`).
- Removed **all** navigation `feedback.play(Cue::...)` calls from `dashboard.cpp` (focus, select, tab, back, toggle, modal open/close, error, type, launch).
- Exactly **2** `feedback.play(...)` calls remain in `dashboard.cpp`: `Cue::notify` (server became ready) and `Cue::complete` (download finished), both strictly gated by `orbit_ui::SoundPolicy::allow_event_cue(settings_.sounds)`.
- **Bundled `.wav` assets retained on disk:** `scripts/verify-orbit-artifact.sh` explicitly asserts the presence of all 12 `.wav` files and `NOTICE.txt` under `assets/audio/sfx/glass/`. Keeping the files intact preserves artifact packaging verification while runtime UI cues remain silent.

---

## 3. Custom Keyboard Removal & Native PS5 IME SDK Status

- Removed ORBIT's custom on-screen keyboard styling and input overrides from `dashboard.cpp`:
  - Removed custom `prompt_.keyboard.style.*` overrides and binding glyphs.
  - Removed custom Turkish character row injection.
  - Removed `prompt_.keyboard.set_length(...)` syncing.
  - Removed the mouse key-grid `prompt_.keyboard.key_rect(...)` hit-testing loop in `handle_pointer()`.
  - Updated helper text to `"Type on your USB keyboard  ·  Enter to send  ·  Esc to cancel"`.
- Added strict UTF-8 & length validation (`is_valid_utf8()`, `utf8_codepoint_count()`, `validate_text_entry()`) and single-instance ownership tracking (`KeyboardHostState`, preventing duplicate concurrent prompts and guarding Circle input ownership) in `orbit_ui_state.hpp`.
- **Strict SDK honesty — native `SceIme` / `SceImeDialog` unavailable in workspace:**
  - Full repository search across `source/ps5lm/`, `scripts/`, and `orbit-ps5/` confirmed **zero** references to `SceIme`, `ImeDialog`, `ime_dialog`, `libSceIme`, `sceIme`, or `SceCommonDialog`.
  - `third_party/ps5-homebrew-ui` and `ps5-payload-sdk` are fetched only in CI and are not present in this workspace.
  - Accordingly, **no unverified `SceIme` symbols, structs, constants, or link flags were invented**. `KeyboardBackendStatus::NativeImeApiUnavailableInWorkspace` documents this state explicitly, and the existing `hui::ui::InputPrompt` shell remains the fallback modal/USB keyboard input path until verified SDK headers are audited in a PS5 toolchain environment.

---

## 4. Circle-Button Back Navigation & Double-Press Exit

Implemented via deterministic `CircleBackController` in `orbit_ui_state.hpp` (default double-press window: **350 ms**, configurable via `set_window_ms()`):

- **Keyboard owns input (`prompt_.is_open()` or `keyboard_host_.owns_circle_input()`):** Circle cancels the active prompt only; pending double-press state is cleared.
- **Busy state:** Circle is ignored and pending double-press state is cleared.
- **Nested context (modal, dialog, picker, detail, secondary view, or list focus):** Single Circle press unwinds one level (`BackToParent`).
- **Top-level non-Home tab (`Chat`, `Models`, `Settings`):** First Circle press arms the 350 ms window; second press within window jumps to **`Home`** (`GoHome`). Second press after expiry re-arms safely.
- **Top-level `Home` tab:** Single Circle press performs **no destructive action** (arms window only); double press within 350 ms opens the **`Exit ORBIT?`** confirmation dialog (`RequestExit`, buttons: Circle `Stay` / Cross `Exit ORBIT`, with matching pointer hit-testing).
- **Focus / tab / action changes:** `go_to()`, opening a prompt, entering secondary views, `tick()`, and non-Circle nav/action buttons call `clear_pending()` so accidental double-presses cannot fire.
- **Safe exit execution (`main.cpp`):** Confirming `Exit ORBIT?` emits `Dashboard::Request::exit_app`, shows `"Closing ORBIT"`, schedules `exit_at = n + 3`, then executes `models.stop()`, `g_orbit_app->shutdown()`, `log_sink_flush(1000)`, and `sceSystemServiceLoadExec("exit", nullptr)`.

---

## 5. Pointer Hit-Testing Fixes Completed

- Added `exit_dialog_` pointer hit-testing (`Stay`, `Exit ORBIT`, and click-outside to dismiss) matching `draw_exit_dialog()`.
- Guarded `kModelsPage` row hit-testing when `section_ == kGameLibrary && in_list_` so `draw_library()` does not receive model-list clicks, and wired clicking the `Game Library` rail item to refresh inbox/games.
- Restored the **Settings category rail** click loop inside `if (page_ == kSettingsPage)` so all 6 categories are clickable with a mouse pointer.
- Removed unused `prev`/`cur` locals and inverted empty `if` blocks left after stripping navigation `feedback.play(...)` calls to keep `-Werror` clean.

---

## 6. Verification Results (Honest 5-Tier Breakdown)

### Tier 1 — Host Tests & Static Checks (**PASS locally**)
- **New:** `orbit-ps5/tests/phase_2_6e_ui_tests.cpp` (wired into `scripts/test-orbit-app-host.sh`): **PASS** under `-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`. Covers 4-tab layout, secondary views, `SoundPolicy`, `CircleBackController` (nested back, 350 ms boundary, expiry, tab switch, keyboard/busy guards, Home exit confirm, configurable window), UTF-8 validation (Turkish + emoji + malformed sequences + surrogates), and `KeyboardHostState` lifecycle.
- **Full `orbit-ps5/Makefile` regression suite:** **13/13 suites PASS** under `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`.
- **PS5 host suites (`orbit_app_ps5_host_test`, `orbit_ui_host_test`, `game_library_tests`, `memory_cutover_tests`, `memory_ui_tests`):** **5/5 suites PASS** under `-D_FORTIFY_SOURCE=3 -Werror` (**19/19 total host suites passing**).
- **Header syntax checks (`-fsyntax-only -Wall -Wextra -Wpedantic -Werror`):** `orbit_ui_state.hpp` (C++17 & C++20), `orbit_app.hpp` (C++17 & C++20), `settings.hpp` (C++20): **OK**.
- **Version, artifact, & script checks:** `scripts/test-version-consistency.sh` **OK** (`0.2.3` / `01.002.003` / `PPSA94700`), `scripts/test-verify-orbit-artifact.sh` **9/9 PASS**, `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` **OK**, `PATCH_COUNT=75`, `GGUF_COUNT=0`.
- **Source hygiene checks on `dashboard.{hpp,cpp}` & `main.cpp`:** Brace/paren balance `0/0` with zero errors; zero stale symbols (`prompt_.keyboard`, `kLibraryPage`, `kMemoryPage`, `kConsolePage`, `kApiPage`, `kDiagnostics`); exactly 2 `feedback.play` calls (`Cue::notify`, `Cue::complete`).
- **Not runnable locally:** `settings_test.cpp` (requires `json.hpp` from CI-only submodule) and `dashboard.cpp` / `main.cpp` (require `ps5-homebrew-ui` + PS5 SDK headers).

### Tier 2 — PS5 Cross-Build (**PENDING CI rerun**)
- `dashboard.cpp`, `dashboard.hpp`, and `main.cpp` have **not** been cross-compiled against `ps5-homebrew-ui` / `ps5-payload-sdk` in this container. A GitHub Actions cross-build run is required before claiming PS5 build verification.

### Tiers 3–5 — Actual PS5 FW 14.42 Hardware (**NOT YET VERIFIED**)
- The simplified 4-tab layout, silenced navigation cues, fallback keyboard prompt behavior, native PS5 `SceIme` integration (not yet available), double-press Circle **Exit ORBIT?** confirmation & `sceSystemServiceLoadExec("exit", nullptr)` behavior, model loading/`mmproj`/multimodal inference, and retail-game coexistence are **NOT YET VERIFIED** on PS5 FW 14.42 hardware.
