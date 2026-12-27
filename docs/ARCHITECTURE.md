# ORBIT — Unified Architecture

This document defines the target architecture for **ORBIT**, integrating **Qwen** (local weights), **PS5LM `v0.13.0` technology** (native PS5 GPU inference runtime), and **ORBIT** (companion intelligence, memory, game context, UI, voice, vision, and remote LAN access).

> **Evidence Labels:** `VERIFIED IN SOURCE`, `DOCUMENTED BY UPSTREAM`, `EXTERNALLY REPORTED`, `ESTIMATED`, `UNVERIFIED / REQUIRES HARDWARE TEST`.  
> **Status:** Target PS5 architecture — **Phase 1 desktop-hosted prototype is complete** (`orbit-ps5/` connects cleanly to local `llama-server b12602` + Qwen 3.5). PS5LM native PS5 integration has **not** started yet.

---

## 1. Design Principles

1. **One product, one primary host:** The PS5 hosts Qwen locally inside ORBIT; phones and laptops connect to the PS5 over LAN rather than running separate model copies.
2. **One inference engine, zero duplicate servers:** Reuse PS5LM's `llama.cpp` + `ggml-vulkan` + Mesa RADV stack (`llama-server-impl` / in-process C API) rather than rewriting inference or running two competing HTTP servers.
3. **Strict portability boundary:** `orbit-core` remains pure C++17 with zero PS5 headers so conversation logic, memory, config, and tests compile and run on Linux/macOS/Windows without a PS5 SDK.
4. **Honest capability boundaries:** Clearly separate:
   - Screenshot import/vision vs. live framebuffer capture
   - Standalone native title vs. floating overlay over retail games
   - Localhost/LAN API service vs. DualSense mic/speaker hardware access
5. **Offline-first & private:** Zero mandatory internet access, cloud account, or third-party API keys.

---

## 2. Logical Component Architecture

```mermaid
flowchart TB
  subgraph Clients["Remote Devices (Trusted Home LAN)"]
    Phone["Phone / Tablet\n(orbit-client PWA)\nMic STT · TTS · Screenshot Upload"]
    Laptop["Laptop / CLI / Tools\n(OpenAI-Compatible Client)\nChat · Coding · Image Upload"]
  end

  subgraph PS5["PlayStation 5 Native Title (ORBIT — fSELF / eboot.bin)"]
    subgraph Server["orbit-server"]
      Auth["Bearer Auth & Pairing Token\nSize/Rate Limits · CORS"]
      API["OpenAI /v1/* & /orbit/v1/*\nHTTP + SSE Streaming"]
    end

    subgraph UI["orbit-ps5 (Native Platform & TV UI)"]
      CoreUI["Animated ORBIT Core\n(ps5-homebrew-ui / ps5-opengl)"]
      Input["DualSense (libScePad)\n+ USB Kbd/Mouse/CEC (UsbInput)"]
      Audio["IAudioOutput / IAudioInput\n(AudioOut chimes; Mic UNVERIFIED)"]
      Platform["compat_app.c · ftpsrv (2123)\nLoadExec switcher · Storage"]
    end

    subgraph Core["orbit-core (Portable C++17 — Zero PS5 Headers)"]
      Conv["ConversationManager\nSliding Context · /remember"]
      Pers["Personality & Prompt Builder\nTone · Verbosity · Instructions"]
      Mem["IMemoryStore\n(SQLite3 / Atomic JSON)"]
      Games["GameNotesManager\nProfiles · Guides · Checklists"]
      Cfg["ConfigStore\n(Runtime JSON, No Secrets)"]
    end

    subgraph Vision["orbit-vision"]
      Ingest["Screenshot Ingest\n(LAN Upload · Inbox · USB)"]
      Prep["Decode · Validate · Downscale\n(Within mmproj token cap)"]
    end

    subgraph Infer["orbit-inference (Reused PS5LM Stack)"]
      Plan["Model Planner & Resource Guard\n(model_plan.cpp · GGUF + mmproj)"]
      Engine["llama.cpp (d2bceda3d) + mtmd\n(llama-server-impl / patches/)"]
      GPU["ggml-vulkan + Mesa RADV\n(PS5_Vulkan · Unified Direct Mem)"]
    end

    subgraph Future["Future R&D (Isolated)"]
      Overlay["ShellUI Floating Overlay\n(UNVERIFIED on FW 14.42)"]
      LiveCap["Live Framebuffer Capture\n(UNVERIFIED on FW 14.42)"]
    end
  end

  Phone -- "HTTP + SSE (Bearer)" --> Auth
  Laptop -- "HTTP + SSE (Bearer)" --> Auth
  Auth --> API
  API --> Conv
  API --> Ingest
  API --> Mem
  API --> Games

  Input --> CoreUI
  CoreUI --> Conv
  CoreUI --> Audio
  CoreUI --> Ingest
  Ingest --> Prep
  Prep --> Conv

  Conv --> Pers
  Conv --> Mem
  Conv --> Games
  Cfg -.configures.-> API
  Cfg -.configures.-> Plan
  Cfg -.configures.-> Pers

  Conv -- "IInferenceProvider" --> Engine
  Plan --> Engine
  Engine --> GPU
  Platform -.runtime/storage.-> Engine
  Platform -.GL/EGL isolated symbols.-> CoreUI
```

