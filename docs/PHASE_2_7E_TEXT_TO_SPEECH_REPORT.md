# ORBIT Phase 2.7E — Offline Text-to-Speech (TTS) Report

> **Version:** `ORBIT_VERSION "0.2.4"` · `contentVersion "01.002.004"` (unchanged) · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01` · Target A `PPSA99575` (untouched)
> **Target Console:** PS5 Digital Edition — Firmware **14.42**
> **Status:** **COMPLETE locally (host-verified, 23/23 suites PASS under `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Werror`).** PS5 cross-build pending CI rerun (`ORBIT_BUILD_FLITE=OFF` default). Live Flite synthesis on PS5 Zen 2 & `libSceAudioOut` streaming on FW 14.42 are **NOT YET VERIFIED**.

---

## 1. Architecture Audit (Pre-Implementation)

Before writing code, the existing voice and platform boundaries were confirmed:
- `orbit::voice::ITextToSpeech` (added in Phase 2.7C, `orbit-ps5/src/core/voice_core.hpp`) exposes `is_available()`, `engine_name()`, and `synthesize(request, on_chunk, cancel_flag)` emitting interleaved stereo PCM16 frames via `PcmStereoChunkCallback`.
- `orbit::platform::IAudioOutput` (`orbit-ps5/src/platform/platform_interfaces.hpp`) exposes `is_supported()` and `play_pcm16_stereo()`. `Ps5AudioOutput::is_supported()` remains honestly **`false`** (Phase 2.7B probe did not claim verified streaming AudioOut playback).
- `orbit::voice::pcm_resampler` (Phase 2.7D) provides bounded Hann-sinc downsampling and linear upsampling for sample-rate conversion (`8–48 kHz` → target mixer rate).
- `ResourceManager` (Phase 2.3D / 2.7C) tracks `ModelBudget::voice_tts_model_bytes` and supports named cleanup callbacks (`unregister_cleanup_callback()`). A single atomic setter `ResourceManager::set_voice_tts_budget_bytes()` was added to mirror Phase 2.7D's `set_voice_stt_budget_bytes()`.
- Text-chat pipeline, 4-tab UI, conversation/memory stores, `VoiceCore`, `WhisperTranscriber`, and all 75 PS5LM patches remain untouched.

---

## 2. Engine Evaluation: CMU Flite vs. eSpeak NG

Both candidate engines were checked directly against live upstream GitHub metadata (zero archives or voice models bundled into the repo):

| Criterion | **CMU Flite (`v2.2`) — SELECTED** | **eSpeak NG (`1.52.0`) — Alternative** |
| :--- | :--- | :--- |
| Upstream repo / tag | `festvox/flite`, tag `v2.2` (`2020-08-13`) | `espeak-ng/espeak-ng`, tag `1.52.0` (`2024-12-12`) |
| Pinned commit | `e9e2e37c329dbe98bfeb27a1828ef9a71fa84f88` | `4870adfa25b1a32b4361592f1be8a40337c58d6c` |
| License | BSD-like runtime (GPL only in build tools) | GPL-3.0-or-later |
| Build system & deps | Simple ANSI C Makefile, **zero external deps**, `--with-audio=none --with-vox=cmu_us_kal16` | CMake `deps.cmake` pulls `sonic` via `FetchContent` (`fbf75c3d...`) |
| Runtime data files | **None required** for compiled-in C voices (`cmu_us_kal16`, `cmu_us_slt`) | Requires running host-compiled `espeak-ng` (`cmake/data.cmake`) to build & bundle `espeak-ng-data/` under `/app0/` |
| Symbol surface | Narrow C API (`flite_init`, `register_cmu_us_*`, `unregister_cmu_us_*`, `flite_feat_set_float`, `flite_text_to_wave`, `cst_wave_num_samples`, `cst_wave_sample_rate`, `delete_wave`) | `speak_lib.h` (`AUDIO_OUTPUT_SYNCHRONOUS`, `espeak_Initialize`, `espeak_SetSynthCallback`, `espeak_Synth`, `espeak_SetParameter`, `espeak_SetVoiceByName`, `espeak_Cancel`, `espeak_Terminate`) |
| Language coverage | English built-in C voices (Tier-0) | 100+ languages incl. Turkish (future optional backend) |
| **Decision** | **Selected as Tier-0 default backend** | **Deferred** for future multilingual/Turkish support |

**Reasoning:** CMU Flite `v2.2` eliminates network `FetchContent` dependencies, host-tool data generation steps, and runtime `/app0/` filesystem packaging complexity while keeping a tiny pure-C runtime surface that isolates cleanly with `ld.lld -r` + `llvm-objcopy --keep-global-symbols`. eSpeak NG `1.52.0` remains documented as metadata constants (`kEspeakNgAltRepo`, `kEspeakNgAltTag`, `kEspeakNgAltCommit`) if multilingual/Turkish output is requested later.

---

## 3. Architecture & Implementation

### Changed / Added Files
- `orbit-ps5/src/core/resource_manager.{hpp,cpp}` — Added `ResourceManager::set_voice_tts_budget_bytes(std::uint64_t bytes)`.
- `orbit-ps5/src/core/tts_engine.{hpp,cpp}` — Implemented `FliteTtsEngine : public ITextToSpeech` with injectable `ITtsRuntimeBackend` seam, `FliteRuntimeBackend` (guarded by `#ifdef ORBIT_HAVE_FLITE`), honest `UnavailableTtsRuntimeBackend` default, validation, sentence chunking, and `IAudioOutput` callback adapter.
- `scripts/verify-tts-symbols.sh` — Executable fail-closed symbol guard for `liborbit_flite_isolated.a`.
- `source/ps5lm/PS5LM-main/scripts/build-app.sh` — Compiles `src/core/tts_engine.cpp`; adds opt-in `ORBIT_BUILD_FLITE=ON` block (default **`OFF`**) building pinned `festvox/flite v2.2` for `--host=x86_64-unknown-freebsd --with-audio=none --with-vox=cmu_us_kal16`, isolating into `liborbit_flite_isolated.a`, verifying symbols, and linking `${flite_libs[@]}`.
- `orbit-ps5/tests/tts_tests.cpp` — 5 host test groups covering all core contracts.
- `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`, `scripts/test-orbit-app-host.sh` — Wired `src/core/tts_engine.cpp` and `tts_tests` (`-Werror`).
- `docs/PHASE_2_7E_TEXT_TO_SPEECH_REPORT.md` (this file), `docs/BUILD_STATUS.md`, `docs/ROADMAP.md`.

