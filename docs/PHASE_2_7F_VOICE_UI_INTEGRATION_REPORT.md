# ORBIT Phase 2.7F — Voice UI & Push-to-Talk Integration Report

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Version:** `ORBIT_VERSION "0.2.4"` · `contentVersion "01.002.004"` *(unchanged)*  
**Identity:** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01` · Target A `PPSA99575` *(untouched)*  
**Target Console:** PS5 Digital Edition, Firmware **14.42**  
**Status:** **COMPLETE locally (portable core + host integration verified, 24/24 suites)** · **PS5 CI cross-build & FW 14.42 hardware validation pending**

---

## 1. Scope & Honesty Constraints

Phase 2.7F integrates the existing portable voice components from Phases 2.7C–2.7E (`VoiceCore`, `WhisperTranscriber`, `FliteTtsEngine`, `IAudioInput`, `IAudioOutput`, `ResourceManager`) into `OrbitApp` and the native Chat UI without inventing unsupported PS5 hardware capabilities:

- **No fake microphone or speaker support:** `Ps5AudioInput::is_supported()` and `Ps5AudioOutput::is_supported()` remain **`false`**. Pressing Push-to-Talk on the PS5 build honestly transitions to `Unsupported` (`"PS5 microphone input unsupported (AudioIn unavailable)"`).
- **No always-on capture or auto-start:** Capture starts only on an explicit user Push-to-Talk action and rejects duplicate sessions.
- **No auto-submit:** Transcribed text always lands in `ReviewTranscription` where the user can edit, discard, or explicitly submit into `OrbitApp::submit_ask_async()`.
- **Opt-in TTS only:** Voice output defaults to **OFF (`false`)**. When enabled with an unavailable output adapter or unbuilt/unloaded Flite engine, ORBIT skips synthesis without initializing the engine or breaking manual text chat.
- **Zero raw PCM disk persistence & zero bundled models:** Transient utterances are wiped via volatile `secure_zero_pcm16()` immediately after transcription; `0` `.gguf` / `ggml-*.bin` models are bundled.
- **Layout & navigation preserved:** Keeps the 4 primary tabs (`Home`, `Chat`, `Models`, `Settings`), Circle/back + Home navigation, all **75** PS5LM patches, all **12** bundled `.wav` SFX files, and the existing manual text-chat pipeline.
- **Out of scope:** No phone/LAN voice client, no cloud/network speech APIs, no Phase 2.8 work, no version bump.

---

## 2. Architecture & Integration Summary

### 2.1 `VoiceUiController` (`orbit-ps5/src/core/voice_ui_controller.{hpp,cpp}`)
A portable, PS5-header-free C++17 coordinator composing `ResourceManager`, `VoiceCore`, `IAudioTranscriber`, `ITextToSpeech`, `IAudioInput*`, and `IAudioOutput*`:

- **8 explicit UI states (`VoiceUiState`):**
  1. `Idle`
  2. `Listening`
  3. `Processing`
  4. `ReviewTranscription`
  5. `Speaking`
  6. `Cancelled`
  7. `Unsupported`
  8. `Error`
- **PCM-free copyable snapshot (`VoiceUiSnapshot`):** exposes state, detail/error strings, flags (`ptt_active`, `busy`, `has_pending_transcription`, `voice_output_enabled`, `input_supported`, `output_supported`, `stt_available`, `tts_available`, `is_shutdown`), `pending_transcription`, `detected_language`, `last_processing_ms`, `pressure`, and diagnostic counters (`ptt_attempts`, `ptt_unsupported_rejects`, `transcriptions_completed`, `transcriptions_submitted`, `transcriptions_discarded`, `tts_requests`, `tts_skipped_unavailable`, `pressure_interrupts`).
- **Push-to-Talk & overflow safety:** `start_ptt()` rejects duplicate/overlapping sessions, `Critical` pressure, and unsupported `IAudioInput`; resets `VoiceCore` via `voice_core_.reset_session()` if `VoiceCore` was left in `Cancelled`, `Error`, or `ReadyForTranscription` (bug caught and fixed during `voice_ui_tests`!). `release_ptt(async)` rejects overflowed utterances (configurable via `reject_overflowed_utterance = true`) and wipes the `CompletedAudioUtterance` immediately after `transcribe()`.
- **Strict draft validation (`validate_transcription_text()`):** strict RFC 3629 UTF-8, byte cap (`max_transcription_bytes = 2048`), disallowed control-character rejection, non-empty after ASCII trim.
- **TTS opt-in & overlap guard:** `speak_text(async)` skips immediately without lazy engine initialization when voice output is disabled, `IAudioOutput` is missing/unsupported, `ITextToSpeech` is unavailable, or `ResourceManager` is in `Critical` pressure. Prevents overlapping playback and supports cancellation via `stop_speaking()` / `cancel()`.
- **Resource & thread safety:** registers `"voice_ui"` cleanup callback with `alive_` token guard; `Critical` pressure unwinds active PTT/STT/TTS so controls never stay stuck active; worker threads are joined strictly outside `mutex_`; `shutdown()` is idempotent.

### 2.2 `OrbitApp` Integration (`source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}`)
- Owns `voice_core_`, `voice_stt_` (`WhisperTranscriber`), `voice_tts_` (`FliteTtsEngine`), and `voice_ui_` (`VoiceUiController`).
- Initialized in `init()` with zero model loading, zero capture, and TTS OFF.
- Shut down cleanly before `platform_.audio_output().shutdown()` / `platform_.audio_input().shutdown()`.
- Adds `orbit::voice::VoiceUiSnapshot voice;` to `OrbitUiSnapshot`.
- Adds façade methods: `start_voice_ptt`, `release_voice_ptt`, `cancel_voice`, `reset_voice_state`, `edit_voice_transcription`, `submit_voice_transcription` (routes validated draft to existing `submit_ask_async()`), `discard_voice_transcription`, `set_voice_output_enabled`, `is_voice_output_enabled`, `stop_voice_output`, and `voice_snapshot`.
- `ask_sync()` triggers opt-in `voice_ui_->speak_text(..., /*async=*/true)` only after `emit_core_state(Idle)` and only when `result.ok && voice_output_enabled`; TTS failures/skips never affect manual text chat.

### 2.3 UI State Helper & Chat View (`orbit_ui_state.hpp`, `dashboard.{hpp,cpp}`, `main.cpp`)
- Added `VoiceUiTone`, `VoiceStatusView`, `has_voice_nested_context()`, and `derive_voice_status()` in `orbit_ui_state.hpp` (verified under C++20 `-Werror`).
- `dashboard.{hpp,cpp}` adds 9 `Dashboard::Request::Kind` values: `orbit_voice_ptt_start`, `orbit_voice_ptt_release`, `orbit_voice_cancel`, `orbit_voice_reset`, `orbit_voice_edit`, `orbit_voice_submit`, `orbit_voice_discard`, `orbit_voice_tts_toggle`, `orbit_voice_tts_stop`.
- Adds `PromptTarget::voice_review` reusing the existing `prompt_` / `KeyboardHostState` flow (no new keyboard code).
- Renders a compact honest voice status strip and `ReviewTranscription` draft box inside the Chat view footer (zero new tabs) with dynamic pointer hit-rect adjustment.
- **Controller mappings (using strictly verified `hui::InputFrame::is_pressed(Action)`):**
  - `R2` (`Action::jump_next`): Push-to-Talk start (Idle/terminal) or Finish (Listening).
  - `L2` (`Action::jump_prev`): Toggle opt-in TTS On/Off (or stop speaking).
  - In `ReviewTranscription`: `Cross` submits draft, `Square` opens edit prompt, `Circle` discards draft.
  - In `Listening` / `Processing` / `Speaking`: `Circle` cancels/stops locally because `has_nested_context()` returns `true` when `has_voice_nested_context(orbit_.voice)` is `true` — preserving Circle double-press Home/exit everywhere else.
- **Important `ps5-homebrew-ui` submodule limitation:** `third_party/ps5-homebrew-ui` is not checked out locally. Because only `hui::InputFrame::is_pressed(Action)` (edge-triggered) and `hui::ui::InputPrompt::{set_title, field.set_placeholder, ...}` are verified in existing `dashboard.cpp` calls, Push-to-Talk uses edge-triggered press-to-start / press-to-finish (`R2`) instead of unverified `is_down()`/`is_released()` hold events, and `PromptTarget::voice_review` shows the existing transcript in `field.set_placeholder` instead of an unverified `set_text()` method.
- `main.cpp` handles all 9 `orbit_voice_*` request kinds non-blockingly, refreshes `dash.set_orbit_snapshot(orbit_app.ui_snapshot())`, and posts honest notifications on rejection/unsupported states.

---

## 3. Build System & Files Changed

**Added:**
- `orbit-ps5/src/core/voice_ui_controller.hpp`
- `orbit-ps5/src/core/voice_ui_controller.cpp`
- `orbit-ps5/tests/voice_ui_tests.cpp`
- `docs/PHASE_2_7F_VOICE_UI_INTEGRATION_REPORT.md`

**Modified:**
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` & `.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.hpp` & `.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp`
- `orbit-ps5/Makefile`
- `orbit-ps5/CMakeLists.txt`
- `source/ps5lm/PS5LM-main/scripts/build-app.sh`
- `scripts/test-orbit-app-host.sh`
- `docs/BUILD_STATUS.md`
- `docs/ROADMAP.md`

