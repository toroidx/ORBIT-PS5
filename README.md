# ORBIT

**ORBIT** is a native PlayStation 5 AI gaming companion project combining:

- **Qwen** — local language (and optional vision) model intelligence, targeting a 9B-class GGUF model with smaller fallback profiles.
- **PS5LM technology** — proven native PS5 `llama.cpp` / `ggml-vulkan` / Mesa RADV inference and runtime infrastructure (`cobanov/PS5LM` `v0.13.0`), reused rather than rewritten.
- **ORBIT** — personality, persistent memory, conversation management, game-specific knowledge, contextual tips, voice, vision orchestration, the animated TV companion interface, and authenticated LAN clients for phones and laptops.

The final product is **ORBIT**, a single unified, offline-first PS5 companion application — not a rebranded PS5LM clone and not a browser-only dashboard.

> **Current Phase: Phase 1 Complete (Desktop-Hosted Local Qwen Inference Prototype).**  
> ORBIT's portable C++17 core now talks to a real local `llama-server` (`b12602`) running `Qwen3.5-0.8B-Q4_K_M.gguf` with SSE streaming, persistent memories, and all 4 personality presets. Native PS5 integration (`PS5LM` merge / FW 14.42 testing) has **not** started yet.

---

## Vision & Long-Term Objectives

1. **Native PS5 homebrew application** running locally as a PlayStation 5 title package (`fSELF` / `eboot.bin`) with access to the console's direct memory pool and RDNA 2 GPU.
2. **Local Qwen inference hosted on the PS5**, targeting **Qwen 3.5 9B (`Q4_K_M`)** initially, with practical fallback options (4B, 2B, 0.8B) and vision projectors (`mmproj`) where memory permits.
3. **Persistent personality and conversation memory** across restarts (SQLite3 where available, atomic JSON fallback).
4. **Game-specific knowledge and contextual tips** (active game profile, loadouts, guides, notes, checklists).
5. **Screenshot-based game understanding** via `mmproj`-capable vision models *(separate from live framebuffer capture)*.
6. **Future live game-screen understanding** *(separate R&D problem — not implied by screenshot import)*.
7. **Voice input and spoken responses** where hardware/software support permits (with phone/laptop client STT/TTS fallback).
8. **DualSense & peripheral controller integration**, including investigating DualSense speaker and microphone access on target firmware.
9. **Animated floating ORBIT core** (`idle`, `listening`, `thinking`, `speaking` states) and expandable conversation interface matching ORBIT's minimalist obsidian-and-cyan design.
10. **Phone and laptop LAN clients** connecting to the **same** PS5-hosted AI service over an authenticated local network API.
11. **Offline-first operation** with no mandatory internet connection, cloud account, or external API key.
12. **Unified ORBIT experience** rather than asking users to launch multiple separate tools for core features.

---

## Target Hardware & Firmware

| Parameter | Target | Status |
| :--- | :--- | :--- |
| **Console** | PlayStation 5 Digital Edition (non-Pro) | Target hardware |
| **Firmware** | **14.42** | `UNVERIFIED / REQUIRES HARDWARE TEST` |
| **PS5LM Documented Support** | Firmware **7.00 – 13.60** (Relapse; 5.50 reported) | `DOCUMENTED BY UPSTREAM` (`source/ps5lm/PS5LM-main/README.md:105–106`, `docs/RESEARCH.md:14`) |
| **FW 14.00–14.42 Homebrew** | Community tooling (`ElNino` / `kstuff-ng` / `nexHEN`) reported available | `EXTERNALLY REPORTED` (not tested with PS5LM or ORBIT) |
| **Deployment** | Title folder (`fSELF` / `eboot.bin`) / ELF handled externally by user | Out of scope for app code (no jailbreak/exploit/PKG code) |

> **Important:** PS5LM explicitly documents that Relapse covers up to **13.60** and that **14.00 closed Relapse**. Firmware **14.42** runtime compatibility, RADV GPU compute stability, allocatable direct memory, storage writes, and DualSense audio permissions are **unverified** until tested on your console.

---

## How Qwen, PS5LM & ORBIT Fit Together

