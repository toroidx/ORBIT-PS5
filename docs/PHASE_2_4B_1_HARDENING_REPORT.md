# ORBIT Phase 2.4B.1 — Visual Input Hardening Report

**Status:** Implemented & Host-Tested (awaiting user review before GitHub sync to `main`)
**Repository:** `toroidx/ORBIT-PS5` · **Branch:** `main`
**Version (unchanged during dev):** `ORBIT_VERSION = "0.2.2"` · `param.json` `contentVersion = "01.002.002"` (next release after approval: `0.2.3` / `01.002.003`)
**Identity (unchanged):** Title ID `PPSA94700` · Content ID `UP9000-PPSA94700_00-ORBITCOMPANION01`
**Architecture Mandate:** PS5 remains the **sole AI host**. Phone and laptop senders supply validated images over LAN only — zero client-side inference, zero retail-game framebuffer capture, zero second server or vision daemon.

---

## 1. Modified Files

| File | Summary of Hardening Changes |
| :--- | :--- |
| `orbit-ps5/src/core/visual_input.hpp` | Added decompression-bomb cap (`max_decoded_bytes = 36 MiB`), `decoded_byte_estimate`, `full_stream_verified`, `full_pixel_decode`, and `validator_name` fields on validation results. |
| `orbit-ps5/src/core/visual_input.cpp` | Implemented full IEEE 802.3 PNG CRC-32 + RFC 1950/1951 streaming DEFLATE/Adler-32 + exact scanline byte verification (including Adam7); hardened JPEG DQT/DHT/DRI/SOF0–SOF2/SOS/entropy-framing/EOI validator; added optional `#ifdef ORBIT_HAVE_STB_IMAGE` full pixel-decode cross-check; added `lstat()` symlink check on `capture_dir` itself, `extension_matches_format()`, and bounded `seen_` tracking (`1024` entries max). |
| `orbit-ps5/src/core/lan_frame_ingest.hpp` | Defaulted `bind_host` to `"127.0.0.1"`, added `allow_non_private_bind = false`, private/loopback IPv4 check, CSPRNG token generation (`192` bits), `0600` symlink-safe token file helpers, live rotation & invalidation APIs, per-IP rate limiting, separate header timeout (`3000 ms`) & upload deadline (`8000 ms`), and opportunistic worker reaping (`WorkerEntry`). |
| `orbit-ps5/src/core/lan_frame_ingest.cpp` | Enforced fail-closed private/loopback bind checks, zeroized token copies after comparison, cleared `config_.auth_token` after moving into `active_auth_token_`, added RAII `TempFileGuard` cleanup for `.upload_<id>.tmp` on every failure path, `lstat()` symlink rejection on `capture_dir`, `MSG_NOSIGNAL` send guard, `429` + `Retry-After` rate limiting (bounded map max `64` IPs), and `"transport":"http_trusted_lan_only"` on `/v1/frames/status` plus `"validator"` on `201` upload responses. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.hpp` | Added `Ps5StoragePaths::ingest_token_file` (`<data_root>/orbit_ingest_token`, outside the replaceable application directory). |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_ps5_adapter.cpp` | Populated `ingest_token_file` alongside persistent `/data/ORBIT/` paths. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_app.hpp` | Switched `visual_adapter_` from `std::unique_ptr` to `std::shared_ptr` to eliminate concurrent `set_visual_adapter()` / `poll_visual_input()` lifetime races; defaulted `start_lan_frame_ingest()` `bind_host` to `"127.0.0.1"`; added `rotate_lan_ingest_token()` and `invalidate_lan_ingest_token()`. |
| `source/ps5lm/PS5LM-main/ps5/app/orbit_app.cpp` | Implemented CSPRNG token generation + atomic `0600` save + live swap + local buffer zeroization + redacted logging for rotation, and live invalidation + token file removal; added `#include <algorithm>`. |
| `source/ps5lm/PS5LM-main/scripts/build-app.sh` | Opportunistically passes `-DORBIT_HAVE_STB_IMAGE -I "$llama/vendor/stb"` when compiling `visual_input.cpp` if `$llama/vendor/stb/stb_image.h` exists during CI cross-build. |
| `orbit-ps5/tests/visual_input_tests.cpp` | Replaced baseline tests with 6 comprehensive Phase 2.4B.1 hardening test groups covering every validation, security, concurrency, cleanup, rotation, rate-limit, and scheduling requirement. |
| `docs/PHASE_2_4B_VISUAL_INPUT_REPORT.md` | Cross-linked Phase 2.4B.1 hardening updates and current limitations. |
| `docs/BUILD_STATUS.md` | Added Visual Input & Hardened LAN Ingest matrix row and updated verification summary. |
| `docs/ROADMAP.md` | Updated status header and noted Phase 2.4B / 2.4B.1 progress without altering roadmap numbering. |

---

## 2. Security & Hardening Improvements

