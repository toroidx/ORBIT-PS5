# ORBIT Phase 2.7A — Audio Architecture & Hardware Capability Audit

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Version (unchanged):** `ORBIT_VERSION "0.2.3"` · `contentVersion "01.002.003"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target Hardware:** PlayStation 5 Digital Edition (non-Pro) · Firmware **14.42**  
**Scope:** **AUDIT ONLY.** Zero implementation changes, zero new dependencies, zero patch/Target A/GGUF/version changes.

> **Evidence Classification Key** (used throughout this document):
> - **[REPO]** — Directly verified in the current `main` branch source tree (exact file & line cited).
> - **[UPSTREAM]** — Documented by upstream PS5LM (`v0.13.0`) on FW ≤13.60 (not re-verified on FW 14.42).
> - **[3P-ABI]** — Third-party homebrew/emulator empirical ABI evidence (e.g., `PS5_PayloadSDK`, `ps5-audio-decoding-research`, `AnyPS5`, `shadPS4`). **Not** an official Sony SDK guarantee.
> - **[HOST]** — Verified on desktop x86-64 Linux.
> - **[UNVERIFIED-14.42]** — Requires real execution and log capture on PS5 FW 14.42.
> - **[OFFICIAL]** — Official Sony Interactive Entertainment SDK documentation (none publicly accessible; NDA-restricted).

---

## 1. Existing ORBIT Audio Architecture `[REPO]`

Direct inspection of `main` confirms ORBIT has **clean abstract audio interfaces and UI sound playback**, but **zero microphone capture, zero VAD, zero STT, zero TTS, and zero raw PCM speech playback** implemented today:

| Layer / File | Current State | Evidence |
| :--- | :--- | :--- |
| `orbit-ps5/src/core/types.hpp:10–29` | Defines `CoreState` enum: `Idle`, `Listening`, `Thinking`, `Speaking`. | Ready for voice state UI/core animation. |
| `orbit-ps5/src/platform/platform_interfaces.hpp:33` | Defines `InputAction::ToggleVoiceInput`. | Enum exists; not currently bound to any DualSense button in `Ps5InputAdapter::push_snapshot()`. |
| `orbit-ps5/src/platform/platform_interfaces.hpp:69–91` | Defines abstract `IAudioOutput` (`is_supported()`, `init()`, `play_pcm16_stereo()`, `shutdown()`) and `IAudioInput` (`is_supported()`, `init()`, `start_capture()`, `stop_capture()`, `read_pcm16_mono()`, `shutdown()`). | Cleanly decoupled portable C++17 interfaces. **Note:** `IAudioOutput` takes interleaved **stereo** PCM16 (`play_pcm16_stereo`); `IAudioInput` returns **mono** PCM16 (`read_pcm16_mono`). No sample-rate query, mute-state query, or non-blocking buffer-space API exists yet. |
| `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp:24–43, 71–74` | `NullAudioOutput` and `NullAudioInput` stubs (`is_supported() == false`, no `libSce*` headers/calls). | Intentionally refuses to invent `libSceAudioOut` / `libSceAudioIn` signatures. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.hpp:76–106` & `.cpp:42–97` | `Ps5AudioOutput` (`is_supported() == false`, `play_pcm16_stereo()` returns `false`, `emit_state_cue()` forwards `CoreState` to optional callback) and `Ps5AudioInput` (`is_supported() == false`, `start_capture()` returns `false`, `read_pcm16_mono()` returns `0`). | Honest placeholder adapters wired into `Ps5PlatformBridge`. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp:399–404, 1821–1822, 2641` | Calls `platform_.audio_output().init()`, `audio_input().init()`, logs failure notes, emits state cues via `emit_state_cue()`, and shuts both down on `OrbitApp::shutdown()`. | Lifecycle hooks already exist and are safe when unsupported. |
| `source/ps5lm/PS5LM-main/ps5/app/main.cpp:76, 1459–1470, 1701–1711` | Uses `hui::ps5::AudioOut audio_out`, `hui::audio::Mixer mixer`, and `hui::audio::SoundBank sounds` from CI-only submodule `third_party/ps5-homebrew-ui`. Since Phase 2.6E, `models.settings.sounds` defaults to `false` (`settings.hpp:21`) and `audio_out.start(mixer)` is **lazy-initialized** only when the user enables `sounds`. | **Only working PS5 audio path today.** Plays pre-baked UI event WAVs (`48 kHz mono` per `ps5/app/assets/audio/sfx/NOTICE.txt:3`). |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ui_state.hpp:868–872` | `SoundPolicy`: `default_sounds_enabled() == false`, `allow_navigation_cue() == false`, `allow_event_cue(bool)`. | Phase 2.6E policy keeps navigation silent; only `Cue::notify` and `Cue::complete` remain in `dashboard.cpp:1008,1017`. |
| `source/ps5lm/PS5LM-main/scripts/verify-orbit-artifact.sh:116–128` | Asserts all 12 `.wav` files + `NOTICE.txt` exist under `assets/audio/sfx/glass/`. | Bundled SFX assets must remain until verifier is intentionally updated. |
| `source/ps5lm/PS5LM-main/scripts/build-app.sh:142, 248–285, 323–360` | Cross-compiles for `-target x86_64-sie-ps5` (`znver2`: AVX2/SSE4.2/FMA/F16C/BMI2, no AVX-512), compiles `third_party/ps5-homebrew-ui/src/{audio,platform/ps5}` into `libps5lm_kit.a`, creates manual stubs for `libSceAgc`, `libSceAgcDriver`, `libSceAmpr`, `libSceMouse`, and links `--as-needed "$sdk"/target/lib/*.so`. | **No** `libSceAudioIn` manual stub exists; **no** audio-in flags exist. `llama.cpp` compiles with `-DGGML_OPENMP=OFF -DGGML_VULKAN=ON` (`build-app.sh:97`). |
| `orbit-ps5/Makefile` & `orbit-ps5/CMakeLists.txt` | Pure portable C++17 core (`CORE_SRCS`), zero audio libraries linked, zero voice source files. | Clean separation from PS5-specific APIs. |
| `orbit-ps5/src/core/resource_manager.hpp:50–80` | `ModelBudget` tracks weights, `mmproj`, KV, state, reserve, UI, vision, knowledge, and memory budgets — **no** `voice_*` budget fields yet. `CleanupRegistration` & `PressureLevel` (`Unknown`, `Normal`, `Elevated`, `Critical`) exist and are thread-safe. | Ideal existing seam for Phase 2.7 voice budgeting and eviction hooks. |