| Layer | Responsibility | Source Basis |
| :--- | :--- | :--- |
| **Qwen** | Language & optional multimodal reasoning weights (GGUF + `mmproj`) | External Hugging Face weights (not bundled in repo) |
| **PS5LM Technology** | Native PS5 `llama.cpp` (`d2bceda3d`) + `ggml-vulkan` + Mesa RADV driver, `compat_app.c` POSIX shims, `model_plan` memory planner, `LoadExec` clean model switching, loopback `ftpsrv` fast writes, `libSceKeyboard`/USB input | `source/ps5lm/PS5LM-main/` (`GPL-3.0-or-later`) |
| **ORBIT** | Portable C++17 core (personality, memory, game notes, context window), authenticated LAN API (`orbit-server`), screenshot/vision pipeline (`orbit-vision`), native dark/cyan TV UI (`orbit-ps5`), and remote phone/laptop UI (`orbit-client`) | `source/orbit-existing/` + planned modules |

**Recommended Integration Strategy:** Keep ORBIT as a **unified native PS5 application** that **embeds and reuses PS5LM's proven inference, Vulkan/RADV, `compat_app.c`, `ftpsrv`, and `model_plan` layers** without maintaining two competing HTTP inference servers or rewriting `llama.cpp`. See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/TECHNICAL_AUDIT.md](docs/TECHNICAL_AUDIT.md).

---

## Current Repository Structure

Both original source archives currently reside in the **repository root** (not in `source-archives/`):

```text
/
├── PS5LM.zip                                 # Original PS5LM v0.13.0 GitHub snapshot (15.0 MB, untouched)
├── orbit-dec-27-2026-5-19-38-am (1).zip      # Original existing ORBIT export (332 KB, untouched)
├── source/
│   ├── ps5lm/PS5LM-main/                     # Extracted PS5LM archive (read-only audit reference)
│   └── orbit-existing/                       # Extracted ORBIT archive (read-only audit reference)
├── orbit-ps5/                                # Active portable C++17 ORBIT foundation (pre-integration)
├── src/                                      # Existing React/Vite ORBIT web reference prototype
├── server.ts                                 # Existing Express dev/proxy server (not for PS5)
├── package.json, tsconfig.json, vite.config.ts, index.html, metadata.json
├── README.md                                 # This file
├── LICENSES.md                               # License & third-party attribution audit
└── docs/
    ├── ARCHITECTURE.md                       # Unified architecture, diagrams, API, vision/audio
    ├── ROADMAP.md                            # Phased roadmap (Phase 0–8) & acceptance criteria
    ├── TECHNICAL_AUDIT.md                    # Evidence-based comparative audit of both archives
    └── BUILD_STATUS.md                       # What builds, what is stubbed, what needs hardware tests
```

> Submodules referenced in `source/ps5lm/PS5LM-main/.gitmodules` (`third_party/llama.cpp`, `third_party/ps5-homebrew-ui`, `third_party/ftpsrv`) and external `.deps/src` repositories (`PS5_Vulkan`, `PS5_Mesa`, `PS5_PayloadSDK`) are **not** bundled inside `PS5LM.zip`.

---

## Current Implementation Status

| Capability | Status | Notes |
| :--- | :--- | :--- |
| Portable C++17 ORBIT Core (`personality`, `memory_store`, `game_notes`, `conversation_manager`, `config_store`, `json_min`) | **Implemented (desktop verified)** | Inside `orbit-ps5/src/core/`; runtime JSON config (env-only API key) added; game notes are still in-memory only. |
| OpenAI-compatible HTTP client (`OpenAiHttpProvider` + `PosixHttpTransport`) | **Implemented (desktop verified; 2 audited bugs fixed)** | Incremental RFC 7230 chunked decoding before SSE emission + response header preservation (`Content-Type`). Verified against real loopback TCP tests and live `llama-server b12602`. |
| Local Qwen inference integration (`llama-server b12602` + `Qwen3.5-0.8B-Q4_K_M.gguf`) | **Verified on desktop CPU** | Streaming SSE, non-streaming JSON, multi-turn `/remember` + `/tone`, and offline fallback verified locally (`12.51 tok/s` gen, `43.35 tok/s` prompt eval on 2 CPU cores). No weights bundled in repo. |
| SQLite3 memory backend (`SqliteMemoryStore`) | **Implemented (compile-gated, untested here)** | Behind `ORBIT_HAVE_SQLITE3`; `libsqlite3-dev` not installed in container. |
| React/Vite web prototype (`src/`) | **Implemented (visual/client reference)** | Verified web build prior to native pivot; future seed for `orbit-client`. |
| PS5 native `llama.cpp` / RADV integration (`orbit-inference`) | **Not started (audit complete)** | Currently reserved behind `LlamaCppFutureProvider` stub; PS5LM reference audited. |
| Unified authenticated LAN server (`orbit-server`) | **Not started** | Planned to wrap `orbit-core` + `orbit-inference`. |
| Native PS5 ORBIT UI (animated core + chat panel) | **Not started** | Abstract `IRenderer` defined; PS5LM's `ps5-homebrew-ui` + `ps5-opengl` ready to adapt. |
| Screenshot vision (`orbit-vision`) | **Not started** | PS5LM already carries Qwen-VL `mtmd`/`mmproj` patches (`0021`, `0022`, `0104`). |
| Voice input / DualSense speaker & mic | **Not started / Unverified on 14.42** | PS5LM has `AudioOut` UI chimes; **no** `libSceAudioIn` mic code exists in either project. |
| Retail-game overlay & live framebuffer capture | **Planned R&D / Unverified** | Distinct from standalone app & screenshot import; requires isolated 14.42 research. |