### LAN Frame Ingestion (`lan_frame_ingest.{hpp,cpp}`)
- **Explicit route allowlist preserved:** Only `POST /v1/frames` and `GET /v1/frames/status`; every other route returns `404`.
- **Fail-closed Bearer authentication:** Constant-time byte comparison (`constant_time_equals`), minimum `16`-character token, no hardcoded tokens, no token or `Authorization` header logging, no token or path exposure in UI/diagnostics/error JSON.
- **Token lifecycle & storage:** OS CSPRNG generation (`24` bytes from `/dev/urandom` → `48` hex chars / `192` bits), atomic `0600` symlink-safe persistence at `/data/ORBIT/orbit_ingest_token` (outside replaceable app directory), live `rotate_auth_token()` (old token immediately rejected with `401`), and live `invalidate_auth_token()` (zeroizes memory immediately and fails closed with `503`).
- **In-memory secret scrubbing:** Zeroizes `auth_header`, `presented_token`, and `expected_token` copies after verification; clears `config_.auth_token` after moving into `active_auth_token_`.
- **Network binding guard:** Default `bind_host` tightened from `0.0.0.0` to `127.0.0.1`; refuses wildcard `0.0.0.0` and public IPv4 addresses unless `allow_non_private_bind = true` is explicitly set.
- **Upload DoS & abuse controls:** Separate `header_timeout_ms` (`3000 ms`), `read_timeout_ms` (`5000 ms`), and `upload_deadline_ms` (`8000 ms`); per-IP request rate limit (`30` req / `10 s`) and auth-failure cooldown (`10` fails / `30 s`) returning `429` + `Retry-After` (bounded map max `64` IPs); strict `max_concurrent_uploads = 2` (`503` before buffering); strict `Content-Length` requirement (`411`/`413`/`400`); `MSG_NOSIGNAL` send guard.
- **Filesystem safety & cleanup:** Rejects symlinked `capture_dir` via `lstat()`; writes strictly server-generated `lan_<ms>_<seq>.<ext>` filenames inside canonical `capture_dir`; RAII `TempFileGuard` removes `.upload_<id>.tmp` on every error/disconnect/timeout path; opportunistic finished worker-thread reaping prevents unbounded thread metadata growth.

### Image Validation & Decoder Architecture (`visual_input.{hpp,cpp}`)
- **Decoder availability audited:** No `stb_image.h`, `libpng`, `libjpeg-turbo`, or `zlib` is vendored inside the repository (`third_party/llama.cpp` is cloned at CI time, where `vendor/stb` exists).
- **PNG (standalone full stream verification):** IEEE 802.3 CRC-32 check on every chunk; strict `IHDR`/`PLTE`/`IDAT`/`IEND` ordering and trailing-byte rejection; overflow-safe scanline calculation (including Adam7); streaming RFC 1950 zlib header/checksum + RFC 1951 stored/fixed/dynamic DEFLATE verifier into a fixed `32 KiB` window + Adler-32 checksum + exact decoded scanline byte count check (`full_stream_verified = true`).
- **JPEG (standalone strict structural & framing verification):** Validates `DQT`, `DHT` (including canonical Huffman over-subscription check), `DRI` length, strict `SOF0–SOF2` (8-bit, 1 or 3 components only — rejects 12-bit, CMYK, lossless, arithmetic), unique component IDs and sampling factors (`1..4`), `SOS` header, and full entropy-coded scan framing including multi-scan/restart markers and trailing-byte rejection after `EOI`.
- **Optional CI full pixel decode (`ORBIT_HAVE_STB_IMAGE`):** When `$llama/vendor/stb/stb_image.h` is present during CI cross-build, `build-app.sh` enables `stbi_load_from_memory()` cross-checking with dimension match verification and immediate `stbi_image_free()` (`full_pixel_decode = true`).
- **Bomb & extension guards:** `max_decoded_bytes = 36 MiB`, `max_pixels = 3840 × 2160`, `max_file_bytes = 4 MiB`, `extension_matches_format()` check (rejects valid PNG disguised as `.jpg`), `lstat()` symlink rejection on both files and `capture_dir`, and bounded `seen_` cache (`1024` entries max).

### Lifecycle, Memory & Thread Safety
- **Deadlock audit:** `OrbitApp::update_memory_snapshot()` releases `resources_.mutex_` before invoking `scheduler_.cancel_active_background()` or `visual_buffer_.on_pressure_level()`. `ResourceManager::run_cleanup()` invokes the `"visual_context_buffer"` callback unlocked, so calling `visual_buffer_.clear()` inside it cannot deadlock.
- **Adapter lifetime race fix:** `OrbitApp::visual_adapter_` converted from `std::unique_ptr` to `std::shared_ptr` so concurrent `set_visual_adapter()` and `poll_visual_input()` cannot dangle.
- **Zero-copy ownership:** Validated bytes move once into `std::shared_ptr<const std::vector<std::uint8_t>>`, shared read-only with `VisualContextBuffer` and `ImageAttachment`, and released immediately on eviction, clear, disable, or `Critical` memory pressure.
- **Failure isolation:** Normal text chat remains usable when visual input is disabled, paused, invalidated, low on memory, or running a text-only model.

