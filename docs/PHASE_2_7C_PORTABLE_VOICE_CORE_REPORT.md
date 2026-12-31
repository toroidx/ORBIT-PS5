# ORBIT Phase 2.7C — Portable Voice Core Report

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Version (unchanged):** `ORBIT_VERSION "0.2.4"` · `contentVersion "01.002.004"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target Hardware:** PlayStation 5 Digital Edition (non-Pro) · Firmware **14.42** *(host-verified only; no PS5 AudioIn dependency)*  
**Scope:** Platform-independent C++17 voice core, bounded PCM16 ring buffer, energy-based VAD, explicit push-to-talk (PTT) session lifecycle, `ResourceManager` pressure integration, volatile secure buffer clearing, and future STT/TTS interface boundaries. **Zero STT/TTS engines, zero Whisper/Flite/eSpeak/Piper/ONNX dependencies, zero GGUF models, zero AudioIn stubs, zero UI/text-chat changes, zero raw-audio persistence.**

---

## 1. Architecture Overview

The portable voice core lives strictly under `orbit-ps5/src/core/voice_core.{hpp,cpp}` in namespace `orbit::voice`. It contains **zero** PS5/Sony SDK headers, **zero** `#ifdef __PROSPERO__` blocks, and **zero** external dependencies beyond the C++17 standard library and ORBIT's existing `ResourceManager`, `types.hpp` (`CoreState`), and `platform_interfaces.hpp` (`IAudioInput`).

It is decoupled from `OrbitApp`, `ConversationManager`, `dashboard.cpp`, and `main.cpp` so future input/output adapters can connect without changing the core or existing text-chat flow:
- **Future PS5 `IAudioInput`** (only if verified `libSceAudioIn` support becomes available on FW 14.42)
- **Future LAN / phone microphone client** (push mode via `submit_frame()`)
- **Future Phase 2.7D STT engine** (via `IAudioTranscriber`)
- **Future Phase 2.7E TTS engine** (via `ITextToSpeech`)

`Ps5AudioInput::is_supported()` and `Ps5AudioOutput::is_supported()` remain **`false`**; all Phase 2.7B probe findings remain unchanged.

---

## 2. New Interfaces & Components

| Component | Purpose |
| :--- | :--- |
| `secure_zero_pcm16()` | Volatile element-by-element zeroing of PCM16 buffers followed by `std::atomic_signal_fence(std::memory_order_seq_cst)`. |
| `VoiceState` / `to_core_state()` | States: `Idle`, `Listening`, `Capturing`, `Finalizing`, `ReadyForTranscription`, `Cancelled`, `Error`. Maps cleanly onto existing `orbit::CoreState` (`Idle` / `Listening` / `Thinking`). |
| `VoiceErrorCode` | `None`, `InvalidConfig`, `InvalidState`, `InputUnavailable`, `InputError`, `BufferOverflow`, `ResourcePressureCritical`, `SessionCancelled`, `Shutdown`. |
| `VoiceConfig` / `VadConfig` | Strict validation (`sample_rate_hz` `[8000, 48000]`, mono `channels == 1`, `frame_size_frames` `[64, 4096]`, `max_capture_ms` `[100, 60000]`, `elevated_max_capture_ms <= max_capture_ms`, valid VAD hysteresis thresholds). |
| `VoiceResampleSpec` | Lightweight rate-conversion metadata helper (`needs_resample()`, `estimated_output_frames()`) for future Phases 2.7D/2.7E without implementing a full resampler now. |
| `VoiceActivityDetector` | Pure energy-based VAD with RMS/peak calculation, clipping detection, silence/speech duration tracking, hysteresis thresholds, and hangover timer. **Not** a neural or language-aware speech detector. |
| `VoiceAudioFrame` / `VoiceAudioFrameView` | Move-only owning mono PCM16 frame (auto-wipes on move/consume/destruction) and non-owning zero-copy read view. |
| `PcmRingBuffer` | Pre-allocated, mutex-protected, zero-capture-allocation mono PCM16 ring buffer with `push()` (strict reject or overwrite-oldest), `pop()` (wipes popped slots immediately), `peek()`, `set_effective_capacity()`, and `clear_and_wipe()`. |
| `CompletedAudioUtterance` | Move-only handoff container passed to future `IAudioTranscriber`; wipes internal PCM16 storage on `wipe_and_clear()` or destruction. |
| `IAudioTranscriber` | Abstract Phase 2.7D STT boundary accepting `const CompletedAudioUtterance&` + cooperative cancel flag and returning `TranscriptionResult`. No implementation in 2.7C. |
| `ITextToSpeech` | Abstract Phase 2.7E TTS boundary accepting `SpeechSynthesisRequest`, stereo `PcmStereoChunkCallback`, and cooperative cancel flag, returning `SpeechSynthesisResult`. No implementation in 2.7C. |
| `VoiceSession` | Explicit PTT session metadata (ID, state, error, timestamps, accepted/dropped counters, speech/overflow/pressure flags, `std::shared_ptr<std::atomic<bool>> cancel_flag`). |
| `VoiceDiagnostics` / `VoiceDiagnosticEvent` | Thread-safe metadata-only telemetry snapshot and bounded event ring. **Zero raw PCM samples.** |
| `VoiceCore` | Central controller owning `PcmRingBuffer`, `VoiceActivityDetector`, `VoiceSession`, optional adapter pull worker, and `"voice_core"` `ResourceManager` cleanup hook. |