Full build matrix: [docs/BUILD_STATUS.md](docs/BUILD_STATUS.md).

---

## Development Roadmap (Summary)

- **Phase 0:** Source verification & environment preparation *(audit complete; PS5 submodules/SDK still needed for Phase 3)*
- **Phase 1:** Desktop-hosted ORBIT inference prototype using real `llama.cpp` (`b12602`) + `Qwen3.5-0.8B-Q4_K_M.gguf` *(complete — verified end-to-end on desktop CPU)*
- **Phase 2:** Finish hardening `orbit-core` (`ConfigStore` & HTTP transport fixes done; persist `GameNotesManager` & SQLite verification remaining)
- **Phase 3:** PS5 inference & runtime integration (`compat_app.c`, RADV, `ftpsrv`, `model_plan`, FW 14.42 bring-up)
- **Phase 4:** Native ORBIT TV interface (animated core, expandable chat, DualSense + USB keyboard)
- **Phase 5:** Authenticated phone/laptop remote clients (`orbit-server` + adapted `orbit-client`)
- **Phase 6:** Screenshot vision (`orbit-vision` + `mmproj`) & deeper game context
- **Phase 7:** Audio output/input & DualSense speaker/mic hardware testing
- **Phase 8:** In-game overlay & persistent companion R&D (retail-game coexistence investigation)

Detailed tasks, files, and acceptance criteria: [docs/ROADMAP.md](docs/ROADMAP.md).

---

## Verified Build Prerequisites & Current Build Instructions

### Desktop / Host — Existing ORBIT C++17 Foundation (`orbit-ps5/`)

Requires `g++` (C++17) and `make` (optional: `libsqlite3-dev` for `SQLITE=1`):

```sh
make -C orbit-ps5 all
make -C orbit-ps5 test
# Start a local llama-server (weights are not bundled in this repo):
LLAMA_SERVER_BIN=/path/to/llama-server ./orbit-ps5/scripts/run-llama-server.sh /path/to/Qwen3.5-0.8B-Q4_K_M.gguf
# In a second terminal:
./orbit-ps5/build/orbit_cli --config orbit-ps5/config/orbit.example.json
# Optional env-only API key (never written to JSON config):
ORBIT_API_KEY="your-local-key" ./orbit-ps5/build/orbit_cli --config orbit-ps5/config/orbit.example.json --probe-only
```

*Status:* `orbit_cli`, `orbit_tests`, and `ps5_entry_stub.cpp` compile cleanly with `-std=c++17 -O2 -Wall -Wextra -Wpedantic` (zero warnings) and pass **8/8** test groups including loopback TCP chunked/SSE framing, `ConfigStore`, and all 4 tone presets. End-to-end local inference was verified against `llama-server b12602` (`418fe97b5`) and `Qwen3.5-0.8B-Q4_K_M.gguf`.

### Desktop / Host — Existing React Reference UI (`src/`)

Requires Node.js (`package.json` uses Vite 8, React 19, TypeScript, Express):

```sh
npm install
npm run dev      # Express + Vite middleware on port 3000
npm run lint     # tsc --noEmit
npm run build    # Production static bundle in dist/
```