### Key Runtime Behaviors
- **Text Validation (`validate_tts_text`)**: Rejects empty/whitespace-only text, inputs exceeding `max_text_bytes` (default `2,048`, hard max `8,192`), embedded NUL bytes, disallowed control/DEL characters, and malformed UTF-8 (strict RFC 3629).
- **Bounded Sentence Chunking (`split_tts_sentences`)**: Splits validated text into chunks `<= max_chunk_bytes` (default `256`, min `32`) without cutting inside multi-byte UTF-8 sequences.
- **PCM Output & `IAudioOutput` Compatibility**: Resamples mono `16 kHz` (or backend-reported source rate) to the requested target rate (default `48 kHz`, bounded `[8000, 48000] Hz`) using `pcm_resampler`, expands mono to interleaved stereo PCM16 grains (`output_chunk_frames = 1024`, ~21.3 ms @ `48 kHz`), and enforces `max_total_output_frames` (`48000 * 30`, hard max `48000 * 60`) and `max_sentence_frames` (`16000 * 15`). `make_audio_output_chunk_callback(IAudioOutput&)` returns `false` immediately if `!output.is_supported()` or `play_pcm16_stereo()` fails.
- **Symbol Isolation (`scripts/verify-tts-symbols.sh`)**: Allows **only** `^_?(flite_|delete_wave$|register_cmu_us_|unregister_cmu_us_)`, explicitly forbids `ggml_`, `llama_`, `mtmd_`, `stbi_`, `whisper_`, and `cst_` exports, and checks for zero duplicate global defined symbols against `--check-dir`.
- **Lazy Init, Unload & `ResourceManager`**: Constructor never initializes Flite. Default `unload_after_synthesize = true` keeps `voice_tts_model_bytes == 0` when idle. `PressureLevel::Critical` always blocks synthesis; `Elevated` blocks unless `allow_under_elevated_pressure = true`. Cleanup hook `"tts_engine"` uses a `shared_ptr<atomic<bool>> alive_` guard so callbacks cannot touch destroyed objects, and `shutdown()` is idempotent.
- **Cancellation, Privacy & Buffer Wiping**: Dual-flag cooperative cancel (caller flag + internal eviction/shutdown flag). Zero cloud/network calls, zero raw PCM written to disk, zero spoken text or PCM samples retained in `TtsDiagnostics`. RAII `Pcm16WipeGuard` volatile-wipes every transient mono/resampled/stereo buffer (and Flite's `wave->samples` prior to `delete_wave(wave)`) on success, failure, and cancellation.

---

## 4. Memory Estimates

| Item | Value | Basis |
| :--- | :---: | :--- |
| Idle TTS budget (`unload_after_synthesize = true`) | `0 bytes` | Enforced in code & verified by `tts_tests` |
| Loaded Flite runtime envelope (`kFlitePlannedRuntimeBytes`) | **`12 MiB`** | **Budgeted envelope (NOT measured on PS5 Zen 2)** |
| Max sentence mono PCM (`16 kHz × 15 s × 2 B`) | `~469 KiB` | Bounded by `max_sentence_frames` |
| Stereo output callback grain (`1024 frames × 2 ch × 2 B`) | `4 KiB` | Bounded by `output_chunk_frames` |

> **Important:** `12 MiB` is a conservative budgeted placeholder reported to `ResourceManager::set_voice_tts_budget_bytes()`. No real Flite RSS/heap measurement exists on PS5 Zen 2 hardware yet.

---

## 5. Verification Results

- **Compiler & Flags:** `g++` (GCC 12.2), `-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror` — **0 warnings, 0 errors**.
- **Core + Integration Suites:** **23 / 23 PASS**:
  - 16 `make -C orbit-ps5 test` suites (incl. `voice_core_tests` 8/8, `stt_tests` 8/8, **`tts_tests` 5/5**).
  - 7 host integration suites (`orbit_app_ps5_host_test` 11/11, `orbit_ui_host_test` 8/8, `game_library_tests` 16/16, `memory_cutover_tests` 6/6, `memory_ui_tests` 24/24, `phase_2_6e_ui_tests` PASS, `audio_probe_tests` 7/7).
- **C++20 Header Syntax Check:** `orbit_ui_state.hpp`, `core/pcm_resampler.hpp`, `core/whisper_transcriber.hpp`, `core/tts_engine.hpp` — **PASS** (`-std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic -Werror`).
- **`scripts/verify-tts-symbols.sh` Self-Tests:** **3 / 3 PASS** (clean `flite_init`/`delete_wave`/`register_cmu_us_kal16` archive PASS; leaked `cst_alloc_leak` FAIL; duplicate symbol vs fake `--check-dir` archive FAIL).
- **Script Regressions:**
  - `scripts/test-version-consistency.sh` — **OK** (`orbit_version=0.2.4 contentVersion=01.002.004 titleId=PPSA94700`).
  - `scripts/test-verify-orbit-artifact.sh` — **9 / 9 PASS**.
- **Invariants:**
  - `PATCH_COUNT=75`
  - `GGUF_OR_WHISPER_BIN_COUNT=0` (0 model files bundled)
  - `SFX_WAV_COUNT=12`
  - `PS5_HEADERS_IN_PORTABLE_AUDIO_CORE=0` (`tts_engine.*`, `pcm_resampler.*`, `whisper_transcriber.*`)
  - `Ps5AudioInput::is_supported() == false`, `Ps5AudioOutput::is_supported() == false` (verified by `audio_probe_tests`).

---

## 6. Cross-Build Status & Remaining Limitations

- **PS5 Cross-Build:** **NOT RUN locally** — container lacks `clang`, `prospero-lld`, `cmake`, `ninja`, `PS5_PAYLOAD_SDK`, and Flite checkout. Pending GitHub Actions CI rerun with both `ORBIT_BUILD_WHISPER=OFF` and `ORBIT_BUILD_FLITE=OFF` defaults, followed by an opt-in `ORBIT_BUILD_FLITE=ON` CI validation.
- **No Unverified Hardware Claims:** `libSceAudioOut` streaming playback, real `Flite` synthesis latency/RSS on PS5 Zen 2, and DualSense speaker routing are **not yet verified on FW 14.42**. `libSceAudioIn` remains absent in the pinned PS5 SDK.
- **Voice Quality & Language:** `cmu_us_kal16` is lightweight English-only formant/diphone speech (adequate for Tier-0 offline fallback). Multilingual/Turkish support (e.g., eSpeak NG `1.52.0`) or neural TTS (e.g., Piper) is deferred to future milestones.
- **Not Started:** Phase 2.7F (UI integration / PTT wiring), auto-PTT, cloud TTS, and phone audio transport.
