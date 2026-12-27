# ORBIT-PS5 — Phase 2.1B Integration Report (ORBIT Core Integration)

**Date:** 2026-12-27  
**Baseline Cross-Build:** Commit `b0e77a6` — GitHub Actions **PASSED** for Target A (`PPSA99575`) and Target B (`PPSA94700`), ELF/FSELF inspection valid, Kstuff recognition `true`.  
**Target Console:** PS5 Digital Edition · Firmware **14.42** (`UNVERIFIED / REQUIRES HARDWARE TEST`)  
**Phase 2.1B Status:** **Integrated & host-verified** — updated Target B PS5 cross-build has **NOT** yet been executed on GitHub Actions (`prospero-lld`).

---

## 1. Source Inventory Summary

| Area | Location | Key Symbols / Role |
| :--- | :--- | :--- |
| Portable ORBIT C++17 core | `orbit-ps5/src/core/` | `json_min`, `personality`, `config_store`, `memory_store` (`FileMemoryStore`), `game_notes`, `conversation_manager` |
| Portable ORBIT HTTP providers | `orbit-ps5/src/providers/` | `posix_http_transport`, `openai_http_provider`, `offline_fallback_provider` |
| Portable ORBIT platform interfaces | `orbit-ps5/src/platform/platform_interfaces.hpp` | `UiFrameModel`, `InputAction`, `IRenderer`, `IInputController`, `IAudioOutput`, `IAudioInput` |
| Legacy desktop stub | `orbit-ps5/src/platform/ps5/ps5_entry_stub.cpp` | Preserved for `make ps5-stub`; superseded for native PS5 title builds by `orbit_ps5_adapter.cpp` + `orbit_app.cpp` |
| PS5 native entry & lifecycle | `source/ps5lm/PS5LM-main/ps5/app/main.cpp` | `title_id()`, `open_data()`, `set_data_root()`, `log_sink_start()`, `Models`, `StatsCollector` (`kPort=8081`), `Dashboard`, `LoadExec` |
| PS5 storage & identity | `source/ps5lm/PS5LM-main/ps5/app/storage.hpp`, `version.hpp` | `kFullRoot="/data/ORBIT"`, `kAppRoot="/download0/ORBIT"`, `ORBIT_VERSION "0.2.1"` |
| PS5 POSIX shims | `source/ps5lm/PS5LM-main/ps5/app/compat_app.c` | Numeric `getaddrinfo`/`freeaddrinfo`/`getnameinfo`, `accept4`, `pipe2`, `mkstemp`, `localeconv` (no `gai_strerror`) |
| Inference runtime | `source/ps5lm/PS5LM-main/third_party/llama.cpp` | `llama-server-impl` on 16 MiB pthread, loopback `127.0.0.1:8081`, all 75 PS5/Vulkan/RADV/SDK/ftpsrv patches preserved |
| Display / UI / Input / Audio | `source/ps5lm/PS5LM-main/ps5/app/` + `ps5-homebrew-ui` + `ps5-opengl` | `Display`, `hui::gfx::Renderer`, `Dashboard`, `hui::ps5::Pad`, `UsbInput`, `hui::audio::Mixer`, `hui::ps5::AudioOut`, `SoundBank` |

---

## 2. Files Added & Modified