---

## 4. Test & Verification Results

### 4.1 Core & Host Integration Suites (**24/24 PASS**)
Compiled with `-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`:
- `make -C orbit-ps5 ... test`: **16/16** core suites PASS (`orbit_tests`, `resource_manager_tests`, `visual_input_tests`, `observation_controller_tests`, `multimodal_adapter_tests`, `knowledge_store_tests`, `knowledge_retriever_tests`, `knowledge_importer_tests`, `knowledge_inference_integration_tests`, `memory_store_v2_tests`, `memory_retrieval_tests`, `episodic_lifecycle_tests`, `episodic_consolidation_tests`, `voice_core_tests` 8/8, `stt_tests` 8/8, `tts_tests` 5/5).
- Host integration suites (reusing `orbit-ps5/build/src/*.o` under `-Werror -pthread`): **8/8** PASS:
  - `orbit_app_ps5_host_test` (11/11)
  - `orbit_ui_host_test` (8/8)
  - `game_library_tests` (16/16)
  - `memory_cutover_tests` (6/6)
  - `memory_ui_tests` (24/24)
  - `phase_2_6e_ui_tests` (PASS)
  - `audio_probe_tests` (7/7)
  - `voice_ui_tests` (**6/6**):
    1. Initial state & honest unsupported `AudioIn` rejection
    2. PTT lifecycle, duplicate reject, async cancel & overflow
    3. STT empty/fail/unavailable, UTF-8 edit, discard & explicit submit
    4. TTS opt-in, unavailable output, overlap guard & cancel
    5. `Critical` pressure unwinding & idempotent shutdown
    6. `OrbitApp` integration, manual text-chat regression (`offline-fallback`) & `CircleBackController` across all 8 `VoiceUiState` values