---

## 3. Module Responsibilities

| Module | Language / Runtime | Core Responsibilities | Reuses From |
| :--- | :--- | :--- | :--- |
| **`orbit-core`** | Portable C++17 | `ConversationManager`, `PersonalityConfig` & system prompt builder, `IMemoryStore` (`SqliteMemoryStore` / `FileMemoryStore`), `GameNotesManager`, `ConfigStore` *(implemented in Phase 1)*, `IInferenceProvider`, `json_min`, `PosixHttpTransport` *(chunked+SSE & headers fixed)*, unit & loopback tests *(8/8 passing)*. | `orbit-ps5/src/core/` & `orbit-ps5/src/providers/` |
| **`orbit-inference`** | C++17/C++20 + PS5LM patches | Loads GGUF + optional `mmproj` onto RDNA 2 via `ggml-vulkan` & RADV; applies `model_plan` memory/context/`-ub` planning; handles clean model switches via `LoadExec` (`sceSystemServiceLoadExec`); exposes `IInferenceProvider` to `orbit-core` and loopback inference to `orbit-server`. | `source/ps5lm/PS5LM-main/` (`llama.cpp` `d2bceda3d`, `patches/`, `model_plan.hpp/.cpp`, `PS5_Vulkan`, `PS5_Mesa`) |
| **`orbit-server`** | C++17/C++20 (single public port) | Single authenticated LAN HTTP/SSE server for phones, laptops, and external OpenAI/Anthropic clients. Handles pairing token auth, request validation, rate/concurrency caps (`1` active generation), ORBIT context injection (opt-in header or dedicated `/orbit/v1/*` routes), memory/game sync, and screenshot upload. | Adapts PS5LM's `cpp-httplib` / `llama-server-impl` activity hooks (`patches/0007`) |
| **`orbit-ps5`** | C++20 / C (Prospero title) | Native TV UI (minimalist dark canvas, animated circular cyan core, expandable chat drawer, game notes view, virtual keyboard), DualSense + USB keyboard/mouse/CEC input, modular `IAudioOutput`/`IAudioInput`, `compat_app.c` POSIX shims, loopback `ftpsrv` (2123) for large model writes, storage fallback (`/data/ORBIT` vs `/download0/ORBIT`), telemetry (`ps5-exporter` if compatible on 14.42). | `compat_app.c`, `usb_input.hpp/.cpp`, `ftp_writer.hpp/.cpp`, `storage.hpp/.cpp`, `ps5-homebrew-ui` + `ps5-opengl` (symbol-isolated) |
| **`orbit-vision`** | Portable C++17 | Screenshot ingestion from LAN upload, user-placed inbox folder, or USB; magic-byte validation (`PNG`/`JPEG`); decode + aspect-preserving resize capped to `mmproj` token budget (`kVisionImageCap = 1280` tokens per `model_plan.hpp:133`); feeds multimodal content to `orbit-inference`. | `patches/0021-mtmd-warm-qwen-vl-at-the-image-cap.patch`, `0022`, `0104` |
| **`orbit-client`** | TypeScript / React SPA (served statically from LAN or run on phone/laptop) | Responsive companion web/PWA client connecting to PS5's `orbit-server`. Provides browser STT/TTS voice fallback, camera/screenshot upload, game notes editor, memory inspector, and device pairing settings. | Evolved from existing `src/` React/Vite prototype |

