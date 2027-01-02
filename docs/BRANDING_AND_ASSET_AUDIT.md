# ORBIT — Branding, Visual Asset & Residual Reference Audit

**Scope:** Phase 2.3 release audit (current version: `ORBIT_VERSION "0.3.0"`, `param.json` `contentVersion: "01.003.000"`).  
**App Identity (Unchanged):** `PPSA94700` · `UP9000-PPSA94700_00-ORBITCOMPANION01` · `ORBIT` · Concept ID `94700`  
**Constraint:** GPL-3.0-or-later notices, copyright headers, upstream attributions, Target A, the 75 PS5LM patches, and `/data/ORBIT` storage separation are preserved.

---

## 1. Visual Asset Inventory (`source/ps5lm/PS5LM-main/ps5/app/`)

| Asset Path | Dimensions / Format | Size | Role | Status |
| :--- | :--- | :--- | :--- | :--- |
| `sce_sys/icon0.png` | `512x512`, 8-bit RGB (`color_type=2`), sRGB, no alpha | 102,625 B | PS5 Home screen tile icon | **Replaced** with ORBIT emblem & wordmark (previously `PS5LM■`) |
| `sce_sys/source/background.png` | `3840x2160`, 8-bit RGB (`color_type=2`), sRGB, no alpha | 5,897,276 B | 4K source artwork for `pic0.dds` & `pic1.dds` | **Replaced** with ORBIT orbital artwork & `LOCAL PS5 AI COMPANION` tagline (previously `PS5LM■ / llama.cpp on PlayStation 5`) |
| `sce_sys/source/icon.svg` | Vector SVG | Replaced | Editable ORBIT icon source | **Replaced** with ORBIT vector artwork |
| `sce_sys/source/background.svg` | Vector SVG (3840x2160) | Replaced | Editable ORBIT 4K background source | **Replaced** with ORBIT vector artwork |
| `sce_sys/pic0.dds`, `sce_sys/pic1.dds` | DDS (generated in CI) | Generated | PS5 title banner / launch backdrop | **Auto-regenerated** by `scripts/build-app.sh` (lines 361–368) from `icon0.png` + `source/background.png` via `PS5_Vulkan/tools/prepare-assets.sh` |
| `assets/fonts/manrope-{200,500,600}.huifont` | Font binaries | Existing | Dashboard UI typography | **Retained** (license in `manrope-LICENSE.txt`) |
| `assets/audio/sfx/*.wav` | 12 PocketVibe UI WAV files | Existing | Neutral UI sound effects | **Retained** (no PS5LM branding) |

---

## 2. Category A — Unwanted Branding & Stale Paths (Removed / Updated)

All identified user-facing `PS5LM` labels and stale `/data/PS5LM/` runtime paths in `source/ps5lm/PS5LM-main/ps5/app/` have been updated to ORBIT:

- **`ps5/app/stats.cpp`** — `drives_from_metrics()` now reports `/data/ORBIT/models` and `<mount>/ORBIT/models` (previously displayed `/data/PS5LM/models`).
- **`ps5/app/dashboard.cpp`** — Header version string uses `"v" ORBIT_VERSION` instead of `"v" PS5LM_VERSION`.
- **`ps5/app/report.cpp` & `report_test.cpp`** — Debug report header (`# ORBIT debug report`), version line (`- ORBIT: ...`), and port `8081` label (`ORBIT's server`) updated; test fixtures updated in lockstep.
- **`ps5/app/fetch.cpp`** — Network pool renamed `ps5lm-fetch` → `orbit-fetch`; HTTP User-Agent updated `PS5LM/1.0` → `ORBIT/1.0`.
- **`ps5/app/ftp_writer.hpp` & `ftp_writer.cpp`** — Probe file moved `/data/PS5LM/.ps5lm-ftp-check` → `/data/ORBIT/.orbit-ftp-check`, anonymous password `PASS ps5lm` → `PASS orbit`, log strings updated to `ORBIT` / `bundled copy`.
- **`ps5/app/fleet_worker.hpp` & `fleet_worker.cpp`** — Log prefix `ps5lm-fleet:` → `orbit-fleet:`, error path `/data/PS5LM/app.log` → `/data/ORBIT/app.log`, env var error messages lead with `ORBIT_RPC_CACHE_GB` / `ORBIT_PARK_GB` while noting legacy `PS5LM_*` fallbacks.
- **`ps5/app/market.hpp`, `market.cpp`, `model_plan.hpp` & `model_plan_test.cpp`** — Default prompt cache dir updated `/data/PS5LM/cache/prompts` → `/data/ORBIT/cache/prompts`.
- **`ps5/app/main.cpp`** — Uses `ORBIT_VERSION` in reports; prefers `ORBIT_SCREEN`, `ORBIT_WORKER_SCREEN`, `ORBIT_RPC_CACHE_GB`, `ORBIT_PARK_GB`, and `ORBIT_BUSY_FPS` via `getenv_orbit()` with legacy `PS5LM_*` fallbacks; uses `data_path(...)` for fleet cache/park/request files; updates fleet notification & log prefixes to `ORBIT`.
- **`ps5/app/preview_main.cpp`** — PC preview mock paths, logs, and comments updated to `ORBIT` / `/data/ORBIT/`.
- **`ps5/app/storage.hpp`, `settings.hpp`, `log.hpp`** — Updated stale header comments from `/data/PS5LM` / `ps5lm-app:` to `/data/ORBIT` / `orbit-app:` (`log.hpp` output was already `orbit-app:`).
- **`scripts/release-app.sh` & `CHANGELOG.md`** — Reads `ORBIT_VERSION` (fallback `PS5LM_VERSION`), targets `PPSA94700`, packages `orbit-app-v<version>.zip`, includes `[0.3.0]` (and `[0.2.4]`/`[0.2.3]`/`[0.2.2]`/`[0.2.1]`) changelog entries, and enforces `contentVersion: "01.003.000"`.

