# Phase 2.2B Report — Pre-Hardware Deployment Readiness

> **Verified baseline:** GitHub Actions Run #6 (`52134211606`), commit `4d505959d15ccf0311cba0f6422bdc7d9642c08a` — both **ORBIT C++17 Desktop Regression Tests** and **PS5 Cross-Build (Target A Stock + Target B ORBIT)** passed.  
> **Target console:** PS5 Digital Edition · Firmware **14.42** (`UNVERIFIED / REQUIRES HARDWARE TEST`)  
> **Scope:** Focused deployment-readiness audit and fixes. No Phase 2.3 work, no Qwen/model changes, no Target A or backup ZIP edits, no runtime replacement, and no upload server added.  
> **Workspace note:** The uploaded Run #6 Target B artifact ZIP and raw build logs were **not** present in this AI Studio workspace filesystem during this audit; all findings below were verified directly against repository source, pinned upstream `PS5_Vulkan` (`f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed`), and the exact error output supplied in the request.

---

## 1. Artifact Structure Audit (`title/PPSA94700/` + `launch-PPSA94700.elf`)

`source/ps5lm/PS5LM-main/scripts/build-app.sh` produces the ShadowMountPlus title layout unchanged:

```text
title/
  PPSA94700/
    eboot.bin                      (0755, fSELF magic 0x1D3D154F)
    sce_sys/
      param.json                   (titleId: PPSA94700, contentId: UP9000-PPSA94700_00-ORBITCOMPANION01, titleName: ORBIT)
      icon0.png
      pic0.dds
      pic1.dds
    sce_module/
      libc.prx                     (0755)
    assets/
      fonts/                       (manrope-200/500/600.huifont, manrope-LICENSE.txt, dejavu-sans-mono.huifont, DejaVu-LICENSE.txt)
      audio/sfx/glass/             (12 UI WAV cues + NOTICE.txt)
    payloads/
      ps5-exporter.elf             (pinned v0.2.0 SHA-256: 0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8)
      ps5-exporter-NOTICE.txt
      ps5lm-ftpsrv.elf
      ps5lm-ftpsrv-LICENSE.txt
      ps5lm-ftpsrv-NOTICE.txt
launch-PPSA94700.elf               (optional elfldr launcher payload; NOT inside PPSA94700/)
SHA256SUMS.txt                     (added in CI by scripts/verify-orbit-artifact.sh)
artifact-manifest.json             (added in CI by scripts/verify-orbit-artifact.sh)
DEPLOYMENT_README.md               (copied from ps5/DEPLOYMENT_README.md beside title/)
FIRST_LAUNCH_CHECKLIST.md          (copied from ps5/FIRST_LAUNCH_CHECKLIST.md beside title/)
```

### Audit Conclusion
- **Layout preserved verbatim.** `title/PPSA94700/` matches ShadowMountPlus's expected unpacked title folder layout (`/data/homebrew/PPSA94700/`).
- **Important transfer distinction:** The outer GitHub Actions artifact ZIP wraps `title/PPSA94700/` and `launch-PPSA94700.elf` together with helper docs/checksums. Users must **extract the ZIP on a PC first** and upload only the inner `PPSA94700/` directory to `/data/homebrew/PPSA94700/` — matching the same general ShadowMountPlus/ProsperoStore workflow without double-nesting.
- **Keep `launch-PPSA94700.elf` on PC** (optional `elfldr` port `9021` launcher helper).

---

## 2. Root Cause & Fix: `fatal: 'origin' does not appear to be a git repository`

### Exact Source
1. `scripts/setup-ps5-deps.sh` (`fetch_pinned()`) initialized every pinned dependency repository (including `PS5_Vulkan/.deps/native/bc7enc_rdo` at commit `b9438627eef73a1157e84201b6fa6eb2ffd6d9f0`) using:
   ```bash
   git -C "$dir" init -q
   timeout 180 git -C "$dir" fetch -q --depth 1 "$url" "$rev"
   git -C "$dir" checkout -q --detach FETCH_HEAD
   ```
   **No `origin` remote was ever registered in `.git/config`.**
2. Immediately after `eboot-ppr.bin` is signed (`source/ps5lm/PS5LM-main/scripts/build-app.sh:355`), because `ps5/app/sce_sys/pic0.dds` is not committed in the repo, `build-app.sh:362` invokes:
   ```bash
   (cd "$vk" && bash tools/setup-asset-dependencies.sh > /dev/null && ...)
   ```
3. Inside pinned upstream `mihawk-99/PS5_Vulkan` (`f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed`), `tools/setup-asset-dependencies.sh` executes:
   ```bash
   git -C "$cache" fetch --quiet origin "$revision" || true
   ```
   Because `$cache` (`bc7enc_rdo`) had no `origin` remote, Git emitted to stderr (unredirected by `> /dev/null`):
   ```text
   fatal: 'origin' does not appear to be a git repository
   fatal: Could not read from remote repository.
   ```
   The trailing `|| true` allowed `setup-asset-dependencies.sh` to continue using the already-fetched pinned commit, which is why Run #6 passed while still logging the fatal message.
