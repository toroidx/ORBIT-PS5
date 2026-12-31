# ORBIT Phase 2.7B — Pinned SDK Audio Audit & Isolated Hardware Probe Report

**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`  
**Version:** `ORBIT_VERSION "0.2.4"` · `contentVersion "01.002.004"` · Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Target Hardware:** PlayStation 5 Digital Edition (non-Pro) · Firmware **14.42**  
**Scope:** Version bump (`0.2.3` → `0.2.4`), direct binary/source audit of the pinned PS5 SDK, and isolated metadata-only AudioIn/AudioOut diagnostic probe. **Zero STT, TTS, voice chat, Whisper/Piper/Flite/eSpeak dependencies, GGUFs, patch changes, or raw audio persistence.**

---

## 1. Executive Summary

1. **Version bumped cleanly:** `ORBIT_VERSION "0.2.4"` and `param.json` `contentVersion "01.002.004"` (`PS5LM_VERSION` aliased to `ORBIT_VERSION`, `PPSA94700` and `UP9000-PPSA94700_00-ORBITCOMPANION01` preserved).
2. **Definitive Pinned SDK Audit (First-Hand Binary & Source Inspection):**
   - Pinned SDK chain verified from `.github/workflows/orbit-ps5-crossbuild.yml`, `scripts/setup-ps5-deps.sh`, `scripts/build-orbit-ps5.sh`, `source/ps5lm/PS5LM-main/patches/sdk/BASE`, `mihawk-99/PS5_Vulkan @ f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed` (`tools/setup-native-dependencies.sh`), and `mihawk-99/PS5_PayloadSDK @ b83202be73e930050e00de0f1b4d9ec46c0391bf` (`platform/tools/setup-sdk.sh`):
     - Base release archive: `ps5-payload-dev/sdk` **`v0.42`** (`ps5-payload-sdk.zip`, 8,816,075 bytes, **SHA-256 verified**: `8cfbc7cd5811e719eb4f0c47eea668d3dc7b40bc8ab11c4a5031d40c23ec02da`).
     - Overlaid fork: `mihawk-99/PS5_PayloadSDK @ b83202be73e930050e00de0f1b4d9ec46c0391bf` (`2026-09-28T09:43:14Z`, `"platform: the title heap usable without its wraps"`).
   - **`libSceAudioOut.so`:** **PRESENT** (`target/lib/libSceAudioOut.so`, 18,016 bytes, `SONAME: libSceAudioOut.sprx`, **136** exported dynamic symbols). **No C header** ships in the SDK.
   - **`libSceAudioIn.so` / `sce_stubs/libSceAudioIn.c` / AudioIn headers:** **COMPLETELY ABSENT** across the pinned fork (2,250 tree entries, 30 `sce_stubs/lib*.c`), base release `v0.42` (3,153 ZIP entries, 26 `libSce*.so` + 4 `libkernel*.so`), and `PS5_Vulkan`.
3. **Isolated Probe Built (Host-Verified; CI Cross-Build & FW 14.42 Hardware Pending):**
   - Added `source/ps5lm/PS5LM-main/ps5/app/audio_probe.{hpp,cpp}`, wired into `probes.{hpp,cpp}`, `main.cpp` (PC request files `probe-audio`, `probe-audio-in`, `probe-audio-out`), and `scripts/build-app.sh`.
   - **No invented `libSceAudioIn` stubs or guessed enum/parameter values.** `probe-audio-in` explicitly records `failure_class=import_link_unavailable` / `stage=import_missing`.
   - **Zero raw audio persistence.** All PCM16 buffers stay strictly in volatile RAM and are wiped with `volatile` `secure_zero_pcm16()`.
   - **`Ps5AudioInput::is_supported()` and `Ps5AudioOutput::is_supported()` remain `false`** until real FW 14.42 hardware results demonstrate support.
4. **Status:** Host build/tests pass; **CI cross-build for `0.2.4` and FW 14.42 console runs are NOT YET EXECUTED** (no GitHub Actions trigger or PS5 console is attached to this container). Do **not** begin Phase 2.7C until reviewed and approved.

---

## 2. Exact Pinned SDK Revision & File Findings *(Evidence Class 1: Pinned SDK)*

| Component | Exact Pinned Source / Commit / Hash | Audio Findings |
| :--- | :--- | :--- |
| **SDK Fork** | `mihawk-99/PS5_PayloadSDK @ b83202be73e930050e00de0f1b4d9ec46c0391bf` (`patches/sdk/BASE`, `scripts/setup-ps5-deps.sh:63–64`, `scripts/build-orbit-ps5.sh:41`) | 2,250 tree entries (`truncated: False`), 30 `sce_stubs/lib*.c` files. **Contains** `sce_stubs/libSceAudioOut.c` (18,712 bytes, 136 symbols). **NO** `libSceAudioIn.c`, **NO** AudioIn headers, **NO** `audioin`/`audioout` headers in `include/` or `platform/include/ps5platform/`. |
| **Base SDK Release** | `ps5-payload-dev/sdk v0.42` (`ps5-payload-sdk.zip`, published `2026-08-02T16:35:54Z`, SHA-256 `8cfbc7cd5811e719eb4f0c47eea668d3dc7b40bc8ab11c4a5031d40c23ec02da`, installed by `platform/tools/setup-sdk.sh`) | 3,153 ZIP entries. **26** `libSce*.so` + **4** `libkernel*.so` in `target/lib/`. `libSceAudioOut.so` **PRESENT** (`18,016` B, `SONAME: libSceAudioOut.sprx`, 136 symbols). `libSceAudioIn.so` **ABSENT**. `target/include/ps5/` contains only `kernel.h`, `klog.h`, `mdbg.h`, `nid.h`, `payload.h`. |
| **UI Submodule** | `Phononenom/ps5-homebrew-ui @ bf44d80384d5b8f8f4f213cf98d748887211328d` (`scripts/setup-ps5-deps.sh:54–55`) | **Contains** `src/audio/{cues,mixer,music,wav}.{hpp,cpp}`, `src/audio/stream_ring.hpp`, `src/platform/ps5/audio_out.{hpp,cpp}`. Zero `AudioIn` code. |
| **Graphics/Vulkan Stack** | `mihawk-99/PS5_Vulkan @ f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed` (`scripts/setup-ps5-deps.sh:60–61`) | `tools/setup-native-dependencies.sh` pins the exact SDK revision above (`b83202be...`). Zero AudioIn/AudioOut stubs. |
| **ORBIT Repo `build-app.sh`** | `source/ps5lm/PS5LM-main/scripts/build-app.sh:291–331` | Generates manual stubs only for `libSceAgc`, `libSceAgcDriver`, `libSceAmpr`, and `libSceMouse`. **NO** `libSceAudioIn` stub. |

### Verified `target/lib/libSceAudioOut.so` Dynamic Symbol Highlights *(136 total)*
- **Confirmed present:** `sceAudioOutInit`, `sceAudioOutOpen`, `sceAudioOutOpenEx`, `sceAudioOutOutput`, `sceAudioOutOutputs`, `sceAudioOutClose`, `sceAudioOutGetPortState`, `sceAudioOutSetVolume`, `sceAudioOutSetMixLevelPadSpk`, `sceAudioOutSetPadSpkVolume`, plus **69** `sceAudioOut2*` symbols.
- **Confirmed absent:** **0** symbols matching `AudioIn` / `audioin`.

### Complete `target/lib/libSce*.so` Inventory in Pinned SDK (`v0.42`)
`libSceAppInstUtil.so`, **`libSceAudioOut.so`**, `libSceFsInternalForVsh.so`, `libSceGLSlimVSH.so`, `libSceGnmDriver.so`, `libSceGnmDriverForNeoMode.so`, `libSceHttp.so`, `libSceHttp2.so`, `libSceImeDialog.so`, `libSceIpmi.so`, `libSceKeyboard.so`, `libSceLibcInternal.so`, `libSceNet.so`, `libSceNetCtl.so`, `libSceNotification.so`, `libScePad.so`, `libScePosixForWebKit.so`, `libSceRandom.so`, `libSceRegMgr.so`, `libSceRemoteplay.so`, `libSceSsl.so`, `libSceSysCore.so`, `libSceSysmodule.so`, `libSceSystemService.so`, `libSceUserService.so`, `libSceVideoOut.so` *(plus `libkernel.so`, `libkernel_stub_weak.so`, `libkernel_sys.so`, `libkernel_web.so`)*.

*(Informational note: even the latest commits inspected on `mihawk-99/PS5_PayloadSDK` through `2026-11-17` do not ship `libSceAudioIn`.)*

---

## 3. Evidence Classification Matrix

| Category | Fact / API | Status |
| :--- | :--- | :---: |
| **1. Pinned SDK Evidence** | `libSceAudioOut.so` (`SONAME: libSceAudioOut.sprx`, 136 symbols) exists; `libSceAudioIn.so` & AudioIn headers do **not** exist in pinned `mihawk-99/PS5_PayloadSDK @ b83202be...` / `ps5-payload-dev/sdk v0.42`. | **Verified (100%)** |
| **1. Pinned SDK Evidence** | `hui::ps5::AudioOut` calls `sceAudioOutInit()`, `sceAudioOutOpen(0xff, 0, 0, 256, 48000, 1)`, `sceAudioOutOutput(handle, grain)`, `sceAudioOutClose(handle)`; `0x8026000e` = already initialized; `hui::audio::Mixer` runs 48 kHz stereo S16 with `play_tone()`, `StreamRing`, soft limiter, zero AJM. | **Verified (source)** |
| **2. Third-Party Empirical ABI** | `sceAudioInInit()`, `sceAudioInOpen(userId, type, index, len, freq, param)`, `sceAudioInInput(handle, dest)`, `sceAudioInGetSilentState(handle)`, `sceAudioInClose(handle)` reported by community/emulators (`AnyPS5`, `shadPS4`, Orbis lineage). **Not** in pinned SDK; exact enum/param values **not** verified here. | **Medium (`[3P-ABI]`) — DO NOT guess enums** |
| **3. Actual FW 14.42 Observations** | `libSceAudioOut` playback, underruns, model-loaded coexistence, `libSceAudioIn` runtime access, DualSense mute button transitions, `PADSPK` speaker routing. | **None recorded yet (`PENDING`)** |
| **4. Unverified Assumptions** | Whether `libSceAudioIn.sprx` is loadable/permitted inside launched homebrew title `PPSA94700` on FW 14.42; whether a future minimal `libSceAudioIn` import stub (following `libSceMouse`) will resolve against FW 14.42 dynamic loader; whether `PADSPK` works. | **Unverified** |

---

## 4. AudioIn Findings & Why No Stub Was Invented

Per project safety rules:
- Because **`libSceAudioIn.so` and AudioIn headers do NOT exist** in the pinned SDK, ORBIT **does NOT invent** a `libSceAudioIn` stub, fake `sceAudioIn*` signatures, or guessed `type` / `index` / `param` values in Phase 2.7B.
- `probe-audio-in` honestly reports:
  - `sdk_import_present=false`
  - `failure_class=import_link_unavailable`
  - `stage=import_missing`
  - `persisted_audio=false`
- **Privacy invariant:** No microphone samples, `.wav`, or `.pcm` files are written anywhere. Portable bounded RAM-only helpers (`analyze_pcm16_mono()`, `MuteTransitionTracker`, `secure_zero_pcm16()`) are implemented and host-tested so a future verified AudioIn backend can plug directly in without touching disk.
- **Next step for AudioIn (before inventing any stub):** Confirm exact NIDs/symbol names against a verified FW 14.42 `libSceAudioIn.sprx` export list or authoritative community symbol DB (`aerolib.csv`) and only then add a minimal `libSceMouse`-style stub in a dedicated follow-up probe commit.

---

## 5. AudioOut Architecture Findings *(Directly Verified in `ps5-homebrew-ui @ bf44d803...`)*

1. **No AJM required:** `hui::audio::Mixer` (`src/audio/mixer.{hpp,cpp}`) renders **48 kHz interleaved stereo S16 linear PCM** in pure C++ with a 32-voice pool, soft limiter (`kKnee=0.7f`, `kCeiling=0.891f` / `-1 dBFS`), `play_tone()`, `StreamRing` (lock-free SPSC stereo float ring, `src/audio/stream_ring.hpp`), `stream_underruns()`, and `dropped_commands()` counters.
2. **Thread pacing:** `hui::ps5::AudioOut` opens `MAIN` (`kSystemUser=0xff`, `kPortMain=0`, `kGrainFrames=256`, `48000 Hz`, `kFormatS16Stereo=1`) on a dedicated unnamed pthread *(comment in upstream: `"Never name threads: pthread_setname_np hangs on this platform."`)* and calls blocking `sceAudioOutOutput(handle, grain)`.
3. **DualSense speaker (`PADSPK`):** `libSceAudioOut.so` exports `sceAudioOutSetMixLevelPadSpk` and `sceAudioOutSetPadSpkVolume`, confirming the SDK knows those volume controls — **however**, `PADSPK` port opening remains **unverified on FW 14.42** and is kept strictly optional. Default output is normal PS5 system audio (`MAIN`).
4. **Bundled SFX preserved:** All **12** existing 48 kHz mono `.wav` files + `NOTICE.txt` under `source/ps5lm/PS5LM-main/ps5/app/assets/audio/sfx/` remain untouched (`verify-orbit-artifact.sh:116–128` passes).
5. **Coexistence with `audio_ready`:** Because Phase 2.6E defaults `Settings::sounds = false`, `main.cpp` handles both states cleanly:
   - If `audio_ready == false`: `probe-audio-out` runs `run_ps5_standalone_audio_out_probe()` directly against `libSceAudioOut` (opens, writes two fade-enveloped `-18 dBFS` tones [440 Hz / 554.37 Hz] with 120 ms silent gap, measures per-grain latency & `underrun_gaps` > 10.67 ms, drains via `sceAudioOutOutput(handle, nullptr)`, closes handle).
   - If `audio_ready == true`: `probe-audio-out` plays the two generated sine tones through `hui::audio::Mixer::play_tone()` (no duplicate `MAIN` port open!) and logs `grains`, `errors`, `underruns`, `dropped`, and `model_loaded`.

---

## 6. Probe Implementation & Build Instructions

### Files Added / Modified
- **Added:** `source/ps5lm/PS5LM-main/ps5/app/audio_probe.{hpp,cpp}`
- **Modified:** `source/ps5lm/PS5LM-main/ps5/app/probes.{hpp,cpp}` (single-flight `g_audio_probe_busy` guard, `probe_audio_in`, `probe_audio_out`, `probe_audio`)
- **Modified:** `source/ps5lm/PS5LM-main/ps5/app/main.cpp` (request files `probe-audio`, `probe-audio-in`, `probe-audio-out`; zero UI changes)
- **Modified:** `source/ps5lm/PS5LM-main/scripts/build-app.sh` (compiles `audio_probe.cpp` → `$obj/audio_probe.o`, links into `llvm-pie.elf`; zero stub/patch changes)
- **Added:** `orbit-ps5/tests/audio_probe_tests.cpp` (wired into `scripts/test-orbit-app-host.sh` with `-Werror`)

### Build Commands
```sh
# Desktop host tests (runs 20/20 suites + version consistency):
make -C orbit-ps5 clean && make -C orbit-ps5 CXXFLAGS="-std=c++17 -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3 -Wall -Wextra -Wpedantic -Werror -Isrc" all
bash scripts/test-orbit-app-host.sh
bash scripts/test-verify-orbit-artifact.sh