### Native PS5 Cross-Build (PS5LM Reference — NOT YET INTEGRATED WITH ORBIT)

Per `source/ps5lm/PS5LM-main/docs/BUILDING.md` (`DOCUMENTED BY UPSTREAM`, **not yet run in this environment**):

- Requires **x86-64 Linux** (Arch/CachyOS, Fedora 44, or Debian CI container), Clang/LLVM/LLD, CMake, Ninja, Meson, `glslang`, `shaderc`, `spirv-tools`, `vulkan-headers`, Python tools, etc.
- Requires unbundled external repositories in `.deps/src/`: `mihawk-99/PS5_Vulkan`, `mihawk-99/PS5_Mesa` (pinned `1ba9874` + `patches/mesa/*.patch`), and `mihawk-99/PS5_PayloadSDK` (pinned `b83202be73e930050e00de0f1b4d9ec46c0391bf` + `patches/sdk/*.patch`).
- Requires git submodules (`third_party/llama.cpp` at `d2bceda3d`, `third_party/ps5-homebrew-ui`, `third_party/ftpsrv`) plus the `ps5-opengl-sdk-1.0.0` release tarball (upstream BlackBearReloaded GitHub repos are gone; PS5LM documents a mirror release).
- **Do not run** PS5 cross-builds inside this container — neither `PS5_PayloadSDK`, `PS5_Vulkan`, `cmake`, nor `clang` is installed here.

---

## Known Limitations & Unresolved Questions

- **Firmware 14.42 is completely untested** with PS5LM's `PS5_Vulkan`/RADV stack, `compat_app.c`, `param.json` memory pool sizing, and `LoadExec` restarts.
- **Model switching leak:** PS5LM documents that unloading a model in-place leaves ~5 GiB held; it restarts itself via `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` (`VERIFIED IN SOURCE`, `source/ps5lm/PS5LM-main/docs/CONSOLE.md:226`).
- **Title storage write cliff:** Writes from a native title slow to ~1.2 MB/s after ~2.2 GB, requiring loopback `ftpsrv` on port `2123` (`DOCUMENTED BY UPSTREAM`).
- **Missing `mmproj` pin for Qwen 3.5 9B:** `ps5/app/suggested.hpp:61–64` pins `Qwen3.5-9B-Q4_K_M.gguf` as text-only (no `mmproj` pinned), even though `unsloth/Qwen3.5-9B-GGUF` hosts `mmproj-BF16.gguf` / `mmproj-F16.gguf`.
- **No microphone input code** exists in either PS5LM or ORBIT.
- **Overlay & retail-game memory coexistence** are unresolved R&D problems (see [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)).
- **Existing ORBIT has no `LICENSE` file yet**; integrating PS5LM triggers **`GPL-3.0-or-later`** obligations for the combined PS5 binary (see [LICENSES.md](LICENSES.md)).

---

## Licensing & Attribution

See [LICENSES.md](LICENSES.md) for full details.

- **PS5LM (`cobanov/PS5LM` `v0.13.0`):** `GPL-3.0-or-later` (`source/ps5lm/PS5LM-main/LICENSE`).
- **`llama.cpp` / `ggml`:** `MIT` (retain copyright notice).
- **Manrope font (in PS5LM):** `SIL OFL 1.1` (`source/ps5lm/PS5LM-main/ps5/app/assets/fonts/manrope-LICENSE.txt`).
- **ORBIT existing source:** No `LICENSE` file currently present; recommended to declare `GPL-3.0-or-later` for the unified PS5 application and retain permissive/compatible licensing for decoupled components.
- No proprietary Sony SDK files, firmware dumps, encryption keys, or model weights are stored in this repository.

---

## Development Guidelines

- Keep `orbit-core` **strictly portable C++17** with zero PS5 headers and host unit tests.
- Never hardcode model IDs, LAN IP addresses, or API keys.
- Label platform assumptions honestly — never invent `libSce*` headers or claim FW 14.42 compatibility without console logs.
- Work incrementally against [docs/ROADMAP.md](docs/ROADMAP.md), keeping the active build green after each milestone.
- Do not include exploit chains, jailbreak payloads, or PKG installer plumbing inside ORBIT.

*PlayStation and PS5 are trademarks of Sony Interactive Entertainment. ORBIT is an independent open-source project not affiliated with Sony Interactive Entertainment.*
