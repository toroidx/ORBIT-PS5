# ORBIT — Native PlayStation 5 Homebrew Feasibility Assessment

Target: **PlayStation 5 Digital Edition · Firmware 14.42 · ELF deployment handled externally**  
Scope: Native C/C++ application architecture, local LAN AI inference (PocketPal / Qwen3-1.7B on OnePlus), optional future PS5-local `llama.cpp` backend, and strict separation of portable code from platform-specific integration.

> **Verification rule:** Statements marked **Verified (ecosystem)** reflect publicly documented open-source PS5 homebrew tooling as of late 2026. Statements marked **Unverified / Unknown** must be confirmed directly against your specific `ps5-payload-sdk` release and firmware 14.42 console before assuming runtime stability.

---

## 1. Compiler, Toolchain & ELF Entry Point

| Area | Details | Status |
| :--- | :--- | :--- |
| **Recommended SDK** | `ps5-payload-dev/sdk` (`ps5-payload-sdk`, Clang/LLD cross-toolchain using `prospero-clang` / `prospero-clang++` and `PS5_PAYLOAD_SDK` env var). | Verified (ecosystem) |
| **OS / ABI** | FreeBSD-derived Orbis OS / Prospero userland, x86-64, dynamic linking against console system libraries (`.sprx` stubs provided by the SDK). | Verified (ecosystem) |
| **Language Standard** | C17 / C++17 (avoiding heavy runtime dependencies; keep exceptions optional or carefully checked with the SDK's `libc++` build). | Verified (ecosystem) |
| **ELF Entry Point** | Standard `main(int argc, char **argv)` via the SDK CRT (commonly launched by `elfldr` on port `9021` or compatible ELF loaders). Some minimal payload templates use `payload_main`, depending on SDK CRT selection. | Check your SDK template |
| **Firmware 14.42 Status** | Firmware 14.00–14.42 introduced shifted kernel/offset layouts compared to <= 13.60. Userland ELF payloads must be built against an SDK/offset profile updated for 14.xx. | **Partially verified — runtime test required on 14.42** |
| **Package/Jailbreak** | Explicitly out of scope; user handles launching ELF executables. | Out of scope |

---

## 2. Rendering & UI Options (Full-screen vs. Floating Overlay)

| Option | Pros | Cons / Unknowns |
| :--- | :--- | :--- |
| **`libSceVideoOut` (direct framebuffer / software 2D rasterizer)** | Smallest dependency footprint; deterministic 1080p/4K double-buffered BGRA canvas ideal for ORBIT's minimalist dark UI and animated circular core. | Requires manual font rasterization (e.g., `stb_truetype`) and vsync/flip boilerplate. Exact header/function availability in your `ps5-payload-sdk` build must be verified. |
| **SDL2 Prospero port** | Bridges `libSceVideoOut`, `libSceAudioOut`, and `libScePad` under portable C APIs; pairs smoothly with **Dear ImGui**. | External port maturity varies across SDK releases and firmware 14.xx. |
| **raylib / Vulkan (Mesa/RADV)** | Rich GPU shaders for ORBIT core glow. | Higher integration complexity and unverified stability on 14.42 userland payloads. |
| **Floating overlay over retail games** | True JARVIS-style persistent overlay while playing another game. | **Major platform unknown / high risk.** A standalone ELF payload owning `libSceVideoOut` renders full-screen rather than compositing cleanly over an active retail game's video plane. True in-game overlay composition requires hooking system UI/display services (`SceShellUI` / system compositor) and carries significant firmware-14.42 instability/panic risk. **Recommendation:** Build ORBIT first as a fast, full-screen standalone companion ELF (toggleable via launcher or remote web/phone view), then investigate overlay composition separately. |

---

## 3. Networking Implementation

| Area | Details | Status |
| :--- | :--- | :--- |
| **Local LAN HTTP (PocketPal)** | Standard POSIX/BSD sockets (`sys/socket.h`, `netdb.h`, `arpa/inet.h`, `poll.h`, `fcntl.h`) are part of the FreeBSD-derived userland. Plain `http://<oneplus-ip>:<port>/v1/...` requires **no TLS and no internet**. | Recommended starting transport (`PosixHttpTransport` implemented in `/src/providers/`). |
| **Higher-level alternative (`libcurl`)** | Community-ported `libcurl` builds exist for `ps5-payload-sdk` if HTTPS or advanced redirect/compression handling is needed later. | Optional; adds static library build step. |
| **OpenAI-Compatible Protocol** | `GET /v1/models` (probe + model ID discovery) and `POST /v1/chat/completions` (JSON or SSE `stream: true`). Model name is never hardcoded—configured or auto-selected from `/v1/models`. | Implemented in portable `OpenAiHttpProvider`. |
| **Authentication** | Optional `Authorization: Bearer <token>` header stored in runtime config (or env var), never hardcoded in source. | Implemented. |
| **On-Console Local Inference (`llama.cpp`)** | PS5 has 16 GB unified GDDR6, fast AMD Zen 2 cores (8c/16t), and RDNA 2 GPU. CPU-only `llama.cpp` inference may be feasible for tiny quantized models (e.g., 1B–3B Q4), **but** thread limits, available free RAM under 14.42 userland payloads, NEON/AVX2 flags (Zen 2 supports AVX2/FMA), and GPU compute availability are **unverified unknowns**. | Reserved behind `LlamaCppFutureProvider` stub. |

---

## 4. Controller Input (`libScePad`)

| Area | Details | Status |
| :--- | :--- | :--- |
| **Primary Hardware API** | Sony userland module `libScePad` reads DualSense buttons, D-pad, analog sticks, triggers, and motion sensors. | Verified (module exists in PS5 userland). |
| **Exact SDK Stubs / Headers** | Verify exact header path and function signatures inside your installed `PS5_PAYLOAD_SDK` (do not assume PS4 OpenOrbis signatures are identical without checking). | **Verify against installed SDK** |
| **Portable Boundary** | `IInputController` maps hardware inputs into abstract actions (`NavUp`, `NavDown`, `Confirm`, `Cancel`, `ToggleExpand`, `ToggleVoice`, `QuickMemory`, `SwitchTab`, `OpenOnScreenKeyboard`). | Implemented in `src/platform/platform_interfaces.hpp`. |
| **Text Entry** | Controller-driven virtual keyboard (custom minimalist dark grid UI or system IME if exposed safely by SDK). System IME invocation from arbitrary ELF payloads on 14.42 is an **unknown**—plan a lightweight built-in on-screen keyboard fallback. | Planned. |

---

## 5. Audio Input & Output Investigation

| Area | Details | Status |
| :--- | :--- | :--- |
| **Audio Output (`libSceAudioOut`)** | Standard PS5 userland module supporting PCM playback (commonly 48 kHz stereo). Used by homebrew media players and SDL2 ports for chimes, subtle UI feedback, and TTS audio playback. | Verified (module exists); verify SDK stub signatures for 14.42. |
| **Audio Input (`libSceAudioIn`)** | `libSceAudioIn.sprx` exists in PS5 userland and handles controller mic, headset jack mic, and USB audio input. Some community projects reference routines analogous to `sceAudioInInit`, `sceAudioInOpen`, `sceAudioInInput`, `sceAudioInClose` based on emulator/reverse-engineering research. | **Unknown / Unverified on 14.42 ELF payloads.** Do NOT assume DualSense built-in microphone capture or controller speaker output works reliably from a standalone payload without testing permission/ownership rules on your console. |
| **DualSense Speaker** | Dedicated controller speaker routing requires specific audio-out port types and active user ownership. | **Unverified — treat as optional enhancement.** |
| **Fallback Voice Strategy** | Keep `IAudioOutput` and `IAudioInput` strictly modular. Start with **silent visual core states** + optional PCM cue playback; if `libSceAudioIn` proves unavailable on 14.42, accept voice transcription over LAN from the OnePlus phone (e.g., phone records audio -> STT -> sends text to ORBIT). | Recommended architecture. |

---

## 6. Persistent Memory & Libraries

| Library / Component | Role in ORBIT | Status |
| :--- | :--- | :--- |
| **Portable C++17 STL** | Core conversation manager, state machine, prompt builder, config handling. | Implemented & host-tested. |
| **Minimal Built-in JSON (`json_min`)** | Zero-dependency strict JSON parser/serializer for OpenAI-compatible HTTP requests, responses, and local config. Avoids broken CMake FetchContent offline builds. | Implemented & host-tested. |
| **SQLite3 (`libsqlite3.a`)** | Structured persistent memory + game notes store (`SqliteMemoryStore` behind `#ifdef ORBIT_HAVE_SQLITE3`). Uses parameterized `sqlite3_prepare_v2` queries. Widely cross-compiled in PS5 homebrew. | Implemented (compile-gated on `ORBIT_HAVE_SQLITE3`). |
| **Atomic File Store (`FileMemoryStore`)** | Zero-dependency persistent fallback using tab-safe escaped record storage + temp-file atomic rename. Runs immediately even before cross-compiling `libsqlite3.a`. | Implemented & host-tested. |
| **Optional `stb_truetype` / `nlohmann/json` / `libcurl`** | Can be added later for crisp TTF rendering or TLS support without altering ORBIT Core interfaces. | Optional future drop-ins. |

---

## 7. Build & Cross-Compilation Summary

1. **Host verification (Linux / macOS / WSL2):**
   - `make -C orbit-ps5 test` — builds and runs the full C++17 ORBIT Core & HTTP provider unit test suite.
   - `make -C orbit-ps5 cli` — builds the interactive terminal prototype (`orbit_cli`) capable of talking directly to PocketPal on your OnePlus phone over LAN right now!
   - Pass `SQLITE=1` if `libsqlite3-dev` is installed to compile and test `SqliteMemoryStore`.
2. **PS5 cross-compilation (when `PS5_PAYLOAD_SDK` is set):**
   - Point `PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk`.
   - Use `prospero-clang++` targeting `-std=c++17`, compiling `src/core/*.cpp`, `src/providers/*.cpp`, and `src/platform/ps5/*.cpp`.
   - Link against the verified `.sprx` stubs shipped with your SDK revision and static `libsqlite3.a` (if enabled).
   - Keep zero `#include <sce/...>` calls inside `src/core/` or `src/providers/`.

---

## 8. Key Unknowns to Verify on Hardware (Firmware 14.42)

1. Exact `PS5_PAYLOAD_SDK` revision headers & dynamic stub availability for `libSceVideoOut`, `libScePad`, `libSceAudioOut`, and `libSceAudioIn` on firmware **14.42**.
2. Writable persistent data directory path available to your ELF loader context (e.g., `/data/orbit/` permissions).
3. Whether `libSceAudioIn` allows DualSense built-in microphone capture from a standalone ELF payload without conflicting with system voice chat or game audio ownership.
4. Whether non-blocking POSIX sockets and `poll()` exhibit any quirks under your console's payload loader sandbox (verify with a real `GET http://<oneplus-ip>:8080/v1/models` call from the PS5).
5. Available heap/memory ceiling and Zen 2 CPU thread affinity on firmware 14.42 before attempting any future on-console `llama.cpp` inference port.