---

## 4. Inference Request Flow (Eliminating Competing Servers)

PS5LM runs `llama-server(argc, argv)` on a background thread on port `8081` (`VERIFIED IN SOURCE`, `source/ps5lm/PS5LM-main/ps5/app/main.cpp:6,80,154`). Running a *second* unrelated server that duplicates inference would waste RAM and complicate GPU locking.

**Recommended single-engine topology:**

```mermaid
sequenceDiagram
  participant Client as Phone / Laptop / PS5 TV UI
  participant Server as orbit-server (Single Public Port)
  participant Core as orbit-core
  participant Vision as orbit-vision
  participant Llama as llama-server-impl (Loopback 127.0.0.1)

  Client->>Server: POST /orbit/v1/chat (text + optional image, Bearer token)
  Server->>Server: Verify token, payload cap, acquire 1-slot inference lock
  opt Has screenshot attachment
    Server->>Vision: Validate & downscale image to mmproj cap
    Vision-->>Server: Normalized image bytes / base64
  end
  Server->>Core: Build system prompt + memories + active game + context window
  Core-->>Server: InferenceRequest
  Server->>Llama: POST 127.0.0.1:<internal>/v1/chat/completions (stream: true)
  Llama-->>Server: SSE token deltas (ggml-vulkan / RADV)
  Server-->>Client: Streamed SSE deltas + core state transitions
  Server->>Core: Persist user & assistant turn to IMemoryStore
```

**Why loopback `llama-server-impl` behind `orbit-server`?**
- Keeps **all** of PS5LM's battle-tested OpenAI/Anthropic/`/v1/systemone`/`/v1/introspect`, grammar, MTP speculative decoding, prompt disk cache, and `mtmd` vision warm-up patches working with **zero** invasive rewrites.
- Gives external coding tools (OpenCode, Codex, Claude Code) clean pass-through on `/v1/chat/completions` & `/v1/messages` (without ORBIT gaming persona leaking unless `X-Orbit-Context: 1` or `/orbit/v1/*` is called).
- Enforces **single-source authentication**, memory persistence, and a strict 1-slot GPU queue so a laptop request never races the TV UI.
- *Alternative (Phase 3+ optimization):* For local PS5 TV UI turns only, `orbit-inference` can also bypass HTTP and bind directly if profiling shows measurable overhead, though loopback latency is typically negligible (<1 ms) compared to token generation.

---

## 5. Memory & Persistence Architecture

### 5.1 PS5 Runtime Memory Layout (`VERIFIED IN SOURCE` for ≤13.60; `UNVERIFIED` on 14.42)

| Pool | Value on PS5 (Non-Pro) | Source / Notes |
| :--- | :--- | :--- |
| **Title Direct Memory** | **12.1875 GiB** (`13.375 GiB` on PS5 Pro; was `11.4375 GiB` before v0.9.1) | `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:116–122`) when `amm` block is removed and `kernel.flexibleMemorySize = 256 MiB` (`268435456` in `param.json:23`). |
| **Title Flexible Memory** | `256 MiB` declared (default `448 MiB`); ~111–148 MiB free on 11.60 | `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:122`). `patches/sdk/0005` draws 2 MiB heap segments from flexible memory first (keeping 64 MiB reserve). |
| **Screen (`ps5-homebrew-ui` + `ps5-opengl`)** | **~0.35 GiB** direct memory (`11.38 → 11.03 GiB` free) | `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:230`). Disabling screen (`SCREEN=off`) frees this for larger models/contexts. |
| **Payload Process Limit** | **0 direct memory**; 6.25 GiB malloc ceiling; 6.00 GiB max single block; only CPUs 9/11/13/14/15 (`0xea00`) | `VERIFIED IN SOURCE` (`docs/CONSOLE.md:18–30`). Why ORBIT **must** run as a **native title**, not an `elfldr` payload. |
| **Model Switching** | Unloading in-place leaves **~5 GiB** held | `DOCUMENTED BY UPSTREAM` (`docs/CONSOLE.md:226`). PS5LM restarts itself via `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)`. |