# PS5 cross-build (run on GitHub Actions .github/workflows/orbit-ps5-crossbuild.yml):
# Produces Target A (PPSA99575) + Target B (ORBIT PPSA94700 v0.2.4 / 01.002.004)
```

---

## 7. FW 14.42 Hardware Testing Instructions *(Pending User Console Run)*

1. Sync `main` to GitHub and run `.github/workflows/orbit-ps5-crossbuild.yml` (`workflow_dispatch`). Confirm both jobs pass and download `orbit-ps5-PPSA94700-static`.
2. Deploy `title/PPSA94700/` safely to `/data/homebrew/PPSA94700/` (rename old folder to `.bak`, keep `/data/ORBIT/` untouched, ensure `0755` on `eboot.bin` and `sce_module/libc.prx`).
3. Launch ORBIT (`v0.2.4` / `01.002.004`) from PS5 Home screen (no model loaded first).
4. Trigger the probe over FTP (atomic `.part` rename into `/data/ORBIT/` — **never** saves audio):
   ```sh
   # Combined probe (AudioIn import report + AudioOut 440 Hz / 554.37 Hz test tones):
   printf '1\n' | curl -sS -T - "ftp://$PS5_HOST:2121/data/ORBIT/probe-audio.part" \
     -Q "-RNFR /data/ORBIT/probe-audio.part" -Q "-RNTO /data/ORBIT/probe-audio"

   # AudioOut-only (repeat twice: once with Settings->Sounds OFF, once with ON):
   printf '1\n' | curl -sS -T - "ftp://$PS5_HOST:2121/data/ORBIT/probe-audio-out.part" \
     -Q "-RNFR /data/ORBIT/probe-audio-out.part" -Q "-RNTO /data/ORBIT/probe-audio-out"
   ```
5. Also test once while a small model (e.g., `Qwen3.5-0.8B`) is loaded and generating text.
6. Pull `/data/ORBIT/app.log` and inspect all `audio-probe[in]` and `audio-probe[out]` lines. Record:
   - Exact `init=0x...`, `handle=...`, `grains=...`, `errors=...`, `underrun_gaps=...`, `grain_us(min=... avg=... max=...)`, `drained=...`, `closed=...`.
   - Whether both tones sounded clean (no pops, crackles, clipping, or crashes), with and without a model loaded.
   - Verify no `.wav`/`.pcm` files were created in `/data/ORBIT/`.

---

## 8. Actual FW 14.42 Results

**NOT YET EXECUTED.** No PS5 console is attached to this environment, and the `v0.2.4` CI cross-build has not yet been dispatched. Do **not** treat any host test or source inspection as FW 14.42 hardware verification.

---

## 9. Unresolved Questions & Blockers

1. **Primary AudioIn blocker:** `libSceAudioIn.so` and AudioIn headers do **not** exist in the pinned SDK (`mihawk-99/PS5_PayloadSDK @ b83202be...` / `v0.42`). Must verify exact `libSceAudioIn.sprx` symbol names & empirical `sceAudioInOpen` enum values before introducing any manual import stub.
2. **FW 14.42 AudioIn permission/mute behavior:** Untested whether `PPSA94700` sandbox allows `sceAudioInOpen` and how `sceAudioInGetSilentState` behaves with the DualSense mute button and headsets.
3. **FW 14.42 AudioOut runtime stability:** Untested whether `standalone_direct_pcm` and `shared_mixer_tone` play cleanly with zero pops/underruns during `llama-server` generation.
4. **DualSense speaker (`PADSPK`):** Optional and untested on FW 14.42.
5. **CI cross-build pending:** Must run `.github/workflows/orbit-ps5-crossbuild.yml` for Phase 2.6E + Phase 2.7B (`v0.2.4` / `01.002.004`).

---

## 10. Recommended Phase 2.7C Next Steps *(Wait for Approval)*

1. Run the `v0.2.4` CI cross-build and execute Section 7's FW 14.42 `probe-audio-out` test first (proves output & coexistence with zero AudioIn dependency).
2. Decide AudioIn path for Phase 2.7C based on verified symbol/ABI evidence:
   - **Track A (if verified `libSceAudioIn.sprx` symbols/enums are confirmed):** add a minimal `libSceMouse`-style stub + dedicated read-only FW 14.42 mic probe before wiring STT.
   - **Track B (parallel / fallback regardless of FW 14.42 mic permission):** build the portable C++17 voice core (`PCM16` ring, energy/ZCR VAD, 16→48 kHz resampler, `VoiceSessionController`, `ResourceManager` voice fields/cleanup) so both native mic (if proven) and LAN/phone voice fallback share one clean core.