*Note:* `docs/BUILDING.md` does not exist at repo root; the build guide resides at `source/ps5lm/PS5LM-main/docs/BUILDING.md`. Also, `source/ps5lm/PS5LM-main/patches/sdk/` contains 5 heap/platform patches (`0001`–`0005`), **none** of which touch audio.

---

## 2. Verified PS5 API Findings (`libSceAudioIn` & `libSceAudioOut`)

### 2.1 Microphone Input (`libSceAudioIn`) `[3P-ABI / UNVERIFIED-14.42]`
No official Sony headers or documentation are publicly available `[OFFICIAL: NDA-restricted]`. Public homebrew/compatibility-layer references (`renan-marcel/PS5_PayloadSDK` / John Törnblom's `ps5-payload-sdk` lineage, `mihawk-99/PS5_PayloadSDK` fork, `AnyPS5`, `shadPS4`) provide **empirical ABI evidence** that PS5 retains the Orbis-lineage `libSceAudioIn` userland PRX module with the following entry points:

| Function | Observed Role `[3P-ABI]` | Key Parameters / Notes | Confidence |
| :--- | :--- | :--- | :---: |
| `sceAudioInInit()` | Initializes the AudioIn subsystem | Called once before opening ports; returns `int` status (`0` on success / `<0` error). | Medium-High (`[3P-ABI]`) |
| `sceAudioInOpen(...)` | Opens a capture port for a user/input device | Empirical Orbis/PS5 signature: `(userId, type, index, len, freq, param)` returning port handle `>= 0` or negative error. Common `freq` values: `16000` or `48000` Hz; `param` selects sample format (e.g., signed 16-bit PCM mono). Exact enum numeric values **must** be checked against the installed `ps5-payload-sdk` header/firmware in CI and on hardware. | Medium (`[3P-ABI]`) |
| `sceAudioInInput(handle, dest)` | Blocking read of one PCM grain into `dest` | Copies `len` frames into caller-supplied buffer. Runs on a dedicated thread so it never stalls UI or HTTP workers. | Medium-High (`[3P-ABI]`) |
| `sceAudioInGetSilentState(handle)` | Queries whether the input port is currently silent/muted | Returns non-zero/flags when muted (e.g., DualSense hardware mute button or no active mic). Exact bitfield semantics vary across community notes — must be logged verbatim on FW 14.42. | Medium (`[3P-ABI]`) |
| `sceAudioInClose(handle)` | Releases the open capture port | Must be called on stop, mute-abort, and safe app exit. | Medium-High (`[3P-ABI]`) |

### 2.2 Audio Output (`libSceAudioOut`) `[REPO / UPSTREAM / 3P-ABI]`
- `main.cpp:76, 1460` already compiles and links against `hui::ps5::AudioOut` (from CI-only `third_party/ps5-homebrew-ui`) using `libSceAudioOut`.
- `source/ps5lm/PS5LM-main/ps5/app/assets/audio/sfx/NOTICE.txt:3` confirms UI sounds are **48 kHz mono** WAVs mixed by `hui::audio::Mixer`.
- Public PS5 homebrew & `ps5-audio-decoding-research` (BlackBearReloaded) confirm `libSceAudioOut` supports `48000 Hz` linear PCM (16-bit int / float), stereo and 8-channel surround ports, and distinct port types:
  - **`MAIN` / `BGM` / `VOICE`:** Normal console output routing (HDMI TV / receiver / USB or 3.5 mm headset per system audio setting).
  - **`PADSPK` (DualSense Controller Speaker):** Separate port type with distinct routing/permission/volume behavior; **NOT** interchangeable with `MAIN`, and **unverified** on ORBIT / FW 14.42.
- `ps5-audio-decoding-research` focuses primarily on **AJM (Audio Job Machine) hardware decoding and surround/bitstream output** for media/streaming (`ProsperoLight` / `ProsperoTV`). **ORBIT does NOT need AJM** for offline voice TTS/STT, which operates natively in linear PCM.

---

## 3. SDK and Import-Stub Availability `[REPO / CI-ONLY]`

| Item | Present in This Workspace? | Notes |
| :--- | :---: | :--- |
| `ps5-payload-sdk` (`target/lib/*.so`, headers) | **No** (fetched only in CI) | `build-app.sh:360` passes `--as-needed "$sdk"/target/lib/*.so`. |
| `third_party/ps5-homebrew-ui` (`audio_out.hpp`, `src/audio/`) | **No** (CI submodule) | Contains working `AudioOut` wrapper used by `main.cpp`. |
| Manual `libSceAudioIn` stub in `build-app.sh` | **No** | Only `libSceAgc`, `libSceAgcDriver`, `libSceAmpr`, and `libSceMouse` have generated stubs (`build-app.sh:291–331`). |
| Grep across `orbit-ps5/`, `source/ps5lm/`, `scripts/` for `AudioIn` / `sceAudioIn` / `libSceAudioIn` | **0 matches** (except honest comments/stubs in `ps5_entry_stub.cpp`, `platform_interfaces.hpp`, `README.md`) | Confirmed zero implementation or header exists in repo today. |

**Can a missing `libSceAudioIn` stub be supplied safely?**
- **Technically yes for linking** (following `build-app.sh:323–331`'s `libSceMouse` pattern: a small `-fPIC --shared -soname libSceAudioIn.prx` stub naming exact exported symbols, passed to `ps5-native-tool link --stub`), **ONLY AFTER** inspecting the pinned CI SDK's `target/lib/` first to verify whether `libSceAudioIn.so` already exists there!
- **Never copy another SDK wholesale** and **never guess NID/signature/enum values without verifying against the pinned `PS5_PayloadSDK` fork or real FW 14.42 probe output.** A wrong function prototype or unverified port/enum constant can return garbage errors, deadlock, or crash the title.

---

## 4. Microphone Capture Feasibility `[3P-ABI / UNVERIFIED-14.42]`

| Question | Assessment | Confidence |
| :--- | :--- | :---: |
| Does the current CI SDK expose `libSceAudioIn`? | **Unknown until inspected in CI** — not present in workspace. First check `$sdk/target/lib/` in GitHub Actions or local Docker. | Low (uninspected) |
| Can capture work in a launched homebrew title (`PPSA94700`)? | **Plausible, unverified on FW 14.42.** Community reports (`@mihawk-99` lineage) indicate `sceAudioIn` works for DualSense mic capture in some homebrew titles/ports, typically lower FW ≤13.60. FW 14.42 sandbox/permission checks are **untested**. | Low-Medium |
| Is the system-selected input device accessible? | Expected via the default `VOICE`/system input port type (`sceAudioInOpen` with `userId` of foreground user), subject to FW 14.42 testing. | Low-Medium |
| Can the DualSense built-in microphone be selected explicitly? | Reported possible via specific `SCE_AUDIO_IN_TYPE` + device index values (`[3P-ABI]`), **NOT** guaranteed if a headset/USB mic is attached or if system audio routing overrides it. | Low |
| How is the DualSense mic mute button / system mute exposed? | `sceAudioInGetSilentState(handle)` + zeroed/silent PCM buffers (`[3P-ABI]`). Must test actual mute-button toggle behavior on FW 14.42 and treat **both** non-zero silent-state flag **and** user setting as hard mute gates. | Medium-Low |
| Firmware 14.42 compatibility evidence? | **NONE.** Zero FW 14.42 logs exist for `libSceAudioIn` in this repository. | **Unverified** |

**Recommendation:** Build an **isolated, read-only Phase 2.7B hardware probe** (logging exact `sceAudioIn*` return codes, `sceAudioInGetSilentState()` values across mute/unmute, sample rate, grain size, and RMS peak level without saving audio) **before** integrating STT into ORBIT! Keep a **LAN / phone client voice fallback** (`orbit-client` Web Speech / audio upload) on the roadmap so voice works even if FW 14.42 blocks `libSceAudioIn`.

---

## 5. Audio Output Feasibility `[REPO / UPSTREAM / 3P-ABI]`

| Aspect | Finding |
| :--- | :--- |
| **Normal PS5 Output (TV / HDMI / Headset)** | **High feasibility.** `hui::ps5::AudioOut` is already linked and built in ORBIT's CI cross-build (`main.cpp:76, 1460`). *(Runtime playback of ORBIT's event SFX on FW 14.42 should be logged explicitly since Phase 2.6E defaulted `sounds = false`.)* |
| **Sample Rate & Format** | Native mixer rate is **48,000 Hz** linear PCM (`NOTICE.txt:3`; `[3P-ABI]` PS5 hardware mixer standard). TTS engines outputting 16 kHz / 22.05 kHz / 24 kHz mono PCM **must** be resampled cleanly to **48 kHz** (simple linear or windowed-sinc resampler in ~50 lines of portable C++ — zero external deps!) and duplicated/panned to stereo if using `IAudioOutput::play_pcm16_stereo`. |
| **Buffering & Latency** | Typical `libSceAudioOut` grain sizes are 256–1024 frames at 48 kHz (5.3–21.3 ms/grain); a bounded **200–500 ms** ring buffer absorbs TTS synthesis jitter without stalling the UI or LLM loop. |
| **Device Lifecycle** | Open lazily on first speech/sound request (matching Phase 2.6E's lazy `audio_ready` pattern in `main.cpp:1701`); prefer feeding synthesized PCM into `hui::audio::Mixer` (zero duplicate port conflict!) unless hardware testing proves a separate `VOICE` port is cleaner. Close cleanly before `sceSystemServiceLoadExec` restart/exit. |
| **DualSense Controller Speaker (`PADSPK`)** | **Separate, optional, UNVERIFIED.** Uses a distinct port type and requires separate hardware testing for volume, muting, routing, and coexistence with headset mode. **Do NOT make DualSense speaker required for Phase 2.7.** Default output must be normal PS5 system audio (`MAIN`/mixer). |

---

## 6. Offline Speech-to-Text (STT) Comparison

*Note on PS5 CPU:* PS5 uses an 8-core **AMD Zen 2** (`x86_64-sie-ps5` / `-target-cpu znver2` with **AVX2, SSE4.2, FMA, F16C, BMI2**; **no AVX-512**; `build-app.sh:142`). `llama.cpp` compiles with **`-DGGML_OPENMP=OFF`** and **no** ARM deps apply.

| Engine | Model / Quant | Disk Size | Est. Runtime RAM | CPU / Latency Notes (x86-64 AVX2, 2–4 threads) | Streaming? | C/C++ Integration & PS5 Cross-Compile | License |
| :--- | :--- | :---: | :---: | :--- | :---: | :--- | :--- |
| **`whisper.cpp` (recommended primary)** | `tiny.en` `q5_1` | ~32 MB | ~150–200 MB | Fastest Whisper option; ~0.1–0.3 s encode + decode on 4 desktop AVX2 cores for short utterance *(PS5 Zen 2 unmeasured; reserve threads away from UI/HTTP)* | Chunked / VAD-gated (30 s window padded internally) | Pure C/C++ (`ggml` CPU backend). **CRITICAL BUILD HAZARD:** embeds its own `ggml` — will collide with `llama.cpp`'s `ggml` in `llvm-pie.elf` unless sharing `d2bceda3d`'s `ggml` OR isolated via `llvm-objcopy --keep-global-symbols` (same trick as `gl_api.o`!). Disable `-DGGML_VULKAN=OFF -DGGML_OPENMP=OFF`. | **MIT** |
| **`whisper.cpp`** | `base.en` `q5_1` / `q8_0` | ~57–82 MB | ~250–350 MB | Better accuracy on game terms/accents; ~12–20× real-time on desktop AVX2 (4 cores); unmeasured on PS5 | Chunked / VAD-gated | Same as above. Good optional upgrade if RAM permits. | **MIT** |
| **`whisper.cpp`** | `small.en` `q5_1` | ~180–190 MB | ~500–600 MB | High accuracy, **heavy** alongside a 9B LLM + KV cache (`~1 GiB` free direct pool) | Chunked / VAD-gated | Too heavy as default while 9B/27B LLM is loaded; viable only in text-fallback or 0.8B/4B mode. | **MIT** |
| **Vosk (Kaldi)** | `vosk-model-small-*` | ~40–50 MB | ~300 MB | True low-latency streaming; weaker accuracy on noisy/unconstrained gaming vocabulary vs Whisper | **Yes (native streaming)** | **Poor PS5 cross-compile fit:** requires cross-compiling Kaldi + **OpenFst** (heavy C++ template/autotools chain, dynamic libs) + BLAS against PS5 `libc.prx`. High maintenance risk. | **Apache-2.0** (some older models AGPL) |
| **Sherpa-ONNX (Zipformer/Paraformer)** | Small streaming INT8 | ~30–100 MB | ~150–300 MB | Strong streaming latency & accuracy | **Yes** | **High cross-compile friction:** requires cross-compiling **ONNX Runtime** for `x86_64-sie-ps5` (FreeBSD-like target with custom `libc.prx`, no standard POSIX thread/dlopen assumptions). | **Apache-2.0** |

**STT Verdict:** **`whisper.cpp` (CPU-only, `GGML_VULKAN=OFF`, `GGML_OPENMP=OFF`)** with **`tiny.en q5_1` (~32 MB / ~150–200 MB RAM)** (or multilingual `tiny q5_1` if Turkish/non-English is needed, or `base.en q5_1` on larger headroom) is the **only practical, low-dependency, MIT-licensed native PS5 STT option**. **Must** run **CPU-only** so it never touches RADV GPU memory or competes with `llama.cpp`'s single-slot Vulkan queue, and **must** solve `ggml` symbol isolation up front during CI build setup!

---

## 7. Offline Speech Synthesis (TTS) Comparison

| Engine | Model Size | Est. Runtime RAM | Voice Quality | Streaming? | C/C++ & PS5 Cross-Compile | License |
| :--- | :---: | :---: | :--- | :---: | :--- | :--- |
| **CMU Flite (recommended Tier-0 fallback / smoke test)** | ~2–5 MB (compiled C voices) | **< 5–10 MB** | Robotic / intelligible formant-diphone | Sentence/chunk streaming | **Excellent.** Pure ANSI C, zero external dependencies, trivial cross-compile with `ps5cc`, static linking safe. | **MIT/BSD-style** |
| **eSpeak NG (lightweight fallback / Piper front-end)** | ~2–5 MB (all 100+ languages) | **< 5 MB** | Very robotic (formant) | Instant low-latency streaming | **Good.** Pure C, minimal deps (watch `pcaudiolib`/`sonic` — disable them, emit raw PCM callback only). Needs `espeak-ng-data` copied to title assets. | **GPL-3.0** *(compatible with PS5LM/ORBIT GPL-3.0-or-later binary)* |
| **Piper TTS (`rhasspy/piper` archived / `OHF-Voice/piper1-gpl` active)** | ~50–65 MB per `.onnx` medium voice | ~35–150+ MB *(ONNX Runtime arena allocator)* | **High / natural human prosody** | Sentence-boundary chunked synthesis | **Hard (PS5 blocker risk):** depends on **ONNX Runtime** + `espeak-ng` (`piper-phonemize`). Cross-compiling ONNX Runtime to `x86_64-sie-ps5` / `libc.prx` is a major unverified effort. | **MIT** (`rhasspy/piper`, archived) / **GPL-3.0-or-later** (`piper1-gpl`) + check each voice dataset license |
| **Kokoro-82M (via ONNX)** | ~163 MB (FP16) / ~326 MB (FP32) + assets | ~400 MB–1.5 GB | Very high | Sentence-chunked | **Hard:** same ONNX Runtime cross-compile blocker + heavier RAM footprint than Piper. | **Apache-2.0** (weights) |

**TTS Verdict (Two-Tier Strategy):**
1. **Immediate Phase 2.7 native bring-up:** Start with **`CMU Flite`** (or `eSpeak NG` raw-PCM-only build if multilingual/Turkish phonemes are needed — note both are tiny `<5 MB` RAM and pure C, zero ONNX Runtime risk!). This proves end-to-end offline voice output and latency on FW 14.42 safely without blowing RAM.
2. **Future high-quality neural TTS upgrade (optional, gated):** Spike **ONNX Runtime cross-compilation for `x86_64-sie-ps5`** separately. Only adopt **Piper** (with strict arena-memory cap and unloaded-when-idle lifecycle) **if** ONNX Runtime compiles cleanly, stays under ~150 MB peak RAM, and doesn't starve LLM inference.
3. **Zero online TTS by default.** LAN phone client (`orbit-client`) may optionally use browser `speechSynthesis` in the future.

---

## 8. Resource Budget Estimates (`12.1875 GiB` Direct Pool + `256 MiB` Flexible Pool)

*Important:* Direct pool (`12.1875 GiB`) and flexible pool (`256 MiB`, `param.json:23`) figures are from `[UPSTREAM]` PS5LM (non-Pro PS5, FW ≤13.60) and `docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md:87–98`. Exact FW 14.42 free headroom is **`[UNVERIFIED-14.42]`**.

| Voice Component | Estimated Allocation | Memory Pool | Lifecycle |
| :--- | :---: | :--- | :--- |
| PCM capture ring buffer (16 kHz mono PCM16, 15 s max utterance) | **480 KiB** (`0.47 MiB`) | CPU heap | Always bounded; zero disk writes. |
| Energy/ZCR VAD working state (portable C++17, zero ML model) | **< 16 KiB** | CPU heap | Always tiny. |
| Resampler + output ring buffer (48 kHz stereo PCM16, 500 ms) | **96 KiB** (`0.09 MiB`) | CPU heap | Allocated only while speaking/active. |
| Worker thread stacks (capture + STT + TTS, 3 threads × 1–2 MiB) | **3–6 MiB** | Flexible / stack | Created on demand or idle-parked. |
| **`whisper.cpp` `tiny.en q5_1` weights + KV/encode scratch** | **~150–220 MiB** | CPU heap (CPU-only!) | **UNLOADED until voice session starts**; evicted immediately on `Elevated`/`Critical` pressure. |
| **`whisper.cpp` `base.en q5_1` (optional tier)** | **~250–350 MiB** | CPU heap (CPU-only!) | Allowed **only** under `Normal` pressure with sufficient measured free RAM. |
| **`Flite` / `eSpeak NG` TTS (Tier-0)** | **~3–10 MiB** | CPU heap | Safe to keep resident or lazy-load. |
| **`Piper` TTS (optional future neural tier)** | **~100–200 MiB** | CPU heap | **UNLOADED when idle**; requires `Normal` pressure + ONNX Runtime arena cap. |

### Simultaneous LLM + Voice Headroom Reality Check
- **`Qwen3.5-9B` (+ optional `mmproj`)** leaves **`~0.9–1.3 GiB`** free in the upstream `12.1875 GiB` direct pool — and on PS5 unified memory, **CPU heap growth competes with total physical memory**.
- **`Qwen3.5-4B` / `0.8B`** leaves **`~3.2+ GiB`** headroom — comfortably fits `whisper.cpp tiny/base` + `Flite`/`eSpeak NG` (and even `Piper` later).
- **Mandatory Policy:** **STT and TTS neural models MUST remain unloaded until a voice interaction begins**, and **strictly serialize with GPU/background observation work**! Under `PressureLevel::Elevated` or `Critical`, `ResourceManager` rejects new voice-model loads, cancels active voice processing, and runs cleanup hooks to unload STT/TTS weights immediately. Ordinary text chat remains completely unaffected.

### `ResourceManager` Integration Design (No Code Changes in 2.7A)
When Phase 2.7C–2.7E begins, extend `ModelBudget` (`orbit-ps5/src/core/resource_manager.hpp:50–80`) with **explicitly budgeted** (non-measured!) fields:
- `voice_pcm_buffer_bytes`
- `voice_stt_model_bytes`
- `voice_tts_model_bytes`
Register a named cleanup callback (`"voice_subsystem"`) via `ResourceManager::register_cleanup_callback()` so `Elevated`/`Critical` transitions cancel active capture, free STT/TTS scratch, and unload inactive neural models cleanly without holding the `ResourceManager` mutex.

---

## 9. Recommended Modular Offline Voice Architecture

```text
[DualSense / USB Mic (optional libSceAudioIn)]      [Phone LAN Fallback (future)]
                │                                              │
                ▼                                              │
   IAudioInput (dedicated Capture Thread)                      │
     • Push-to-talk gated + system mute gate                   │
     • Immediate stop on cancel / exit / mute                  │
                │                                              │
                ▼                                              ▼
   Bounded PCM16 Ring Buffer (16 kHz mono, max 15 s = 480 KiB, RAM-only)
                │
                ▼
   Lightweight Energy/ZCR VAD (no neural model; trims silence/leading padding)
                │  (on push-to-talk release or silence end)
                ▼
   STT Worker Thread — WhisperCppSttEngine (CPU-only, isolated ggml symbols)
     • Model lazy-loaded (tiny.en q5_1 default), unloaded on idle/pressure
     • Cancellable via std::shared_ptr<std::atomic<bool>>
     • Emits UTF-8 transcript (never auto-persists raw audio!)
                │
                ▼
   Existing OrbitApp / ConversationManager (exact same path as typed text chat!)
     • Memory, Game Knowledge, Personality, ResourceManager ticket all reused
                │
                ▼  (sentence-chunked streaming response text)
   TTS Worker Thread — Flite / eSpeak NG (Tier-0) [or future Piper (Tier-1)]
     • Outputs PCM -> portable 48 kHz resampler -> bounded 500 ms ring buffer
     • Cancellable mid-sentence (barge-in / Circle / new prompt)
                │
                ▼
   IAudioOutput -> hui::audio::Mixer / libSceAudioOut (normal PS5 audio output)
     • DualSense speaker (PADSPK) disabled unless separately verified on 14.42
```

### Threading, Backpressure & Safety Rules
- **Same application process**, **independently managed C++17 portable interfaces** (`IVoiceActivityDetector`, `ISpeechToText`, `ITextToSpeech`, `VoiceSessionController`) owned by `OrbitApp`, decoupled from `dashboard.cpp` and PS5 headers so all logic is host-unit-testable!
- **Dedicated worker threads** (capture, STT, TTS) communicate exclusively via bounded lock-free/mutex ring buffers and `std::shared_ptr<std::atomic<bool>>` cancellation flags (reusing ORBIT's existing cancellation pattern from `ObservationController` and `OpenAiHttpProvider`).
- **Backpressure:** Capture ring buffer drops oldest/stops cleanly when 15 s cap hits (auto-submit or stop with honest UI notice); TTS buffers block/yield cleanly on 500 ms cap and abort immediately on cancel.
- **Shutdown & Exit:** `OrbitApp::shutdown()` and Phase 2.6E's `Exit ORBIT?` flow (`main.cpp`) must stop capture → set cancel flags → join voice threads (bounded timeout) → close `AudioIn` handle → unload STT/TTS → close `AudioOut` **before** `sceSystemServiceLoadExec("exit", nullptr)`.
- **Text chat always works:** If `AudioIn`, STT, TTS, or `AudioOut` is unavailable, disabled, muted, or rejected by `ResourceManager`, ORBIT degrades cleanly to normal text chat with an honest UI status label.

---

## 10. Privacy & User Interaction Recommendations

1. **Push-to-Talk (PTT) by default** (e.g., hold/toggle a dedicated non-conflicting button — never always-on hotword/wake-word listening in Phase 2.7!).
2. **Unmistakable live indicator:** Distinct `CoreState::Listening` (cyan/active mic indicator) vs `CoreState::Thinking` (STT/LLM processing) vs `CoreState::Speaking` (TTS playback). Show clearly when the mic is **actually capturing** vs when captured audio is being **processed**.
3. **Hard respect for system microphone mute:** Poll `sceAudioInGetSilentState()` (plus user mute toggle); immediately stop/refuse capture and show `"Mic muted"` if muted.
4. **Immediate cancellation:** Releasing/cancelling (e.g., Circle while listening/speaking) immediately stops capture, zeros/discards the PCM ring buffer, cancels STT/TTS workers, and returns to `Idle`.
5. **Zero automatic audio persistence:** Raw PCM stays **strictly in volatile RAM** and is wiped on submit/cancel/exit. No `.wav`/`.pcm` files written to `/data/ORBIT/` unless a user explicitly invokes a future diagnostic capture mode.

---

## 11. Firmware 14.42 Risks & Proposed Phase 2.7B–2.7F Sequence

### Key FW 14.42 Risks
- `libSceAudioIn` PRX may be missing from the pinned CI SDK's stub directory, restricted inside launched title sandboxes on FW 14.42, or use altered enum/handle semantics.
- DualSense hardware mute button & headset plug/unplug events may alter `sceAudioInGetSilentState()` or invalidate open capture handles.
- CPU thread contention between `whisper.cpp` and `llama-server` / RADV submit thread / 60 fps UI could cause audio underruns or slower token generation.
- `ggml` symbol collision between `whisper.cpp` and `third_party/llama.cpp` inside `build-app.sh` (must be solved identically to `stbi_*` / Mesa `gl_api.o` with a fail-closed `llvm-nm` guard).
- Unified-memory pressure while `Qwen3.5-9B` + `mmproj` + `whisper.cpp` coexist.
- ONNX Runtime cross-compilation for `x86_64-sie-ps5` / `libc.prx` (if Piper is pursued later).

### Proposed Phase 2.7B–2.7F Sequence *(Increment to `0.2.4` / `01.002.004` only when Phase 2.7B implementation starts, per versioning policy)*

| Subphase | Deliverable | Hardware Gate? |
| :--- | :--- | :---: |
| **2.7B — SDK Audit & Isolated Audio Probe** | Inspect CI SDK `target/lib/` for `libSceAudioIn.so`. Add isolated `AudioIn`/`AudioOut` diagnostic probe logging handle open, sample rate, grain size, mute-state changes, RMS peak, and `AudioOut` test tone (zero audio saved). | **YES — FW 14.42 test** |
| **2.7C — Portable Voice Core (`orbit-ps5`)** | Implement bounded PCM16 ring buffer, energy/ZCR VAD, 16→48 kHz resampler, `IVoiceActivityDetector`/`ISpeechToText`/`ITextToSpeech`, `VoiceSessionController` (PTT, mute gate, cancel, zero persistence), `ResourceManager` voice budget fields & cleanup hook, + host tests with synthetic PCM. | Host-only (`-Werror`) |
| **2.7D — Offline STT (`whisper.cpp` CPU-only)** | Integrate `whisper.cpp` (`GGML_VULKAN=OFF`, `GGML_OPENMP=OFF`, `ggml` symbol isolation + `llvm-nm` guard) with lazy load/unload of `tiny.en q5_1` (optional `base.en q5_1`). Measure real Zen 2 latency & RAM on FW 14.42. | **YES — FW 14.42 perf** |
| **2.7E — Offline TTS & PS5 Output** | Integrate **Tier-0** `CMU Flite` (or `eSpeak NG` raw PCM) feeding `hui::audio::Mixer` / `IAudioOutput` with sentence-chunked streaming and mid-sentence cancel. Optionally spike `Piper` / ONNX Runtime separately. | **YES — FW 14.42 test** |
| **2.7F — Native UI Integration & Polish** | Wire PTT, mic-active/processing/speaking indicators, mute notice, Settings → Voice (enable, PTT mode, model/voice picker, unload idle), safe exit teardown, and verify full fallback to text chat when disabled/unavailable. | **YES — FW 14.42 UX** |

---

## 12. Sources & Confidence Summary

| Source | Type | Key Finding | Confidence |
| :--- | :---: | :--- | :---: |
| `orbit-ps5/src/platform/platform_interfaces.hpp`, `ps5_entry_stub.cpp`, `orbit_ps5_adapter.{hpp,cpp}`, `main.cpp`, `build-app.sh`, `resource_manager.hpp`, `orbit_ui_state.hpp`, `settings.hpp` | `[REPO]` | Exact existing audio interfaces, lazy `AudioOut` path, `znver2` flags, missing `AudioIn` stub, `ResourceManager` hooks, `SoundPolicy`. | **High** |
| `source/ps5lm/PS5LM-main/docs/BUILDING.md`, `docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md` | `[UPSTREAM]` | `12.1875 GiB` direct pool, `256 MiB` flexible pool, `~0.35 GiB` UI overhead, `GGML_OPENMP=OFF`, `gl_api.o` isolation pattern. | **High** (≤13.60) / **Unverified** (14.42) |
| `renan-marcel/PS5_PayloadSDK` / John Törnblom `ps5-payload-sdk` / `mihawk-99` fork | `[3P-ABI]` | Orbis-lineage `libSceAudioOut` & community `libSceAudioIn` usage patterns. | **Medium** |
| `blackbearreloaded/ps5-audio-decoding-research` | `[3P-ABI]` | AJM hardware decoding & `libSceAudioOut` multichannel/passthrough pathways (confirms AJM unnecessary for ORBIT PCM voice). | **Medium-High** |
| `AnyPS5` / `shadPS4` reverse-engineered `libSceAudioIn` references | `[3P-ABI]` | Empirical signatures/roles for `sceAudioInInit`, `sceAudioInOpen`, `sceAudioInInput`, `sceAudioInGetSilentState`, `sceAudioInClose`. | **Medium** (not official Sony docs) |
| `whisper.cpp` (MIT), `Vosk` (Apache-2.0), `Sherpa-ONNX` (Apache-2.0), `CMU Flite` (MIT/BSD), `eSpeak NG` (GPL-3.0), `rhasspy/piper` (MIT, archived) / `OHF-Voice/piper1-gpl` (GPL-3.0-or-later), `Kokoro-82M` (Apache-2.0) | Public OSS specs | Model sizes, RAM estimates, SIMD/dependency requirements, licenses. | **High** (desktop) / **Unverified** (PS5 Zen 2) |

---

## Unresolved Questions Requiring FW 14.42 Hardware Experiments

1. Does the pinned CI `PS5_PayloadSDK` fork already ship `libSceAudioIn.so` and headers in `target/lib/` and `include/`, or is a verified import stub required?
2. Do `sceAudioInInit()` and `sceAudioInOpen()` succeed inside the launched homebrew title sandbox (`PPSA94700`) on **FW 14.42**?
3. Which exact `type` / `index` / `freq` / `param` values capture the **DualSense built-in microphone** vs a USB/3.5 mm headset, and what happens when headsets are plugged/unplugged mid-session?
4. What exact return value/bitmask does `sceAudioInGetSilentState()` emit when the DualSense hardware mute button is toggled on/off on **FW 14.42**?
5. What is the real-world RMS noise floor, gain, and echo profile of the DualSense mic while TV speakers play ORBIT's TTS output?
6. Can `hui::ps5::AudioOut` (48 kHz) play dynamically generated streaming PCM reliably without underruns or pops on FW 14.42 while `llama-server` generates tokens?
7. What exact CPU latency and RAM footprint does `whisper.cpp tiny.en q5_1` (2 vs 4 threads, CPU-only, no OpenMP) achieve on PS5 Zen 2 during and alongside `Qwen3.5-0.8B` / `4B` / `9B`?
8. What is the exact measured `sceKernelGetDirectMemorySize()` and free direct/flexible memory on **FW 14.42** with the 4-tab Phase 2.6E UI running?
9. Is DualSense controller speaker (`PADSPK`) accessible and cleanly routable inside `PPSA94700` on **FW 14.42**, and does it merit optional support?