### 5.2 Application Data Persistence (`IMemoryStore`)

- **Primary (when `libsqlite3.a` is cross-compiled):** `SqliteMemoryStore` (`orbit-ps5/src/core/memory_store.hpp:58–80`) using parameterized `sqlite3_prepare_v2` / `sqlite3_bind_*` statements.
  - Existing tables: `memories`, `messages` (`idx_messages_conv`).
  - Planned tables: `conversations`, `games`, `game_checklists`, `game_guides`, `settings`.
- **Fallback (zero-dependency):** `FileMemoryStore` using atomic temp-file writes (`std::rename`).
- **Storage root resolution:** Mirror PS5LM's `storage.hpp` pattern — prefer `/data/ORBIT/` when the HEN grants full storage access, with fallback to app-sandbox `/download0/ORBIT/` (up to 16 GB per `docs/CONSOLE.md` / `README.md:145`).
- **Large model writes:** Reuse PS5LM's loopback `ftpsrv` (`ftp_writer.cpp`, port `2123`, `REST`/`STOR`) for any `.gguf`/`.mmproj` >2 GB because native title writes degrade to ~1.2 MB/s after ~2.2 GB (`DOCUMENTED BY UPSTREAM`).

---

## 6. Local Network & Multi-Device Design

- **Bind address:** `0.0.0.0:<port>` (configurable; avoid clashing with PS5LM's `8081` if users ever compare side by side).
- **Security:**
  - Opt-in or default-enabled **Bearer API key** (`Authorization: Bearer <token>`), generated randomly on-console (PS5LM's `make_api_key()` in `ps5/app/settings.hpp:38` uses 24 unambiguous alphanumeric chars for TV display — easy to reuse).
  - Constant-time token compare; never commit or hardcode keys.
  - Optional pairing QR code rendered on TV containing `http://<ps5-ip>:<port>` and pairing token for one-time phone setup.
  - Explicit CORS allowlist (`LLAMA_ARG_CORS_ORIGINS` pattern) rather than wildcard `*` when auth is enabled.
  - Strict payload caps: JSON text (`256 KB`), screenshot upload (`8 MB`, magic-byte verified PNG/JPEG only).
- **Proposed API Surface:**
  - `GET /v1/models` — OpenAI model discovery (plus `vision_supported` & `ctx_max`).
  - `POST /v1/chat/completions` — OpenAI-compatible chat + SSE streaming + multimodal `image_url` (`data:` base64). Clean pass-through unless `X-Orbit-Context: 1`.
  - `POST /v1/messages` — Optional Anthropic-compatible pass-through (inherited from PS5LM's `llama-server`).
  - `POST /v1/systemone` — Optional decision-model endpoint (inherited from PS5LM, useful for fast structured game-state checks later!).
  - `GET /orbit/v1/status` — Active model, free direct/flexible memory, telemetry (if available on 14.42), audio/vision capability flags.
  - `GET|POST|DELETE /orbit/v1/memory` — Sync persistent ORBIT memories.
  - `GET|POST|PUT /orbit/v1/games` — Sync game profiles, guides, notes, checklists.
  - `POST /orbit/v1/vision/ask` — Screenshot upload + question routed through `orbit-vision`.
  - `POST /orbit/v1/voice/utterance` — STT transcript intake from phone/laptop `orbit-client`.

---

## 7. Vision, Audio & Overlay Boundaries

### 7.1 Screenshot Import vs. Live Framebuffer Capture

| Capability | Classification | Technical Reality |
| :--- | :--- | :--- |
| **Screenshot import (`orbit-vision`)** | **Achievable (Phase 6)** | Phone/laptop uploads PNG/JPEG over LAN, or user drops image into `/data/ORBIT/inbox/` / USB. Passed through `mtmd` + `mmproj` (already patched in PS5LM via `patches/0021`, `0022`, `0104`). |
| **Retail Capture Gallery direct read** | **Unverified** | Requires checking sandbox read permissions for Sony's media capture directory under FW 14.42. |
| **Live game screen / framebuffer capture** | **Separate R&D (`UNVERIFIED`)** | Reading a running retail game's live GPU framebuffer requires privileged system display capture or compositor hooks. **Not** provided by `orbit-vision` or `mmproj`. |

### 7.2 Audio & DualSense

- **Verified in PS5LM source (`VERIFIED IN SOURCE`):** `hui::ps5::AudioOut` plays SFX cues (`source/ps5lm/PS5LM-main/ps5/app/main.cpp:1321–1326`) to standard audio output. `usb_input.hpp/.cpp` reads DualSense (via `hui::ps5::Pad`), USB keyboard (`libSceKeyboard.sprx`), mouse, and HDMI-CEC remote (`scePadOpen`).
- **Missing / Unverified:** **Zero** `libSceAudioIn` or DualSense built-in microphone capture code exists in either PS5LM or ORBIT. DualSense **speaker** routing (`libSceAudioOut` controller port type) is also **unverified on FW 14.42**.
- **Strategy:** Keep `IAudioOutput` / `IAudioInput` strictly modular. Ship **Tier 1** voice via `orbit-client` (phone/laptop mic STT + TTS playback), **Tier 2** PS5 `AudioOut` chimes/optional lightweight TTS (e.g., eSpeak-NG), and **Tier 3** isolated FW 14.42 hardware probe for DualSense mic/speaker.

### 7.3 Standalone Title vs. Retail-Game Overlay & Memory Coexistence

- **Standalone Title (Phases 3–7):** Full-screen ORBIT app owning `ps5-opengl` + `RADV` + `12.1875 GiB` direct memory. Users playing a retail game keep `orbit-client` open on a phone/laptop next to them — or switch apps.
- **Floating In-Game Overlay (Phase 8 — Separate R&D):**
  - Drawing over a retail game requires a privileged `ShellUI` / compositor hook payload (separate from an ordinary native title), whose offsets shift per firmware and are **unverified on FW 14.42**.
  - **Execution-mode & memory coexistence investigation:** On a 16 GB unified-RAM PS5, retail games claim most available direct memory. Whether a *background* resident model (e.g., tiny 0.8B/2B Q4) can coexist with a retail game — or whether an overlay must act purely as a **thin UI** calling a LAN host (PC/second PS5/phone) while a heavy game runs — **must be measured on hardware**. Do not assume either way without testing.

---

## 8. Long-Term Repository Structure & Migration Plan

### Current Layout (No Files Moved Yet)
- Archives at repo root: `PS5LM.zip`, `orbit-dec-27-2026-5-19-38-am (1).zip`
- Extracted audit trees: `source/ps5lm/PS5LM-main/`, `source/orbit-existing/`
- Active prototype code: `orbit-ps5/` (C++17), `src/` + `server.ts` (React/Express reference)

### Proposed Target Structure (Execute Incrementally in Phases 2–5)

```text
/
├── source-archives/           # Move untouched original ZIPs here (Phase 0/2)
├── source/
│   ├── orbit-core/            # Promoted from orbit-ps5/src/core/ + providers/ (zero PS5 deps)
│   ├── orbit-inference/       # PS5LM llama.cpp wrapper, model_plan, Vulkan/RADV glue
│   ├── orbit-server/          # Authenticated LAN HTTP/SSE server
│   ├── orbit-ps5/             # Native PS5 title UI, compat_app.c, input, audio, ftpsrv
│   ├── orbit-vision/          # Screenshot ingest, validation, resize, mmproj bridge
│   └── orbit-client/          # Adapted from root src/ React/Vite prototype (phone/laptop PWA)
├── third_party/               # Git submodules: llama.cpp (d2bceda3d), ps5-homebrew-ui, ftpsrv, stb
├── patches/                   # Tracked PS5LM patches (llama.cpp, fleet, ftpsrv, mesa, sdk)
├── tests/                     # Host C++17 unit & loopback integration tests
└── docs/                      # Architecture, roadmap, audit, build status
```

**Migration rule:** Move modules **only** when starting their owning phase, updating `CMakeLists.txt` / `Makefile` in the same commit so the project stays buildable after every milestone.
