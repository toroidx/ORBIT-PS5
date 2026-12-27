# ORBIT PS5 (`PPSA94700`) — Deployment Guide

> **Hardware Status:** **Phase 2.2A launch & 7-page native UI verified on PS5 Firmware 14.42.** Model loading/inference on FW 14.42 and retail-game coexistence are **NOT YET VERIFIED**. Test no-model launch first after updating binaries.

## 1. What the CI Artifact ZIP Contains

The GitHub Actions artifact **`orbit-ps5-PPSA94700-static`** contains:

```text
title/
  PPSA94700/                       <-- THE ShadowMountPlus title folder (deploy this!)
    eboot.bin                      (0755, fSELF-signed native ORBIT binary)
    sce_sys/
      param.json                   (titleId: PPSA94700, contentId: UP9000-PPSA94700_00-ORBITCOMPANION01, titleName: ORBIT, ORBIT v0.2.2, contentVersion: 01.002.002)
      icon0.png                    (Home screen icon)
      pic0.dds                     (3840x2160 BC7 DX10 background)
      pic1.dds                     (3840x2160 BC7 DX10 background)
    sce_module/
      libc.prx                     (0755, clean-room libc runtime)
    assets/
      fonts/                       (manrope-200/500/600, dejavu-sans-mono + licenses)
      audio/sfx/glass/             (12 UI WAV cues + NOTICE.txt)
    payloads/
      ps5-exporter.elf             (sensor helper payload, v0.2.0, pinned SHA-256)
      ps5-exporter-NOTICE.txt
      ps5lm-ftpsrv.elf             (loopback 127.0.0.1:2123 FTP helper payload)
      ps5lm-ftpsrv-LICENSE.txt
      ps5lm-ftpsrv-NOTICE.txt
launch-PPSA94700.elf               <-- Optional elfldr launch helper (DO NOT put inside PPSA94700/)
SHA256SUMS.txt                     <-- SHA-256 checksums for all deployable files
artifact-manifest.json             <-- File sizes, modes, checksums, and identity metadata
DEPLOYMENT_README.md               <-- This guide
FIRST_LAUNCH_CHECKLIST.md          <-- No-model FW 14.42 first-launch checklist
```

## 2. Extract Before Upload

**Extract the ZIP on your computer BEFORE transferring to the PS5.**

Do **not** drop the outer CI ZIP directly into `/data/homebrew/`. Do **not** upload the outer `title/` directory or `launch-PPSA94700.elf` into `/data/homebrew/PPSA94700/`.

## 3. Exact ShadowMountPlus Deployment Folder & Target Path

- **Local folder to upload:** `title/PPSA94700/` (so its contents sit directly inside `PPSA94700/`)
- **Target path on PS5 internal storage:** `/data/homebrew/PPSA94700/`

After transfer, the PS5 filesystem must look like:

```text
/data/homebrew/PPSA94700/eboot.bin
/data/homebrew/PPSA94700/sce_sys/param.json
/data/homebrew/PPSA94700/sce_sys/icon0.png
/data/homebrew/PPSA94700/sce_sys/pic0.dds
/data/homebrew/PPSA94700/sce_sys/pic1.dds
/data/homebrew/PPSA94700/sce_module/libc.prx
/data/homebrew/PPSA94700/assets/fonts/...
/data/homebrew/PPSA94700/assets/audio/sfx/glass/...
/data/homebrew/PPSA94700/payloads/...
```

## 4. Transferring with PS5Upload (or FTP)

1. Extract `orbit-ps5-PPSA94700-static.zip` on your PC.
2. Locate the extracted `title/PPSA94700/` directory.
3. Transfer the **`PPSA94700`** folder into `/data/homebrew/` on your PS5 using **PS5Upload** or an FTP client connected to `ftpsrv` (typically port `2121`).
   - *Unverified step:* Exact **PS5Upload** UI buttons/behavior (including whether it preserves Unix `0755` executable mode bits on `eboot.bin` and `sce_module/libc.prx`) have **not** been tested on your FW 14.42 setup.
   - If your transfer client allows setting permissions, confirm `eboot.bin` and `sce_module/libc.prx` are executable (`0755`).
   - Note: `scripts/ps5lm-app.sh deploy` in the upstream foundation uploads files individually via `curl` FTP to `/data/homebrew/<TITLE_ID>/`.

## 5. What To Do With `launch-PPSA94700.elf`

- `launch-PPSA94700.elf` is an **optional** helper payload for `elfldr` (TCP port `9021`) that asks `SceSystemService` to launch title `PPSA94700` remotely from a PC (without pressing the controller).
- **Keep it on your PC** — do **not** copy it inside `/data/homebrew/PPSA94700/`.
- For your first console test, launch ORBIT from the PS5 Home screen tile registered by ShadowMountPlus.

## 6. Identifying ORBIT in ShadowMountPlus

Look for:
- **Title Name:** `ORBIT`
- **Title ID:** `PPSA94700` (distinct from stock PS5LM `PPSA99575`)
- **Content ID:** `UP9000-PPSA94700_00-ORBITCOMPANION01`

*(Unverified on FW 14.42: If ShadowMountPlus already registered an earlier build and you replace the icon/backgrounds later, upstream `docs/CONSOLE.md` notes a re-registration or ShadowMountPlus reload may be required.)*

## 7. Verifying Installed Files Are Complete

Before launching:
1. On your PC (from the extracted artifact root containing `SHA256SUMS.txt`):
   - Linux/macOS: `sha256sum -c --strict SHA256SUMS.txt`
   - Windows PowerShell: compare `Get-FileHash -Algorithm SHA256 <file>` against `SHA256SUMS.txt`.
2. On the PS5 (`/data/homebrew/PPSA94700/`):
   - Confirm `eboot.bin`, `sce_sys/param.json`, `sce_sys/icon0.png`, `sce_sys/pic0.dds`, `sce_sys/pic1.dds`, `sce_module/libc.prx`, `assets/fonts/`, `assets/audio/sfx/glass/`, and `payloads/` are all present with non-zero sizes matching `artifact-manifest.json`.
   - Confirm there is **no** double-nesting (`/data/homebrew/PPSA94700/PPSA94700/` or `/data/homebrew/PPSA94700/title/`).
