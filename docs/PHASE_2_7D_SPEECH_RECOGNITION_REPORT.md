# ORBIT — Phase 2.7D: Speech Recognition (STT) Implementation Report

- **Project:** `toroidx/ORBIT-PS5` · **Branch:** `main` · **Target:** PS5 Digital Edition, Firmware **14.42**
- **Version (unchanged):** `ORBIT_VERSION "0.2.4"` · `contentVersion "01.002.004"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
- **Status:** **COMPLETE locally (Host-Tested 22/22 suites under `-D_FORTIFY_SOURCE=3 -Werror`).** PS5 CI cross-build (`.github/workflows/orbit-ps5-crossbuild.yml`) and FW 14.42 hardware execution are **PENDING**. Live `whisper.cpp` Zen 2 runtime inference is **NOT YET BUILT OR MEASURED** (no `whisper.cpp` checkout, model files, `clang`/`prospero-lld`, or PS5 hardware exist in this container).

---

## 1. Objectives & Scope Boundaries

Phase 2.7D implements the portable, CPU-only Speech-to-Text (STT) layer behind the existing `orbit::voice::IAudioTranscriber` boundary created in Phase 2.7C:

- CPU-only `whisper.cpp` integration (`GGML_VULKAN=OFF`, `GGML_OPENMP=OFF`, `use_gpu = false`) isolated from `llama.cpp`'s `ggml_*` symbols.
- Fail-closed symbol guard (`scripts/verify-whisper-symbols.sh`) enforcing `whisper_*`-only exports.
- Portable C++17 mono PCM16 resampler (`orbit::voice::resample_pcm16_mono` and `pcm16_to_float32`) built directly on `VoiceResampleSpec`.
- Lazy model loading, explicit load/unload, `ResourceManager` pressure rejection/eviction, and `ModelBudget::voice_stt_model_bytes` accounting (zero at startup and whenever unloaded).
- Privacy-preserving transient audio wiping (`secure_zero_pcm16` / `secure_zero_float32`), zero raw PCM persistence or logging, and **zero** automatic submission to `ConversationManager` or the existing text-chat pipeline.

**Explicitly excluded:** Phase 2.7E (TTS / audio output), Phase 2.7F (native UI PTT wiring), always-on listening, auto-submit, cloud/internet STT APIs, phone LAN client changes, bundled/downloaded model weights, and any claim of PS5 microphone support (`Ps5AudioInput::is_supported()` remains `false`).

---

## 2. Files Added & Modified

### Added
- `orbit-ps5/src/core/pcm_resampler.hpp`
- `orbit-ps5/src/core/pcm_resampler.cpp`
- `orbit-ps5/src/core/whisper_transcriber.hpp`
- `orbit-ps5/src/core/whisper_transcriber.cpp`
- `orbit-ps5/tests/stt_tests.cpp`
- `scripts/verify-whisper-symbols.sh` *(executable)*
- `docs/PHASE_2_7D_SPEECH_RECOGNITION_REPORT.md`

### Modified
- `orbit-ps5/src/core/resource_manager.hpp` & `.cpp` — added atomic `ResourceManager::set_voice_stt_budget_bytes(std::uint64_t)`.
- `orbit-ps5/Makefile` — added `pcm_resampler.cpp`, `whisper_transcriber.cpp`, and `stt_tests` (`-Werror`).
- `orbit-ps5/CMakeLists.txt` — added `pcm_resampler.cpp`, `whisper_transcriber.cpp`, and `stt_tests`.
- `scripts/test-orbit-app-host.sh` — added `stt_tests` (`-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror`).
- `source/ps5lm/PS5LM-main/scripts/build-app.sh` — compiles portable `pcm_resampler.cpp` & `whisper_transcriber.cpp`; adds opt-in `ORBIT_BUILD_WHISPER=ON` block (default **`OFF`**) building isolated `liborbit_whisper_isolated.a` and running `scripts/verify-whisper-symbols.sh`.
- `docs/BUILD_STATUS.md` & `docs/ROADMAP.md` — updated to 22/22 host suites and Phase 2.7D status.

---

## 3. Architecture & Whisper Integration

- **Pinned upstream reference (verified via live GitHub API, zero models downloaded):**
  - Repository: `https://github.com/ggml-org/whisper.cpp.git`
  - Tag: **`v1.9.6`** · Peeled commit SHA: **`96ec4d9823e9d0211944172da35f9f29134af990`**