4. `tools/prepare-assets.sh` at the same pinned SHA contains zero `git` or `origin` calls.

### Fix Applied (Zero Stderr Suppression)
- Added `ensure_origin_remote()` in `scripts/setup-ps5-deps.sh` and invoked it in both branches of `fetch_pinned()` (new and reused checkouts) and for `PS5_Mesa`, registering the exact pinned upstream URL as remote `origin` and fetching from `origin`.
- Added an explicit CI assertion in `.github/workflows/orbit-ps5-crossbuild.yml` that fails Target B validation if `logs/target-b-orbit-build.log` contains `fatal: 'origin' does not appear to be a git repository` or `fatal: Could not read from remote repository.`.

---

## 3. Automated Artifact Verification & Checksums

Added `scripts/verify-orbit-artifact.sh` (+ self-test `scripts/test-verify-orbit-artifact.sh`), wired into both CI jobs:
- `titleId == "PPSA94700"`
- `contentId == "UP9000-PPSA94700_00-ORBITCOMPANION01"` (length `36`)
- `localizedParameters["en-US"]["titleName"] == "ORBIT"`
- `param.json` valid JSON, no `amm` block, `flexibleMemorySize == 268435456`, `downloadDataSize == 16384`
- `eboot.bin` and `sce_module/libc.prx` exist, non-empty, mode `0755`
- All required `sce_sys/`, `assets/fonts/`, `assets/audio/sfx/glass/`, and `payloads/` files exist and are non-empty (plus pinned SHA-256 verification for `ps5-exporter.elf`)
- `launch-PPSA94700.elf` exists outside `title/PPSA94700/` and is non-empty
- Rejects unexpected nesting (`PPSA94700/PPSA94700/`, `title/`, etc.) and temporary/build/model files (`*.o`, `*.a`, `*.so`, `*.part`, `*.tmp`, `*.log`, `*.gguf`, `llvm-pie.elf`, `eboot.elf`, `eboot-ppr.bin`, etc.)
- Generates and verifies (`sha256sum -c --strict`) `SHA256SUMS.txt` and `artifact-manifest.json`
- Validates ZIP archive CRC integrity, entry layout, and POSIX `0755` mode bits via `--verify-zip`

### Checksums Status
- **Static build checksums for Target B (`eboot.bin`, `libc.prx`, `pic0.dds`, `pic1.dds`, `ps5lm-ftpsrv.elf`, `launch-PPSA94700.elf`)** cannot be computed locally in this container because the PS5 cross-compiler is absent and Run #6's artifact ZIP is not present in the workspace.
- The next GitHub Actions run on `main` automatically generates and uploads `SHA256SUMS.txt` and `artifact-manifest.json` inside both `orbit-ps5-PPSA94700-static` and `orbit-ps5-crossbuild-logs`.
- Previously verified pinned binary checksum preserved: `ps5-exporter.elf` (`v0.2.0`): `0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8`.

---

## 4. Deployment Guide & No-Model Hardware Test Procedure

- **`ps5/DEPLOYMENT_README.md`** — step-by-step instructions covering ZIP contents, extraction before upload, exact `/data/homebrew/PPSA94700/` target path, `PS5Upload` / FTP notes (explicitly marking unverified client behaviors), `launch-PPSA94700.elf`, ShadowMountPlus identification, and checksum verification.
- **`ps5/FIRST_LAUNCH_CHECKLIST.md`** — mandatory **no-model** FW 14.42 checklist (all 9 checks, safe exit path, log locations in `/data/ORBIT/` and `/download0/ORBIT/`, hard stop before copying any Qwen `.gguf`).
- Verified in source code that `ps5lm::Settings::auto_load` defaults to `false` (`source/ps5lm/PS5LM-main/ps5/app/settings.hpp:15`) and `main.cpp:1302-1307` enters `ServerState::no_model` without launching `llama_server` when no model is configured.

---

## 5. Remaining Hardware-Only Uncertainties (FW 14.42)

- Whether `PS5Upload` preserves Unix `0755` executable mode bits on `eboot.bin` and `sce_module/libc.prx` when transferring to `/data/homebrew/PPSA94700/`.
- Whether ShadowMountPlus on FW 14.42 detects, registers, and displays `ORBIT` (`PPSA94700`) artwork cleanly.
- Whether `eboot.bin` boots without crashing or panicking on FW 14.42, and whether `/data` opens via the installed HEN or falls back to `/download0/ORBIT`.
- Whether `ps5-opengl` / `ps5-homebrew-ui` renders all 7 pages at 1920×1080 and DualSense navigation/OSK work reliably on FW 14.42.
- Actual direct and flexible memory pool sizes reported in `app.log` on FW 14.42.
- Clean title exit (`PS button → Close` or `/data/ORBIT/quit` → `LoadExec("exit")`) behavior on FW 14.42.