---

## 3. Category B — Required Technical Provenance (Retained)

Retained intentionally for license compliance, copyright integrity, and honest attribution:

- All `SPDX-License-Identifier: GPL-3.0-or-later` headers, `LICENSES.md`, `ORBIT_FORK.md`.
- `source/ps5lm/PS5LM-main/payloads/ps5lm-ftpsrv-LICENSE.txt` and `ps5lm-ftpsrv-NOTICE.txt` (describes `patches/ftpsrv/` modifications).
- `source/ps5lm/PS5LM-main/CHANGELOG.md` entries `[0.13.0]` and earlier (upstream PS5LM history by cobanov).
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp` startup log provenance: `ORBIT version 0.3.0 (foundation: PS5LM 0.13.0)` (printed dynamically via `ORBIT_VERSION`).
- `source/ps5lm/PS5LM-main/docs/*`, `docs/ORBIT_FORK_ARCHITECTURE.md`, and upstream benchmark citations in `docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md` and `docs/BUILD_STATUS.md`.

---

## 4. Category C — Upstream Dependency & Internal ABI References (Retained)

Kept unchanged to avoid breaking builds, the 75 upstream patches, or existing user env configs:

| Reference | Location | Reason Retained |
| :--- | :--- | :--- |
| `source/ps5lm/PS5LM-main/` directory | Repo layout | Upstream foundation path referenced by CI workflow, scripts, and docs |
| `namespace ps5lm` / `ps5lm::` | `ps5/app/*` | Internal C++ namespace across inherited runtime & host tests |
| `PS5LM_VERSION` macro alias | `ps5/app/version.hpp:7` | Temporary alias pointing to `ORBIT_VERSION` for inherited code |
| `kOwnFtpsrvElf = "/app0/payloads/ps5lm-ftpsrv.elf"` | `ps5/app/ftp_writer.hpp:108`, `build-app.sh`, `verify-orbit-artifact.sh` | Bundled ftpsrv payload filename shared across build/verify pipeline |
| `ps5lm_glapi_tls_context_init`, `ps5lm_rpc_cache_write`, `ps5lm_prompt_cache_write{,_ex}`, `ps5lm_rpc_park_write`, `ps5lm_activity_{begin,data,end}`, `ps5lm_heap_trim`, `ps5lm_direct_free_bytes` | `display.cpp`, `rpc_cache_writer.cpp`, `prompt_cache_writer.cpp`, `rpc_park_writer.cpp`, `activity.cpp`, `heap_info.cpp` | C ABI hook symbols wired directly to the 75 upstream `patches/` |
| `ps5lm_ckpt_` cleanup prefix | `ps5/app/main.cpp:140` | Cleans orphaned checkpoint files left by upstream builds |
| `PS5LM_*` env var fallbacks | `ps5/app/main.cpp:985,1015-1016,1084,1103,1410` | Backwards-compatible fallback when `ORBIT_*` is unset |
| `patches/` directory (`75` `.patch` files) & `PS5LM_SELF_MAGIC` | `source/ps5lm/PS5LM-main/` | Unmodified upstream patch stack and build flag |