### Added
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp`
- `orbit-ps5/tests/orbit_app_ps5_host_test.cpp`
- `scripts/test-orbit-app-host.sh`
- `docs/PHASE_2_1B_INTEGRATION_REPORT.md`

### Modified
- `orbit-ps5/src/providers/posix_http_transport.cpp` — Guarded `gai_strerror(gai)` under `#if defined(__PROSPERO__)` with numeric formatting because `compat_app.c` provides `getaddrinfo` without `gai_strerror`. Linux/macOS behavior is unchanged.
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp` — Wired `orbit::ps5::OrbitApp` lifecycle:
  - Instantiates and calls `orbit_app.init(data_root(), kPort, callbacks, err)` right after `StatsCollector` and `Models` setup (after `set_data_root()` and `log_sink_start()`).
  - Registers `g_orbit_app` so `quit_if_asked()` calls `shutdown()` cleanly before `sceSystemServiceLoadExec("exit", nullptr)`.
  - Calls `orbit_app.shutdown()` after `models.stop()` before `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` restarts.
  - Syncs `127.0.0.1:8081`, model hint, runtime Bearer key (`own_api_key(...)`, strictly in memory), and `serving` transitions to `orbit_app.sync_runtime_endpoint(...)`.
  - Pushes `hui::InputFrame` pressed bits into `orbit_app.platform().input()` and drains via `orbit_app.process_input()` (observational alongside `Dashboard`).
  - Adds PC diagnostic request files: `orbit-ask`, `orbit-remember`, `orbit-status`.
- `source/ps5lm/PS5LM-main/scripts/build-app.sh` — Target B only (Target A extracts stock `PS5LM.zip` untouched):
  - Resolves `ORBIT_CORE_ROOT` (default `$root/../../../orbit-ps5`).
  - Validates required `orbit-ps5` sources exist before building.
  - Adds `-I "$orbit_core/src"` to `main.cpp`.
  - Compiles all 8 portable C++17 `orbit-ps5` core `.cpp` files (JSON-only `FileMemoryStore`, no SQLite3), `orbit_ps5_adapter.cpp`, and `orbit_app.cpp` with `-fexceptions -fcxx-exceptions`.
  - Links all 10 new object files into `llvm-pie.elf`.
- `.github/workflows/orbit-ps5-crossbuild.yml` — Runs `scripts/test-orbit-app-host.sh` inside the `orbit-desktop-tests` job.
- `docs/BUILD_STATUS.md`, `docs/ROADMAP.md` — Updated with `b0e77a6` pass and Phase 2.1B integration status.

### Preserved Untouched
- `PS5LM.zip` (`15,637,270` bytes)
- `orbit-dec-27-2026-5-19-38-am (1).zip` (`339,470` bytes)
- Target A stock baseline build (`PPSA99575`)
- All 75 patches (`patches/`, `patches/fleet/`, `patches/ftpsrv/`, `patches/mesa/`, `patches/sdk/`)
- `llama-server-impl`, `Models`, `StatsCollector`, `Dashboard`, `Market`, `UsbInput`, `Pad`, `AudioOut`, and `ask_self()` activity feed.

---

## 3. Integrated Architecture & Dependency Flow

```
main.cpp (PS5 title lifecycle, 60 Hz UI loop, LoadExec)
 ├── llama-server-impl (16 MiB pthread, 127.0.0.1:8081, Vulkan/RADV)
 ├── Models / StatsCollector / Dashboard (existing UI & Home activity feed)
 └── OrbitApp (orbit_app.hpp/.cpp — single application-level ORBIT owner)
      ├── Ps5PlatformBridge (orbit_ps5_adapter.hpp/.cpp)
      │    ├── Ps5StoragePaths (<data_root>/orbit_{config,memory,game_notes}.json, orbit_runtime_status.txt)
      │    ├── Ps5InputAdapter (thread-safe InputAction FIFO fed by hui::InputFrame)
      │    ├── Ps5AudioOutput (honest is_supported()=false for raw PCM; SFX cue callback hook)
      │    └── Ps5AudioInput  (honest is_supported()=false for DualSense mic)
      ├── RuntimeConfig (atomic JSON save; API key NEVER written to disk)
      ├── FileMemoryStore (JSON-only; no SQLite3)
      ├── GameNotesManager (atomic JSON)
      ├── ConversationManager (conversation_id="ps5-main", personality presets)
      ├── PosixHttpTransport + OpenAiHttpProvider (loopback 127.0.0.1:8081/v1, /v1/models discovery, SSE)
      └── OfflineFallbackProvider (explicit fallback when server unavailable/unloaded)
