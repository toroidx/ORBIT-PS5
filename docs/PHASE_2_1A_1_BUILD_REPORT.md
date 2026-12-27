# ORBIT — Phase 2.1A.1 Cross-Build Verification & Pipeline Report

> **Date:** 2026-12-27  
> **Repository:** `toroidx/ORBIT-PS5` (`main`; AI Studio workspace has no `.git` directory and creates no branches)  
> **Scope:** Audit, harden, and verify the reproducible PS5 cross-build pipeline **without** integrating ORBIT's C++ core into `main.cpp`, downloading GGUF model weights, modifying original ZIP backups, or claiming unexecuted builds / FW 14.42 compatibility.

---

## 1. Summary of Verified Evidence vs. Unexecuted Steps

| Area | Status | Evidence |
| :--- | :---: | :--- |
| **Docker base image digest** | **VERIFIED** | `debian:trixie-20261020-slim@sha256:62bd423aeee912639ca8ee681c2b762cb3e25137e0a92b20be455898a9f034ad` — HTTP/2 200 on Docker Hub with matching `docker-content-digest`. |
| **Debian trixie apt packages (40/40)** | **VERIFIED** | All 40 packages in `scripts/Dockerfile.ps5-build` and `.github/workflows/orbit-ps5-crossbuild.yml` returned HTTP 200 on `packages.debian.org/trixie/<pkg>`. |
| **`PS5_Mesa` patch commit SHA** | **VERIFIED** | Cloned `1ba9874f478657ccf6da72ce55f0260164cc0bd0`, applied `patches/mesa/0007..0010` with upstream `PS5LM CI <ci@ps5lm.invalid>` committer identity + `--committer-date-is-author-date` → exact SHA **`97859a72269931a8e03df0de999c6960dc21eed0`** (`4/4` reverse-check clean). |
| **Pinned archive SHA-256 hashes (3/3)** | **VERIFIED** | Downloaded to `/tmp/sha-check/`, hashed, and deleted immediately: `zlib-1.3.2.tar.gz` (`1,502,830` B), `ps5-exporter.elf` (`155,352` B), and `ps5-opengl-sdk-1.0.0.tar.gz` (`40,776,869` B) all matched **exact SHA-256**. |
| **Hidden asset dependency discovery** | **VERIFIED** | Identified `richgel999/bc7enc_rdo` (`b9438627eef73a1157e84201b6fa6eb2ffd6d9f0`), invoked by `PS5_Vulkan/tools/setup-asset-dependencies.sh` to generate `pic0.dds`/`pic1.dds` (absent from `ps5/app/sce_sys/`). |
| **Script syntax & preflight checks** | **VERIFIED** | `bash -n` passed on `scripts/setup-ps5-deps.sh` and `scripts/build-orbit-ps5.sh`; `build-orbit-ps5.sh --check-only` exited `2` listing the exact missing host tools. |
| **GitHub Actions workflow** | **RUN #2 (`1131a04`): TARGET A PASSED, TARGET B EXIT 126 → FIXED** | Run `52107006297` fixed. In Run #2 (`1131a04`, 16m 20s): desktop tests **PASSED** (22s), shared SDK/libc/RADV **PASSED** (6m 48s), **Target A (`PPSA99575`) PASSED (8m 18s)**, Target B dep link **PASSED** (3s), logs uploaded (**1 artifact**). Target B failed in 1s (`apply-patches.sh: Permission denied`, exit `126`). Fixed (see §8). |
| **Docker image build** | **NOT RUN LOCALLY** | AI Studio container is Debian 12 (`bookworm`), `uid=1000(appuser)`, no `sudo`, no `docker`. GitHub Actions used the pinned Debian trixie container successfully. |
| **Target A (stock PS5LM `PPSA99575`)** | **PASSED (Run #2, 8m 18s)** | Unmodified `PS5LM.zip` compiled, linked, signed, and passed `inspect.sh` + `ps5-native-tool self --inspect` on GitHub Actions (`1131a04`). |
| **Target B (ORBIT foundation `PPSA94700`)** | **FAILED (exit `126`) → FIXED** | Failed in 1s at `build-app.sh:72` (`apply-patches.sh: Permission denied`). Root cause: 31 executable files from `PS5LM.zip` (incl. `apply-patches.sh`, `ps5cc`, `ps5cxx`) were committed as `0644`. Fixed locally and guarded defensively in `scripts/build-orbit-ps5.sh`. |
| **PS5 Firmware 14.42 compatibility** | **UNVERIFIED** | Zero console tests executed. |

---

## 2. Exact Verified Archive SHA-256 Measurements

| Artifact | Bytes | SHA-256 | Match |
| :--- | ---: | :--- | :---: |
| `zlib-1.3.2.tar.gz` | `1,502,830` | `bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16` | **YES** |
| `ps5-exporter.elf` (`v0.2.0`) | `155,352` | `0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8` | **YES** |
| `ps5-opengl-sdk-1.0.0.tar.gz` | `40,776,869` | `a3ce70a1d3278a2367c3135f034d4925dc85cc4bda30916f44aa474d37241053` | **YES** |

---

## 3. Bugs Caught & Fixed During Phase 2.1A.1 Audit

1. **Wrong `PS5_Mesa` `git am` identity (would have caused hard SHA failure):** Phase 2.1A used `"ORBIT Build"` for author/committer. Upstream `test-native-build.sh:206-207` preserves patch mailbox `Author`/`AuthorDate` and sets **Committer** to `PS5LM CI <ci@ps5lm.invalid>` with `--committer-date-is-author-date`. Fixed in `scripts/setup-ps5-deps.sh` and empirically confirmed exact SHA `97859a72269931a8e03df0de999c6960dc21eed0`.
2. **Missing `ps5-native-tool` copy:** `build-app.sh:22, 32` expects `$vk/build/host/ps5-native-tool`, while `make -C "$vk" libc` writes `$vk/build/runtime-shim/ps5-native-tool`. Fixed in `scripts/setup-ps5-deps.sh:243-244`.
3. **Missing `NINJA` `-j "$BUILD_JOBS"` wrapper:** Added wrapper passed to `build-radv.sh release` so RADV respects `BUILD_JOBS=2`.
4. **Missing `ps5-exporter-0.2.0.elf` & `bc7enc_rdo` pre-fetch:** Added SHA-verified `ps5-exporter-0.2.0.elf` fetch and pinned `richgel999/bc7enc_rdo` (`b9438627eef73a1157e84201b6fa6eb2ffd6d9f0`) to `scripts/setup-ps5-deps.sh`. Also added `verify_clean_repo` and SHA-256 verification even for cached archives.
5. **Incomplete `build-orbit-ps5.sh` checks & artifact path bug:** Added full tool list (`ld.lld`, `llvm-config`, `patch`, `rsync`, `wget`, `unzip`, `ffmpeg`, `xxd`, etc.), dependency/Mesa/SDK/RADV checks, env exports, and fixed JSON manifest collection so `eboot-ppr.bin` and `launch-<TITLE_ID>.elf` are read from `build/app-ps5/` (where `build-app.sh:325, 330` writes them) instead of `title/<TITLE_ID>/`.
6. **Target B stale patch stamp prevention:** Updated `.github/workflows/orbit-ps5-crossbuild.yml` to delete copied `.git/ps5lm-patches` stamp files alongside `git reset --hard && git clean -fd` when reusing `llama.cpp` and `ftpsrv` for Target B.
7. **Workflow `logs/` wipe before `tee` (Run `52107006297`):** Step 3 created `logs/` before Step 4 (`actions/checkout@v4`), which wiped `$GITHUB_WORKSPACE`. Fixed by moving `logs/` creation after checkout, adding `mkdir -p logs` + `PIPESTATUS` diagnostics to every logged step, and adding `ERR` traps to `scripts/setup-ps5-deps.sh` & `scripts/build-orbit-ps5.sh`.
8. **Missing `+x` mode bits in checked-in `source/ps5lm/PS5LM-main/` (Run #2 `1131a04`):** `apply-patches.sh` (plus `ps5/app/ps5cc`, `ps5/app/ps5cxx`, and 28 other executable scripts from `PS5LM.zip`) had mode `0644` instead of `0755`. Restored `+x` on all 31 files and added defensive `chmod +x` for `scripts/*.sh`, `ps5/app/ps5cc`, and `ps5/app/ps5cxx` inside `scripts/build-orbit-ps5.sh`.

---

## 4. `param.json` & Metadata Validation (`source/ps5lm/PS5LM-main/ps5/app/sce_sys/param.json`)

| Field | Value | Audit Result |
| :--- | :--- | :--- |
| `titleId` | `PPSA94700` | Valid 9-char `PPSA` format; distinct from stock PS5LM `PPSA99575` (**provisional**, not Sony-assigned). |
| `conceptId` | `"94700"` | Matches numeric suffix of `titleId`. |
| `contentId` | `UP9000-PPSA94700_00-ORBITCOMPANION01` | Exactly `36` chars; embeds `PPSA94700`. |
| `contentVersion` | `"00.021.000"` | Valid `XX.YYY.ZZZ` format. |
| `titleName` (`en-US`) | `"ORBIT"` | Matches ORBIT identity. |
| `downloadDataSize` | `16384` | Preserved from upstream PS5LM template. |
| `kernel.flexibleMemorySize` | `268435456` | `256 MiB`, preserved from upstream PS5LM template. |
| `amm` block | Absent | Matches upstream PS5LM requirement (avoids console rejection). |
| `requiredSystemSoftwareVersion` / `sdkVersion` | `"0x0000000000000000"` | Preserved from upstream; **console installation/launch on FW 14.42 remains unverified**. |
| `fSELF` signing magics (`build-app.sh:329-330`) | `0x1D3D154F` (`eboot.bin`), `0xEEF51454` (`eboot-ppr.bin`) | Preserved from upstream. |

---

## 5. Exact Missing Tools on AI Studio Host

Output of `bash scripts/build-orbit-ps5.sh --check-only` (exit `2`):
`clang`, `clang++`, `ld.lld`, `llvm-ar`, `llvm-objcopy`, `cmake`, `ninja`, `meson`, `rsync`, `glslangValidator`, `glslc`, `pkg-config`, `xxd`, `patch`, `llvm-config`. (Also absent: `docker`, `sudo`, and `libsqlite3-dev` for optional `SQLITE=1` host tests.)

---

## 6. Gate Recommendation for Phase 2.1B

**NO-GO (Conditional Hold) for ORBIT Core Integration into `main.cpp` until Target B (`PPSA94700`) passes.**

- **Target A** (stock PS5LM `PPSA99575`): **PASSED** in Run #2 (`1131a04`, 8m 18s).
- **Target B** (ORBIT foundation `PPSA94700`): **Awaiting rerun** after fixing `exit 126` (`Permission denied` on `apply-patches.sh`, plus `ps5cc`/`ps5cxx`).

Only after Target B compiles, links, signs, validates `param.json`, and uploads `orbit-ps5-PPSA94700-static` should Phase 2.1B begin integrating `orbit-ps5` C++17 core into the PS5 entry point.

---

## 7. GitHub Actions Run `52107006297` Root-Cause Diagnosis

- **Run:** `52107006297` on `main`, commit `88139747239a95f2e8857400644499cd39281df6`.
- **Evidence checked:** Public GitHub REST API (`runs`, `jobs`, `artifacts`, `check-runs/161121004622/annotations`) plus exact local GNU `tee` reproduction. Note: raw `/actions/jobs/161121004622/logs` returned HTTP `403` (requires repo admin permissions), so diagnosis used API metadata, annotations, and local reproduction.
- **Exact root cause:**
  1. Step 3 created `logs/` inside `$GITHUB_WORKSPACE`.
  2. Step 4 (`actions/checkout@v4`) cleaned `$GITHUB_WORKSPACE`, deleting `logs/`.
  3. Step 6 piped `setup-ps5-deps.sh` to `tee logs/setup-shared-deps.log` under `set -o pipefail`; `tee` exited `1` (`No such file or directory`) after `setup-ps5-deps.sh` finished.
- **Fix applied:** Moved `logs/` creation after `actions/checkout`, added `mkdir -p logs` + `PIPESTATUS` diagnostics on every logged step, and added `ERR` traps in `scripts/setup-ps5-deps.sh` and `scripts/build-orbit-ps5.sh`.

---

## 8. GitHub Actions Run #2 (`1131a04`) Results & Fix

- **Desktop tests:** **PASSED** (`22s`)
- **Shared SDK / libc / patched RADV (`97859a72...`):** **PASSED** (`6m 48s`)
- **Target A — Stock PS5LM (`PPSA99575`):** **PASSED** (`8m 18s`)
- **Target B — Fetch & link `third_party`:** **PASSED** (`3s`)
- **Target B — ORBIT foundation (`PPSA94700`):** **FAILED** (`1s`, `exit 126`):
  `source/ps5lm/PS5LM-main/scripts/build-app.sh: line 72: .../scripts/apply-patches.sh: Permission denied`
  `[diag] step='target-b-orbit-build' cmd_exit=126 tee_exit=0`
- **Upload logs artifact:** **PASSED** (`1` artifact uploaded).
- **Root cause:** `source/ps5lm/PS5LM-main/` had 31 files marked `0755` inside `PS5LM.zip` checked in as `0644` (including `scripts/apply-patches.sh`, `ps5/app/ps5cc`, and `ps5/app/ps5cxx`, which `toolchain.cmake` invokes directly).
- **Fix applied:** Restored `+x` on all 31 files locally (matching `PS5LM.zip`, excluding `pprpack.c`), added a defensive `chmod +x` loop for `scripts/*.sh`, `ps5/app/ps5cc`, and `ps5/app/ps5cxx` inside `scripts/build-orbit-ps5.sh` (so even Git/ZIP syncs that strip mode bits succeed), and extended `scripts/test-crossbuild-logging.sh` with check #8.
- **Status:** Ready to rerun on GitHub Actions to verify **Target B (`PPSA94700`)**.