- **Compile-time isolation seam:**
  - `WhisperTranscriber` implements `orbit::voice::IAudioTranscriber` and delegates inference to `IWhisperRuntimeBackend`.
  - When `ORBIT_HAVE_WHISPER_CPP` is **defined** (`ORBIT_BUILD_WHISPER=ON`), `make_default_whisper_backend()` returns `WhisperCppRuntimeBackend`, using verified `v1.9.6` C APIs (`whisper_context_default_params` with `use_gpu = false`, `flash_attn = false`; `whisper_init_from_file_with_params`; `whisper_full_default_params(WHISPER_SAMPLING_GREEDY)`; `whisper_log_set` silenced; dual caller/internal `abort_callback`; `whisper_full`; `whisper_full_n_segments`; `whisper_full_get_segment_text`; `whisper_full_lang_id`; `whisper_lang_str`; `whisper_free`).
  - When `ORBIT_HAVE_WHISPER_CPP` is **not defined** (default host and Target A/B CI builds), `make_default_whisper_backend()` returns `UnavailableWhisperRuntimeBackend`, which honestly reports `is_available() == false` and produces zero fake transcripts.
- **Link-time GGML symbol isolation (`build-app.sh` + `scripts/verify-whisper-symbols.sh`):**
  - Mirrors PS5LM's proven `gl_api.o` → `libps5lm_gl.a` isolation pattern.
  - Configures `whisper.cpp` with `-DBUILD_SHARED_LIBS=OFF -DGGML_VULKAN=OFF -DGGML_OPENMP=OFF -DGGML_BACKEND_DL=OFF -DGGML_NATIVE=OFF -DGGML_CPU_ALL_VARIANTS=OFF -DGGML_SSE42=ON -DGGML_AVX=ON -DGGML_AVX2=ON -DGGML_FMA=ON -DGGML_F16C=ON -DGGML_BMI2=ON -DGGML_AVX512=OFF -DWHISPER_USE_SYSTEM_GGML=OFF -DWHISPER_BUILD_TESTS=OFF -DWHISPER_BUILD_EXAMPLES=OFF -DWHISPER_BUILD_SERVER=OFF -DWHISPER_CURL=OFF -DWHISPER_SDL2=OFF`.
  - Relocatably links `whisper.cpp` archives via `ld.lld -r`, localizes all non-`whisper_*` symbols (including private `ggml_*`) via `llvm-objcopy --keep-global-symbols`, archives into `liborbit_whisper_isolated.a`, and executes fail-closed `scripts/verify-whisper-symbols.sh --whisper-lib ... --llama-dir ...`.
  - `ORBIT_BUILD_WHISPER` defaults to `OFF` so Target A (`PPSA99575`) and default Target B (`PPSA94700`) builds remain fast and unaffected until a pinned `whisper.cpp` checkout is enabled.

---

## 4. Portable PCM16 Resampler

- Built directly on `orbit::voice::VoiceResampleSpec` with zero external libraries.
- Supports mono signed PCM16 across `[8000, 48000]` Hz → Whisper `16000` Hz (and general upsampling/downsampling within the range).
- **Downsampling:** 17-tap Hann-windowed sinc anti-aliasing low-pass filter (verified 12 kHz @ 48 kHz → 16 kHz attenuation >75%).
- **Upsampling:** Clean linear interpolation.
- **Passthrough:** Exact validated bounded copy when `source_rate_hz == target_rate_hz`.
- **Bounds & validation:** Rejects null pointers, empty input, non-mono channels, out-of-range sample rates, and oversized input/output counts (`ResampleLimits`, default 30 s @ 48 kHz = 1,440,000 samples).
- **Float32 conversion & wiping:** `pcm16_to_float32()` normalizes into `[-1.0f, 1.0f]` with strict frame caps; `secure_zero_float32()` performs volatile best-effort zeroing followed by a compiler barrier.

---

## 5. Model Memory, Lifecycle & Privacy

- **Initial benchmark candidate (NOT downloaded or bundled):** `ggml-tiny.en-q5_1.bin` (`32,166,155` bytes, HuggingFace LFS SHA-256 `c77c5766f1cef09b6b7d47f21b546cbddd4157886b3b5d6d4f709e91e66c7c2b`).
- **Explicitly budgeted runtime envelope (NOT measured on PS5 Zen 2):** `kTinyEnQ5_1PlannedRuntimeBytes = 192 MiB` (or `max(192 MiB, 4 * file_bytes)` if larger), charged exclusively to `ModelBudget::voice_stt_model_bytes` while loaded and reset to `0` on unload, load error, pressure eviction, or shutdown.
- **Path validation:** POSIX `lstat()` rejects empty paths, embedded NUL, paths >4096 bytes, symlinks, directories/special files, zero-byte files, and files exceeding `max_model_file_bytes` (default `256 MiB`, hard cap `2 GiB`).
- **Never loads at startup:** `WhisperTranscriber` constructor sets `voice_stt_model_bytes = 0` and registers `"whisper_stt"` cleanup callback only.
- **Auto-unload when idle:** `unload_after_transcribe = true` by default; `load_model()` / `unload_model()` / `shutdown()` support explicit control.
- **Pressure handling:** `Critical` always blocks load/transcribe and triggers cooperative eviction/cancel; `Elevated` blocks and evicts unless `allow_under_elevated_pressure == true`. Pressure evictions are counted separately from shutdown unloads.
- **Concurrency:** Strict lock ordering (no `ResourceManager` calls while holding `WhisperTranscriber::mutex_`; non-blocking cleanup callback sets cooperative `evict_requested_` + internal cancel flag if an operation is in flight). Dual-flag cancellation (`transcribe_float32_cancellable`) aborts inference on either caller cancel or internal pressure/shutdown cancel without mutating the caller's flag.
- **Privacy:** RAII scope guards (`Pcm16WipeGuard`, `Float32WipeGuard`) wipe transient buffers on every exit path; `whisper_log_set` is silenced; `WhisperDiagnostics` stores metadata only; no raw PCM is persisted or logged; no transcript is auto-submitted to `ConversationManager`.