---

## 3. Push-to-Talk Session Lifecycle

```text
IDLE
  │  activate_push_to_talk()
  ▼
LISTENING
  │  submit_frame() / adapter pull (first valid frame)
  ▼
CAPTURING
  │  release_push_to_talk()
  ▼
FINALIZING   (stops worker, drains ring buffer into CompletedAudioUtterance, wipes ring)
  ▼
READY_FOR_TRANSCRIPTION
  │  take_completed_utterance()  ──► moves utterance out, wipes internal slots, resets
  ▼
IDLE
```

Additional transitions handled deterministically:
- **Immediate cancellation (`cancel()`):** flips cancel flag, stops/joins worker outside lock, wipes all transient PCM, transitions to `Cancelled`.
- **Explicit reset (`reset_session()`):** stops/joins worker, wipes all PCM, clears errors, returns to `Idle`.
- **Input failure (`report_input_failure()`, unsupported adapter, init/start error):** stops capture, wipes PCM, records `InputUnavailable`/`InputError`, transitions to `Error`.
- **Buffer overflow:** strict mode (`allow_overwrite_oldest = false`, default) stops capture, wipes partial PCM, sets `BufferOverflow` → `Error`; wrap mode (`allow_overwrite_oldest = true`) overwrites oldest samples, wipes evicted slots, and increments `overflow_events` / `samples_dropped`.
- **Resource pressure interruption (`Critical`):** stops active capture, wipes PCM, rejects new sessions until `ResourceManager` recovers.
- **Clean shutdown (`shutdown()` / `~VoiceCore()`):** idempotent, unregisters cleanup hook, stops/joins worker outside lock, wipes all buffers, shuts down initialized adapter.

No auto-start, no always-on listening, no automatic network transmission, and no automatic chat submission exist.

---

## 4. PCM Buffering Strategy & Limits

- **Format:** Mono signed 16-bit linear PCM (`channels == 1`).
- **Default rate / frame:** `16,000 Hz`, `320` frames/frame (`20 ms`). Configurable within `[8000, 48000]` Hz and `[64, 4096]` frames.
- **Default Normal cap:** `15,000 ms` → **`240,000` samples = `480,000` bytes (~`468.8 KiB`)**.
- **Default Elevated cap:** `5,000 ms` → **`80,000` samples = `160,000` bytes (~`156.3 KiB`)** (no reallocation; shrinks `effective_capacity_` and drops/wipes oldest excess).
- **Zero allocation during capture:** `PcmRingBuffer` allocates once at `VoiceCore` construction. Neither `push()`, `pop()`, `peek()`, `set_effective_capacity()`, nor `clear_and_wipe()` allocates.
- **Ownership:** `VoiceAudioFrame` and `CompletedAudioUtterance` are move-only and wipe on destruction. `PcmRingBuffer::pop()` wipes popped slots immediately; `release_push_to_talk()` and `take_completed_utterance()` wipe the entire ring buffer.

---

## 5. Voice Activity Detection (Energy-Based)