---

## 3. Automated Test Coverage & Results

All suites compiled with `-std=c++17 -O2 -Wall -Wextra -Wpedantic` with **zero warnings** and passed:

| Suite | Result | Covered Hardening Cases |
| :--- | :--- | :--- |
| `orbit_tests` | **11 / 11 PASS** | JSON, memory store, game notes, config, HTTP/SSE, `/v1/models`, offline fallback |
| `resource_manager_tests` | **7 / 7 PASS** | Pressure hysteresis, KV clamping, exclusivity, vision buffers, unlocked cleanup re-entrancy |
| `visual_input_tests` | **6 / 6 PASS** | Valid RGB8 PNG (CRC-32 + DEFLATE + Adler-32), corrupt CRC, corrupt zlib/Adler-32 (valid chunk CRC), truncated/trailing PNG, bomb & pixel caps; strict JPEG (truncated, trailing, CMYK 4-comp, 12-bit, over-subscribed DHT, invalid scan marker, oversized dims); extension mismatch (`.jpg` containing valid PNG) & symlinked file/`capture_dir`; CSPRNG token gen, `0600` persistence, bind refusals (`8.8.8.8` / `0.0.0.0`), live rotation & invalidation; real concurrent saturation (`503`), partial disconnect + zero leftover `.upload_*.tmp` files, repeated upload/clear cycles (zero leaked `ResourceManager` bytes), rate limit (`429`), transport disclosure & zero token/path leakage; multimodal prompt ordering/gate, priority preemption & critical pressure purge |
| `orbit_app_ps5_host_test` | **8 / 8 PASS** | `OrbitApp` init (default visual input `Disabled`), input, remember, offline fallback, secret-free config, SSE text chat, async worker, clean shutdown |
| `orbit_ui_host_test` | **5 / 5 PASS** | Honest status derivation, tone presets, forget memory, live streaming |
| `test-verify-orbit-artifact.sh` | **9 / 9 PASS** | Valid fixture/ZIP, SHA-256 & manifest, non-exec/nested/`.part`/wrong-ID/missing-asset/version-mismatch rejections |
| `test-version-consistency.sh` | **OK** | `orbit_version=0.2.2`, `contentVersion=01.002.002`, `titleId=PPSA94700` |
| `bash -n` (`build-app.sh`, `test-orbit-app-host.sh`) | **OK** | Script syntax validation |

**Baseline Safeguard Checks:**
- PS5LM patch count: **`75`** (unchanged)
- `.gguf` files in repository: **`0`** (unchanged)
- Target A (`PPSA99575`), Title ID (`PPSA94700`), Content ID, `ORBIT_VERSION` (`0.2.2`), and `contentVersion` (`01.002.002`): **unchanged**

---

## 4. Honest Limitations & Disclosures

1. **Plain HTTP transport — trusted private LAN only:** `source/ps5lm/PS5LM-main/scripts/build-mbedtls.sh` builds mbedTLS strictly for **client-side HTTPS downloads**. No server-side TLS stack exists in `orbit_core` or host builds yet. Do not expose the frame-upload endpoint on public or untrusted shared networks.
2. **Standalone host JPEG decode caveat:** Without `ORBIT_HAVE_STB_IMAGE` (enabled automatically in CI when `$llama/vendor/stb/stb_image.h` exists), JPEG validation performs strict marker, Huffman table, frame, and entropy-scan framing verification but does **not** run full IDCT pixel decoding (`full_pixel_decode = false`). PNG performs full RFC 1950/1951 DEFLATE + CRC-32 + Adler-32 + scanline verification even standalone (`full_stream_verified = true`).
3. **Memory behavior:** Each uploaded frame is held briefly in a single allocation, validated before queuing, moved into `VisualContextBuffer` (max `4` frames / `8 MiB` `Normal`, `2` / `4 MiB` `Elevated`, `0` / `0` `Critical`), and pruned on disk above `16` files / `32 MiB` inside `/data/ORBIT/captures/`.
4. **Cross-build & PS5 FW 14.42 items NOT yet verified:**
   - GitHub Actions PS5 cross-build compilation of Phase 2.4B.1 (including verifying whether `$llama/vendor/stb/stb_image.h` triggers `ORBIT_HAVE_STB_IMAGE`).
   - Runtime LAN frame uploads over Wi-Fi/Ethernet to PS5 FW 14.42.
   - Token file creation/permissions (`0600`) and rotation/invalidation on `/data/ORBIT/orbit_ingest_token` on PS5 FW 14.42.
   - Live `llama-server-impl` multimodal (`mmproj`) inference and long-run memory drift on FW 14.42.
   - Optional opt-in read-only `/user/av_contents/photo/` probe on FW 14.42.
   - Retail-game coexistence (unsupported/unverified).
