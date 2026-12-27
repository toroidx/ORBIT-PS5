# ORBIT — Native C/C++ PS5 Homebrew Companion

Portable C++17 core, OpenAI-compatible LAN HTTP provider (PocketPal / Qwen3-1.7B on OnePlus phone), modular audio/input/renderer interfaces, and honest firmware 14.42 integration stubs.

## Layout

- `docs/PS5_FEASIBILITY_ASSESSMENT.md` — Verified ecosystem findings, rendering/networking/controller/audio analysis, and explicit firmware 14.42 unknowns.
- `src/core/` — Portable ORBIT Core (zero PS5 headers): types, minimal strict JSON parser/serializer, personality prompt composer, persistent memory store (`FileMemoryStore` + compile-gated parameterized `SqliteMemoryStore`), game notes/checklists, and `ConversationManager`.
- `src/providers/` — Modular AI inference layer: `IInferenceProvider`, `IHttpTransport`, BSD/POSIX socket `PosixHttpTransport` (plain LAN HTTP/1.1, timeouts, chunked decoding, SSE line callbacks), `OpenAiHttpProvider` (`/v1/models`, `/v1/chat/completions`, retries, optional Bearer auth, honest states), `OfflineFallbackProvider`, and reserved `LlamaCppFutureProvider`.
- `src/platform/` — Abstract `IRenderer`, `IInputController`, `IAudioOutput`, `IAudioInput` interfaces plus `ps5/` entry stub and verification checklist (no invented `libSce*` headers).
- `src/app/main_cli.cpp` — Runnable host CLI harness to test ORBIT Core directly against PocketPal on your LAN today.
- `tests/orbit_core_tests.cpp` — Unit test suite verifying JSON, persistence, game notes, provider states, auth, SSE streaming, retries, and offline fallback.

## Build & Run (Host)

```sh
cd orbit-ps5
make test
make cli
./build/orbit_cli 192.168.1.50 8080
```

Set `ORBIT_API_KEY` in the environment if your local PocketPal / LAN endpoint requires Bearer auth. Pass `SQLITE=1` to enable `SqliteMemoryStore` when `libsqlite3-dev` (or cross-compiled `libsqlite3.a`) is available.

## PS5 Cross-Compile Skeleton

```sh
PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk make -C orbit-ps5 ps5-stub
```

Review `docs/PS5_FEASIBILITY_ASSESSMENT.md` and `src/platform/ps5/README.md` before binding `libSceVideoOut`, `libScePad`, `libSceAudioOut`, or `libSceAudioIn` stubs on firmware 14.42.
