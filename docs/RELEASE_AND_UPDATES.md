# ORBIT — Application Update Packaging Audit & Release Workflow

**App Identity (Immutable — Do NOT Change Across Updates):**
- **Title ID:** `PPSA94700`
- **Content ID:** `UP9000-PPSA94700_00-ORBITCOMPANION01`
- **Concept ID:** `94700`
- **Title Name:** `ORBIT`
- **Target Console:** PS5 Digital Edition · Firmware **14.42**

> **Constraint:** This document records audited packaging facts and a repeatable workflow. Do **not** change `titleId`/`contentId` or fabricate an unverified `.pkg` update package without console-side validation.

---

## 1. Current Packaging Audit

- **What CI currently produces:** A **ShadowMountPlus title directory layout** inside a ZIP archive:
  ```text
  title/PPSA94700/eboot.bin
  title/PPSA94700/sce_sys/param.json
  title/PPSA94700/sce_sys/icon0.png
  title/PPSA94700/sce_sys/pic0.dds
  title/PPSA94700/sce_sys/pic1.dds
  title/PPSA94700/sce_module/libc.prx
  title/PPSA94700/assets/
  title/PPSA94700/payloads/
  launch-PPSA94700.elf
  ```
- **Is this a Sony base `.pkg` or delta update `.pkg`?** **No.** It is a raw decrypted homebrew title folder mounted by **ShadowMountPlus** from `/data/homebrew/PPSA94700/` (not a retail-style base/patch `.pkg`).
- **Generating a valid PS5 update `.pkg`:** Retail/fPKG patch packages require Sony/community publishing tools matching the installed base package's `contentId` and passcode, plus `contentVersion` strictly higher than the installed base. That toolchain is **not** part of the current ORBIT GitHub Actions build and has **not** been tested for FW 14.42 homebrew deployment.

---

## 2. Immutable Identity & Resolved `contentVersion` Standard

| Field | Current Value | Rule |
| :--- | :--- | :--- |
| `titleId` | `PPSA94700` | **Immutable** — changing creates a separate app & loses icon association |
| `contentId` | `UP9000-PPSA94700_00-ORBITCOMPANION01` | **Immutable** — must stay identical across all updates |
| `conceptId` | `94700` | **Immutable** |
| `masterVersion` | `01.00` | Keep stable for base compatibility |
| `contentVersion` | `01.003.000` (`param.json`) | **Resolved** — matches `ORBIT_VERSION "0.3.0"` |

### `contentVersion` Rule (Now Standardized)
- `source/ps5lm/PS5LM-main/scripts/release-app.sh` and `scripts/verify-orbit-artifact.sh` enforce:
  ```text
  NN.NNN.NNN = (major + 1).minor.patch
  ```
  For `ORBIT_VERSION "0.3.0"` (`version.hpp:6`), the required `contentVersion` is **`01.003.000`**.
- **Version history & release alignment:**
  - Initial test build: `00.021.000`
  - Phase 2.3 pre-sync alignment: `ORBIT_VERSION "0.2.1"` → `"01.002.001"`
  - Phase 2.4–2.5 release build: `ORBIT_VERSION "0.2.2"` → `"01.002.002"`
  - Phase 2.6 build: `ORBIT_VERSION "0.2.3"` → `"01.002.003"`
  - Phase 2.7 build: `ORBIT_VERSION "0.2.4"` → `"01.002.004"`
  - Current Stage 3 build: `ORBIT_VERSION "0.3.0"` → **`"01.003.000"`** (strictly greater than prior builds; `scripts/test-version-consistency.sh` enforces dashboard, log, diagnostic, `param.json`, changelog, script, and doc consistency).
- **Future increments:** `0.3.1` → `01.003.001`, `0.4.0` → `01.004.000`, `1.0.0` → `02.000.000`. Do **not** decrease `contentVersion`.

---

## 3. PS5Upload Update Behavior & Data Persistence

### Does PS5Upload support updating over an existing install?
- **Current status:** **Unverified directly on FW 14.42 for ORBIT**, and community reports warn against **deleting/overwriting an active mounted folder in place** while ShadowMountPlus or the app is running (risk of hard freeze, NVMe database recovery, or `"Duplicate copy ignored"` errors).
- **Safe folder-update procedure (ShadowMountPlus):**
  1. Close ORBIT cleanly from the PS5 Home screen (verify it is not running).
  2. Back up `/data/ORBIT/` (config, memories, game notes) before replacing app binaries.
  3. Rename the existing `/data/homebrew/PPSA94700` to `/data/homebrew/PPSA94700.bak` (avoid deleting an actively mounted directory in place).
  4. Upload the new `PPSA94700/` folder to `/data/homebrew/PPSA94700/` via PS5Upload / FTP.
  5. Ensure executable permissions (`chmod 755` — or `777` if PS5Upload strips mode bits — on `eboot.bin` and `sce_module/libc.prx`, recursive if needed).
  6. Reboot the PS5, re-enable jailbreak payloads (`kstuff`), and let ShadowMountPlus rescan `/data/homebrew/`.
  7. Verify launch & UI, then delete `PPSA94700.bak`.

### Do `/data/ORBIT`, models, config, and memory survive updates?
- **Design Guarantee:** **Yes — by directory separation.**
  - Application binaries live in `/data/homebrew/PPSA94700/` (mounted read-only at `/app0/`).
  - User data lives completely outside `/app0/`:
    - `/data/ORBIT/orbit_config.json` (settings, personality tone — no API keys)
    - `/data/ORBIT/memory.json` (persistent memories)
    - `/data/ORBIT/games.json` (game profiles & notes)
    - `/data/ORBIT/models/` (downloaded GGUF weights & projectors)
    - `/data/ORBIT/app.log`, `orbit_runtime_status.txt`
  - *(Fallback when sandboxed without full storage: `/download0/ORBIT/` — note `/download0` IS title-scoped and would be wiped if the user chooses **Delete** on the app tile in the PS5 Home menu, whereas `/data/ORBIT/` survives even uninstalling the tile!)*
- **Hardware Verification Status:** **Not yet empirically tested on FW 14.42** — verify during the first ORBIT update after Phase 2.3.

---

## 4. Repeatable Release Workflow

1. Bump `ORBIT_VERSION` in `source/ps5lm/PS5LM-main/ps5/app/version.hpp`.
2. Bump `contentVersion` in `source/ps5lm/PS5LM-main/ps5/app/sce_sys/param.json` monotonically (keep `titleId`, `contentId`, `conceptId`, and `titleName` identical).
3. Run all host checks locally:
   ```sh
   make -C orbit-ps5 clean && make -C orbit-ps5 all && ./orbit-ps5/build/orbit_tests && ./orbit-ps5/build/resource_manager_tests
   bash scripts/test-orbit-app-host.sh
   bash scripts/test-verify-orbit-artifact.sh
   bash scripts/test-crossbuild-logging.sh
   ```
4. Sync `main` to GitHub and wait for `.github/workflows/orbit-ps5-crossbuild.yml` to pass both jobs.
5. Confirm `scripts/verify-orbit-artifact.sh` passes, zero Git `origin` fatal errors appear in the Target B log, and `SHA256SUMS.txt` + `artifact-manifest.json` are uploaded.
6. Deploy using the safe folder-update procedure in Section 3 (keep `/data/ORBIT/` untouched; test no-model launch first).
7. Record real FW 14.42 results in `docs/BUILD_STATUS.md` and `docs/ROADMAP.md`.