- Computes normalized RMS (`sqrt(sum((s/32768)^2)/N)`), peak amplitude (`peak_abs` and `peak_norm`), clipping count (`s >= 32767 || s <= -32768`), and `all_zero_silent`.
- **Activation hysteresis:** transitions `inactive -> active` when `rms >= activation_rms_threshold` (default `0.020`, ~ `-34 dBFS`) for `min_speech_ms` (default `20 ms`).
- **Silence & hangover:** remains active while `rms >= silence_rms_threshold` (default `0.010`, ~ `-40 dBFS`); once below, increments `silence_duration_ms` and keeps `speech_active = true` until `hangover_ms` (default `300 ms`) expires.
- **Honest scope:** Energy-based only — **not** neural, spectral, or language-aware. High-energy non-speech noise (e.g., button clicks, loud TV SFX) can trigger activation.

---

## 6. Resource Management Integration

Modified `orbit-ps5/src/core/resource_manager.{hpp,cpp}` strictly additively:
- Added **explicitly budgeted (non-measured)** `ModelBudget` fields:
  - `voice_pcm_buffer_bytes`
  - `voice_stt_model_bytes` *(remains `0` until Phase 2.7D)*
  - `voice_tts_model_bytes` *(remains `0` until Phase 2.7E)*
  Included in `total_planned_bytes()` and `diagnostics_report()`.
- Added `ResourceManager::unregister_cleanup_callback(const std::string& name)` so `VoiceCore` removes its `"voice_core"` hook safely on shutdown/destruction (paired with an atomic `alive_` token guarding against concurrent cleanup snapshots).
- Pressure behavior:
  - **`Normal` / `Unknown`:** full configured `max_capture_ms` and `max_diagnostic_events`.
  - **`Elevated`:** shrinks effective ring capacity to `elevated_max_capture_ms` (wiping excess) and caps diagnostic event retention to `elevated_max_diagnostic_events`; `detailed_diagnostics_enabled` reports `false`.
  - **`Critical`:** stops active capture, flips cancel flag, wipes ring buffer & staged utterance, increments `pressure_interrupts`, transitions active session to `Error` (`ResourcePressureCritical`), and rejects new sessions until live `ResourceManager::pressure_level()` recovers.

---

## 7. Privacy & Memory Clearing Limitations

- Zero disk writes (no `.wav`/`.pcm`/recording persistence).
- Zero raw PCM samples in logs, `VoiceDiagnosticEvent`, or `VoiceDiagnostics`.
- Buffers are wiped with `secure_zero_pcm16()` on: frame pop, ring shrink, finalize, utterance handoff, cancel, reset, overflow error, input failure, `Critical` pressure, `shutdown()`, and destruction (`~VoiceAudioFrame`, `~PcmRingBuffer`, `~CompletedAudioUtterance`).
- **Platform limitations of userland `volatile` zeroing:** Cannot guarantee erasure of physical pages copied by the OS/kernel, CPU caches, allocator free-list metadata, swap/paging (host OS), core/crash dumps, or audio-driver DMA bounce buffers. It mitigates accidental retention within ORBIT's userland heap buffers.

---

## 8. Threading Model & Lock Ordering

- `PcmRingBuffer` is protected by its own `mutex_` for concurrent producer/consumer safety.
- `VoiceCore` uses a single `mutex_` protecting session state, VAD, diagnostics, and staged utterance metadata.
- **No deadlock / reentrancy:**
  - `VoiceCore` queries `resources_.pressure_level()` **before** locking `VoiceCore::mutex_`.
  - State-changed callbacks, `input_adapter_->stop_capture()`, `input_adapter_->shutdown()`, `resources_.unregister_cleanup_callback()`, and `capture_worker_.join()` all execute **outside** `VoiceCore::mutex_`.
  - The `"voice_core"` cleanup callback safely checks `alive_` and locks `VoiceCore::mutex_` without reentering `ResourceManager`.
- **Zero threads spawned in push mode.** A single worker thread (`capture_worker_`) is created only when `activate_push_to_talk(true)` is explicitly called with a supported `IAudioInput` adapter, and is joined cleanly on release/cancel/reset/error/Critical/shutdown.

---

## 9. Host Verification Results