---

## 6. Verification Results

All builds compiled with **`-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`** (0 warnings, 0 errors).

| Suite / Check | Result |
| :--- | :--- |
| `make -C orbit-ps5 all` (15 core suites incl. `stt_tests`, `voice_core_tests`, `resource_manager_tests`) | **PASS (15/15)** |
| `stt_tests` (8 test groups: resampler fidelity/anti-aliasing, validation/bounds, unavailable backend, path validation & lazy lifecycle, utterance errors, pre/mid/internal cancellation, pressure eviction/recovery, 8 cycles + concurrency + `VoiceCore` E2E + teardown) | **PASS (8/8)** |
| `orbit_app_ps5_host_test` (11/11), `orbit_ui_host_test` (8/8), `game_library_tests` (16/16) | **PASS** |
| `memory_cutover_tests` (6/6), `memory_ui_tests` (24/24), `phase_2_6e_ui_tests` (PASS), `audio_probe_tests` (7/7) | **PASS** |
| Total host regression suites | **PASS (22/22)** |
| C++20 header syntax check (`orbit_ui_state.hpp`, `core/pcm_resampler.hpp`, `core/whisper_transcriber.hpp`) | **PASS** |
| `scripts/verify-whisper-symbols.sh` self-tests (clean archive PASS, leaked `ggml_init_leak` FAIL, duplicate symbol vs fake llama archive FAIL) | **PASS (3/3)** |
| `bash -n` on `verify-whisper-symbols.sh`, `build-app.sh`, `test-orbit-app-host.sh` | **PASS** |
| `scripts/test-version-consistency.sh` (`0.2.4` / `01.002.004` / `PPSA94700`) | **PASS** |
| `scripts/test-verify-orbit-artifact.sh` (9/9) | **PASS** |
| Invariants: PS5LM patches / bundled `.gguf` & `ggml-*.bin` / bundled `.wav` SFX / PS5 headers in STT | `75` / `0` / `12` / `NONE` |

### Cross-Build Status
- **NOT RUN LOCALLY:** This container lacks `clang`, `ld.lld`/`prospero-lld`, `cmake`, `ninja`, `ps5-payload-sdk`, `PS5_Vulkan`, and `third_party/{llama.cpp,ps5-homebrew-ui,ftpsrv,whisper.cpp}`.
- Default Target B CI cross-build (with `ORBIT_BUILD_WHISPER=OFF`) and future `ORBIT_BUILD_WHISPER=ON` cross-build must run in `.github/workflows/orbit-ps5-crossbuild.yml`.

---

## 7. Remaining Limitations

1. **PS5 microphone capture unavailable:** `libSceAudioIn.so` and headers remain absent from the pinned SDK (`Ps5AudioInput::is_supported() == false`).
2. **Unmeasured Zen 2 performance & RAM:** No `whisper.cpp` inference latency, RTF, or actual heap footprint has been measured on PS5 hardware yet; `192 MiB` is a conservative budget estimate only.
3. **CI cross-build & FW 14.42 pending:** Real compilation of `WhisperCppRuntimeBackend` against `whisper.cpp v1.9.6` (`ORBIT_BUILD_WHISPER=ON`), `ld.lld -r` isolation on real `libwhisper.a` + `libggml*.a`, and FW 14.42 runtime testing remain pending.
4. **Userland buffer-clearing caveat:** Volatile zeroing (`secure_zero_pcm16` / `secure_zero_float32`) cannot guarantee erasure of OS/kernel pages, CPU cache lines, allocator metadata, or driver DMA buffers.
5. **No UI/TTS integration yet:** Phase 2.7E (TTS) and Phase 2.7F (native UI PTT wiring) have not been started.