### 4.2 Defects Found & Fixed During Verification
1. **`VoiceUiController::start_ptt()` / `reset_to_idle()` terminal-state reset:** `VoiceCore` stays in `Cancelled` / `Error` / `ReadyForTranscription` after cancellation/completion; `VoiceUiController` now calls `voice_core_.reset_session()` before starting a new PTT session or returning to `Idle`, preventing lockout after cancel.
2. **`voice_ui_tests.cpp` fixture alignment:** aligned `elevated_max_capture_ms <= max_capture_ms`, `MemorySnapshot` `MeasuredBytes` fields, and `provider_id == "offline-fallback"` expectation (matching `orbit_app_ps5_host_test.cpp`).

### 4.3 Additional Checks
- **C++20 header syntax check (`-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror`):** PASS (`orbit_ui_state.hpp`, `core/pcm_resampler.hpp`, `core/whisper_transcriber.hpp`, `core/tts_engine.hpp`, `core/voice_ui_controller.hpp`).
- **`scripts/test-version-consistency.sh`:** OK (`orbit_version=0.2.4`, `contentVersion=01.002.004`, `titleId=PPSA94700`).
- **`scripts/test-verify-orbit-artifact.sh`:** **9/9** PASS.
- **Invariants:** `PATCH_COUNT=75`, `GGUF_OR_WHISPER_BIN_COUNT=0`, `SFX_WAV_COUNT=12`, `PS5_HEADERS_IN_PORTABLE_AUDIO_CORE=0`.

---

## 5. Cross-Build Status, Hardware Validation & Blockers

- **PS5 Cross-Build:** **NOT run locally** (`clang`/`prospero-lld`/`cmake`/`ninja`/`ps5-payload-sdk`/`ps5-homebrew-ui`/`whisper.cpp`/`flite` are absent in this container). Last CI PASS was Run #16 (`236b97b`, pre-2.6E `v0.2.3`). **CI rerun pending** for Phases 2.6E + 2.7B–2.7F (`v0.2.4`, `ORBIT_BUILD_WHISPER=OFF` & `ORBIT_BUILD_FLITE=OFF` defaults), which will also be the first compile check of `dashboard.cpp` and `main.cpp` against `ps5-homebrew-ui` headers.
- **Requires PS5 FW 14.42 Hardware Validation:**
  - Simplified 4-tab UI layout, Chat voice status strip rendering, pointer hit-rect alignment, and Circle/back behavior.
  - `R2` PTT press/finish UX, `L2` TTS toggle, `PromptTarget::voice_review` edit flow, and `SceIme`/fallback prompt behavior.
  - Honest `Unsupported` feedback when triggering PTT with `AudioIn` absent.
  - `libSceAudioOut` probe/streaming playback and DualSense speaker routing (separate from standard `MAIN` output).
  - Live `whisper.cpp` Zen 2 CPU STT latency/RAM and `CMU Flite` TTS latency/quality once optional CI flags are enabled with external models.
- **Incomplete Work / Blockers:**
  - `libSceAudioIn.so` and headers remain absent from the pinned PS5 SDK (`mihawk-99/PS5_PayloadSDK @ b83202be...`).
  - True hold-to-talk (`is_down`/`is_released`) and prefilled prompt editing (`set_text`) require verifying `third_party/ps5-homebrew-ui` APIs during CI/checkout.
  - CI rerun and FW 14.42 console testing remain pending.