Compiled with **`-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror`** (0 warnings):
- **`voice_core_tests`:** **PASS (8/8)**
  1. `VoiceConfig` validation, buffer sizing, and `VoiceResampleSpec`
  2. PTT lifecycle, frame ownership, handoff, state-callback ordering, and STT/TTS boundaries
  3. `PcmRingBuffer` wraparound, overflow modes, capacity shrink, and wipe
  4. `PcmRingBuffer` multi-threaded producer/consumer integrity (50,000 samples, non-aligned chunks)
  5. VAD silence, low-amplitude, speech activation, clipped peaks, hysteresis, and hangover
  6. Overflow policies, cancellation, reset, and volatile `secure_zero_pcm16()` clearing
  7. `ResourceManager` pressure transitions (`Normal`/`Elevated`/`Critical`/recovery), `ModelBudget` fields, and safe hook teardown
  8. Input failure paths, adapter worker thread safety, 5 repeated start/stop cycles, idempotent shutdown, zero raw-sample diag leaks
- **Existing regression suites (`make -C orbit-ps5 all` + host integration suites):**
  - Core `Makefile` suites (**13/13 existing + `voice_core_tests`**): `orbit_tests`, `resource_manager_tests` (8/8), `visual_input_tests` (6/6), `observation_controller_tests` (6/6), `multimodal_adapter_tests` (10/10), `knowledge_store_tests` (9/9), `knowledge_retriever_tests` (6/6), `knowledge_importer_tests` (6/6), `knowledge_inference_integration_tests` (6/6), `memory_store_v2_tests` (6/6), `memory_retrieval_tests` (6/6), `episodic_lifecycle_tests` (16/16), `episodic_consolidation_tests` (19/19). *(Note: two subtle callback-ordering bugs and one pressure-recovery caching bug were caught by `voice_core_tests` and fixed before final pass.)*
  - Host integration/UI/audio suites: `orbit_app_ps5_host_test` (11/11), `orbit_ui_host_test` (8/8), `game_library_tests` (16/16), `memory_cutover_tests` (6/6), `memory_ui_tests` (24/24), `phase_2_6e_ui_tests` (PASS), `audio_probe_tests` (7/7).
- **C++20 header syntax check:** `#include "core/voice_core.hpp"` with `-std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -fsyntax-only` → **PASS (0 warnings)**.
- **Consistency & invariants:** `test-version-consistency.sh` → `OK orbit_version=0.2.4 contentVersion=01.002.004 titleId=PPSA94700`; `test-verify-orbit-artifact.sh` → **PASS** (10 `[PASS]` checks); `bash -n build-app.sh` → **OK**; `PATCH_COUNT=75`, `GGUF_COUNT=0`, `SFX_WAV_COUNT=12`.
- **Zero PS5 headers check:** `grep` confirmed zero `sceAudio`/`libSce`/`__PROSPERO__`/`ps5-homebrew-ui`/`orbis` references in `voice_core.{hpp,cpp}`.
- **CI cross-build & FW 14.42 hardware tests:** **Not run** (no git remote/PS5 SDK/console in this container).

---

## 10. Known Limitations

1. **No real STT/TTS engines yet** — `IAudioTranscriber` and `ITextToSpeech` are abstract boundaries only.
2. **No full resampler yet** — `VoiceResampleSpec` defines metadata; callers must match `VoiceConfig::sample_rate_hz` until Phase 2.7D/2.7E adds linear/sinc resampling.
3. **Energy-only VAD** — susceptible to loud non-speech sounds and room noise.
4. **No live PS5 microphone capture** — `libSceAudioIn` remains absent from the pinned SDK; `Ps5AudioInput::is_supported()` stays `false`.
5. **Not yet wired to `OrbitApp` or 4-tab UI** — intentionally deferred to Phase 2.7F.

---

## 11. Phase 2.7D Integration Requirements

1. Implement `WhisperCppTranscriber` (CPU-only, `GGML_VULKAN=OFF`, `GGML_OPENMP=OFF`, `ggml` symbol isolation + fail-closed `llvm-nm` guard) behind `IAudioTranscriber`.
2. Add a small portable linear/sinc resampler using `VoiceResampleSpec` if an input source runs at `48 kHz` instead of `16 kHz`.
3. Enforce lazy load/unload of STT weights with `ModelBudget::voice_stt_model_bytes` and `ResourceManager` pressure rejection (`Elevated`/`Critical`).
4. Run `whisper.cpp tiny.en q5_1` latency/RAM benchmarks on PS5 Zen 2 (FW 14.42) before considering `base.en`.
5. **Wait for Phase 2.7B FW 14.42 `probe-audio-out` results and user approval before starting Phase 2.7D.**
