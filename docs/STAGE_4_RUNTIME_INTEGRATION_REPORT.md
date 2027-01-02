# ORBIT-PS5 Stage 4 — Runtime Integration Report

**Version:** `0.3.0` (`contentVersion` `01.003.000`)  
**Identity:** `PPSA94700` / `UP9000-PPSA94700_00-ORBITCOMPANION01`  
**Baseline:** Stage 3 Android Host API integration (`ORBIT-Android-Host v0.3.0-m3` contract)  
**Integrity:** 75 PS5LM patches preserved · 0 bundled GGUF models · Android repository untouched · Voice/audio code untouched

---

## 1. Scope & Architecture

Stage 4 wires the existing Stage 3 `OpenAiHttpProvider` (`RemoteLanHost` mode) and `PosixHttpTransport` directly into `OrbitApp`, `Dashboard` (**Settings → Connectivity**), and `main.cpp` without creating any parallel provider implementation or changing the Stage 3 protocol contract.

- **Provider routing (`OrbitApp::ask_sync`):** Selects between `LocalPs5` (loopback `llama-server` on `127.0.0.1:8081/v1` with existing offline fallback behavior) and `RemoteLanHost` (dedicated `remote_provider_` sharing `*transport_`).
- **No silent fallback:** When `RemoteLanHost` is active and fails (disabled, invalid endpoint, unreachable, `401`/`403`, `429`, `404`/empty models, `5xx`, timeout), `ask_sync()` returns `ok=false` with explicit state and **never** falls back silently to `LocalPs5` or `OfflineFallbackProvider`.
- **No per-turn discovery:** Model discovery (`GET /v1/models`) and health verification (`GET /health`) run only on explicit user/API calls (`test_remote_connection()`, `discover_remote_models()`), never before each inference turn.
- **No stale state across switches:** Switching providers or restarting ORBIT initializes remote state honestly to `Disconnected` until explicitly verified. `sync_runtime_endpoint()` never overwrites persisted `remote_host` settings or clobbers the status banner while `RemoteLanHost` is active.

## 2. Persistence & Secret Security

- **`orbit_config.json`:** Persists `active_provider` (`local_ps5` | `remote_lan_host`) and `remote_host` (`enabled`, `host`, `port`, `path_prefix`, `model`, `api_key_env`, timeouts, sampling parameters, `max_tokens <= 4096`). **Never** contains any `api_key` field.
- **Dedicated token file (`<data_root>/orbit_remote_token`):**
  - Stored via `save_secret_token_file()` with `lstat` symlink rejection (target and `.tmp`), `O_NOFOLLOW` when available, `chmod(0600)`, atomic `.tmp` + `rename`, max 1024 bytes, and CRLF/NUL/empty rejection.
  - Loaded via `load_secret_token_file()` with environment variable fallback (`api_key_env`, default `ORBIT_API_KEY`).
  - **PS5 filesystem caveat:** On retail/homebrew PS5 storage, POSIX permission bits (`0600`) may not be strictly enforced by the underlying filesystem. Therefore ORBIT also avoids displaying, logging, returning in errors, or exporting raw tokens in JSON, `orbit_runtime_status.txt`, notifications, or UI snapshots.
- **Secret redaction:** Diagnostics, status reports, `status_summary()`, `ui_snapshot()`, notifications, and `main.cpp` log lines redact/omit both local and remote API keys and omit prompt content.

## 3. Provider Health, Concurrency & Diagnostics

Extended `OpenAiHttpProvider`:
- `check_health()`: calls root `GET /health` without an `Authorization` header; rejects non-200 and malformed JSON responses.
- `test_connection()`: runs `check_health()` then Stage 3 `discover_models()`. Never reports TCP connect alone as success; empty `data: []` returns `ModelUnavailable`, not `Connected`.
- Thread-safe mutex (`state_mu_`) guarding `config_`, `discovered_model_`, `vision_supported_`, and `last_diag_` (never held during HTTP I/O).
- `update_config_if_idle()` prevents mutating provider configuration while a request is in flight.
- Safe `ProviderDiagnostics`: `last_error_category`, redacted error message, latency ms, HTTP status, token counts (`prompt`/`completion`/`total`), `usage_reported`, `finish_reason`, and `request_in_flight`.

## 4. Dashboard & Controller UI

Expanded **Settings → Connectivity** in `dashboard.hpp` / `dashboard.cpp` (12 rows, DualSense-navigable and scrollable on 1080p with synchronized pointer hit-testing and picker anchoring) and wired handlers in `main.cpp`:
- Inference provider selector (`Local PS5` / `Android Remote Host`)
- Remote host enabled toggle
- Remote host / IPv4 prompt (validated; no scheme/port/credentials/path)
- Remote port prompt (`1–65535`, default `8080`)
- Remote API key picker (`Set / Replace` opens blank prompt, `Clear` removes token file & memory; readout shows source only: `Set (token-file)`, `Set (env)`, `Set (memory)`, or `Not set`)
- Remote model picker (`Auto` + discovered models + current override)
- Test remote connection (async worker, off the 60 Hz UI loop)
- Discover remote models (async worker)
- Remote diagnostics info row (status, error category, HTTP code, latency, token usage, `cancel: off`)
- Existing `Loopback runtime`, `API key`, and `API endpoints & examples` rows preserved.

## 5. Known Android Host Limitations (Honest Documentation)

- **Ktor 3.0.3 CIO idle timeout (30s):** ORBIT-PS5 uses a 90s client header timeout and 40s stream idle timeout (`stream_idle_timeout_ms`), which does **not** override or solve Ktor 3.0.3 CIO's 30-second server-side idle timeout on the Android device.
- **Remote cancellation disabled:** `remote_cancel_verified` remains `false`; ORBIT-PS5 never calls `POST /v1/completions/cancel` and relies strictly on local cooperative cancellation.

## 6. Verification Executed

| Check | Status |
| :--- | :--- |
| `bash scripts/test-version-consistency.sh` | **PASS** (`0.3.0` / `01.003.000` / `PPSA94700`) |
| `bash scripts/test-verify-orbit-artifact.sh` | **PASS** (9/9 self-tests) |
| `make -C orbit-ps5 clean && make -C orbit-ps5 -j"$(nproc)" all` | **PASS** (17/17 core test suites, 0 warnings) |
| `bash scripts/test-orbit-app-host.sh` | **PASS** (25/25 host suites incl. `stage4_runtime_integration_tests` [149 checks], C++20 header syntax check, `-Werror`) |
| Repo integrity (`patches`, `gguf`, IDs, stray files) | **PASS** (75 patches, 0 GGUFs, IDs preserved, clean tree) |

**Not executed in this container:**
- PS5 cross-build (`prospero-clang++` / `prospero-lld` / `ps5-homebrew-ui` submodules absent; `dashboard.cpp` and `main.cpp` require CI cross-build rerun).
- PS5 FW 14.42 hardware installation/runtime test.
- Live LAN test against a physical Android phone running `ORBIT-Android-Host`.