```

Concurrency model:
- `turn_mutex_` serializes `send_user_message`, `remember`, `set_active_game`, `set_tone`, and `shutdown`.
- `mutex_` guards configuration, endpoint state, and cached UI/status snapshots (`build_frame_model()`, `status_summary()`), and is **never** held during HTTP I/O so the 60 Hz UI loop cannot stall.
- `OrbitApp::WorkerState` uses a dedicated `pthread` with a **2 MiB stack** on `__PROSPERO__` (console default stack is small) and `std::thread` on host.
- On the first turn after `server_serving` becomes `true`, `ask_sync()` probes `/v1/models` off-thread to populate `discovered_model_`. Stopping the server clears `discovered_model_`.

---

## 4. Remaining PS5LM Components & Honest Placeholders

- **Remaining PS5LM strings/branches:** Optional fleet-worker branch in `main.cpp` still references `/data/PS5LM/*` and env switches `PS5LM_SCREEN` / `PS5LM_WORKER_SCREEN` / `PS5LM_BUSY_FPS`.
- **Dashboard UI:** Existing PS5LM `Dashboard` remains active and `Dashboard::Request::ask` still calls `ask_self()` so the Home activity feed is unbroken. The animated ORBIT companion orb and in-game overlay are intentionally deferred.
- **Audio output/input:** `Ps5AudioOutput::play_pcm16_stereo()` and `Ps5AudioInput` honestly report `is_supported() == false`. `play_state_cue` is not yet bound to `hui::audio::SoundBank` because `SoundCue` struct details live in the unpopulated `ps5-homebrew-ui` submodule.
- **Memory store:** JSON-only `FileMemoryStore` is linked on PS5; `SqliteMemoryStore` remains optional/unlinked.
- **Input handling:** `OrbitApp::process_input()` drains mapped `InputAction` events observationally without stealing controls from `Dashboard`.

---

## 5. Verification Results

| Check | Command | Result |
| :--- | :--- | :--- |
| Desktop core tests | `make -C orbit-ps5 clean && make -C orbit-ps5 all && ./orbit-ps5/build/orbit_tests` | **PASSED** — 0 warnings, **11/11** test groups |
| OrbitApp PS5 host integration test | `bash scripts/test-orbit-app-host.sh` | **PASSED** — 0 warnings, **8/8** checks (init, honest audio, input mapping, remember, offline fallback, secret-free config, loopback `/v1/models` + SSE + personality/memory injection, async worker + `UiFrameModel` + status file, clean shutdown) |
| Build script syntax | `bash -n source/ps5lm/PS5LM-main/scripts/build-app.sh` | **PASSED** |
| Cross-build logging/mode checks | `bash scripts/test-crossbuild-logging.sh` | **PASSED** — 8/8 checks |
| Archive integrity & GGUF check | `stat` + `find *.gguf` | `PS5LM.zip` = `15,637,270` B, `orbit-dec-27-2026-5-19-38-am (1).zip` = `339,470` B, `GGUF_FILES=0` |
| Updated Target B PS5 cross-build | `.github/workflows/orbit-ps5-crossbuild.yml` | **PENDING** — must be run on GitHub Actions to verify `prospero-clang++` compilation and `prospero-lld` linking of the new ORBIT core objects |
| PS5 FW 14.42 console test | Hardware | **NOT RUN / UNVERIFIED** |

---

## 6. Memory, Lifecycle & Link Risks

1. **Unverified PS5 link of new `.o` files:** Until GitHub Actions runs on the updated `main` branch, `prospero-lld` linking of `orbit-ps5` core + `orbit_ps5_adapter.cpp` + `orbit_app.cpp` (including `std::fstream`, `std::chrono`, `std::regex`-free code, `poll`, `getaddrinfo`, and `--wrap=printf` interaction) is unconfirmed.
2. **Shutdown latency during active streaming:** `OrbitApp::shutdown()` joins `worker_` after `models.stop()` terminates `llama-server-impl`; if a socket ever hung despite server termination, join waits until `read_timeout_ms` (`30 s`).
3. **2 MiB worker stack sizing:** `WorkerState` requests 2 MiB on `__PROSPERO__`, leaving generous headroom for HTTP/JSON without touching the 16 MiB `llama-server` thread budget. Monitor free direct/flexible memory once running on FW 14.42.
4. **`orbit_runtime_status.txt` writes:** Status file writes occur on `/data/ORBIT` (or `/download0/ORBIT`) after `init`, `remember`, `ask`, and `shutdown`. They are small atomic writes, never in the 60 Hz frame loop.

---

## 7. Next Steps Before FW 14.42 Console Testing

1. Run `.github/workflows/orbit-ps5-crossbuild.yml` on `main` and confirm **both** `orbit-desktop-tests` (including `test-orbit-app-host.sh`) and **Target B (`PPSA94700`)** link cleanly with valid fSELF and Kstuff recognition.
2. Inspect `target-b-orbit-build.log` for any warnings/undefined symbols in `orbit/*.o`, `orbit_ps5_adapter.o`, or `orbit_app.o`.
3. On PS5 FW 14.42 (after baseline launch verification), exercise `orbit-status`, `orbit-remember`, and `orbit-ask` request files (with a small `.gguf` model loaded locally and without a model loaded for offline fallback) and inspect `/data/ORBIT/app.log` and `orbit_runtime_status.txt`.
