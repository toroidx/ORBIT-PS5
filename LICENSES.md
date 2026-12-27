# Licenses & Third-Party Attribution

This report reflects **actual license files and headers inspected inside the extracted source archives**. It is engineering documentation, **not** legal advice.

---

## 1. Inspected Components

| Component | Source Location | License Found | Evidence |
| :--- | :--- | :--- | :--- |
| **PS5LM (`v0.13.0`)** | `source/ps5lm/PS5LM-main/` | **GPL-3.0-or-later** | `VERIFIED IN SOURCE`: `source/ps5lm/PS5LM-main/LICENSE` (GNU GPL v3, 676 lines) + `README.md:236` + SPDX headers in `ps5/app/*.hpp/.cpp` (`SPDX-License-Identifier: GPL-3.0-or-later`). |
| **Existing ORBIT Native Foundation** | `source/orbit-existing/orbit-ps5/` (and root `orbit-ps5/`) | **No `LICENSE` file or SPDX header present** | `VERIFIED IN SOURCE`: grep for `SPDX`/`Apache`/`MIT`/`GPL` returned zero matches. |
| **Existing ORBIT Web Reference** | `source/orbit-existing/src/`, `server.ts` (and root `src/`, `server.ts`) | **No `LICENSE` file or SPDX header present** | `VERIFIED IN SOURCE`: grep returned zero matches in extracted `src/` / `server.ts`. |
| **Manrope Font** | `source/ps5lm/PS5LM-main/ps5/app/assets/fonts/` | **SIL Open Font License 1.1** | `VERIFIED IN SOURCE`: `manrope-LICENSE.txt` (`Copyright 2018 The Manrope Project Authors`). |
| **PS5CEMU-HAR driver patches** | `source/ps5lm/PS5LM-main/patches/mesa/0007–0009` | **GPL-3.0** | `DOCUMENTED BY UPSTREAM`: `patches/mesa/README.md:4`. |
| **PocketVibe interface sounds** | Referenced in PS5LM `README.md:232` | *Not separately verified* | Inspect audio asset license before bundling in ORBIT. |

---

## 2. External Submodules & Dependencies (Not Bundled in `PS5LM.zip`)

Because `PS5LM.zip` does not include populated submodules or `.deps/src/`, their exact `LICENSE` files **must be verified upon cloning**:

| Dependency | Upstream URL / Reference | Reported License | Evidence |
| :--- | :--- | :--- | :--- |
| **`llama.cpp` / `ggml`** | `github.com/ggml-org/llama.cpp` (pinned `d2bceda3d`) | **MIT** | `DOCUMENTED BY UPSTREAM` (`source/ps5lm/PS5LM-main/README.md:236`). Verify `LICENSE` on clone. |
| **`PS5_Vulkan` / `PS5_Mesa` (RADV)** | `github.com/mihawk-99/PS5_Vulkan`, `PS5_Mesa` (`1ba9874`) | **GPL-3.0** (`PS5_Vulkan`, per `docs/RESEARCH.md:32`) / Mesa MIT/various | `DOCUMENTED BY UPSTREAM`. Verify exact repo `LICENSE` files on clone. |
| **`PS5_PayloadSDK`** | `github.com/mihawk-99/PS5_PayloadSDK` (`b83202be...`) | Mixed open-source (verify `LICENSE` in SDK checkout) | `UNVERIFIED` locally (not in archive). |
| **`ps5-homebrew-ui` & `ps5-opengl`** | `github.com/Phononenom/ps5-homebrew-ui` (mirror) + `ps5-opengl-sdk-1.0.0` | Verify `LICENSE` upon cloning mirror | `UNVERIFIED` locally (not in archive). |
| **`ftpsrv`** | `github.com/drakmor/ftpsrv` (`1.16-ng-stable`) | Verify `LICENSE` upon cloning | `UNVERIFIED` locally (not in archive). |
| **`ps5-exporter`** | `github.com/Marice/ps5-exporter` | Verify `LICENSE` if bundled | `DOCUMENTED BY UPSTREAM` (`README.md:230`). |
| **`SQLite3`** (optional) | sqlite.org | Public Domain | Standard upstream terms (verify if vendored). |
| **Root web `package.json` deps** (`react`, `vite`, `express`, `lucide-react`, `@google/genai`, `tailwindcss`) | npm | MIT / Apache-2.0 / ISC (typical; verify via `node_modules` before shipping `orbit-client`) | `orbit-client` only — **not** linked into PS5 native binary. |
| **Qwen 3.5 Model Weights** | Hugging Face (`Qwen/*`, `unsloth/*`) | **Apache-2.0** (verify each model card before use) | `EXTERNALLY REPORTED`. **Never commit weights to this repository.** |

---

## 3. Integration & Redistribution Obligations

1. **GPL-3.0-or-later Copyleft Effect on the Unified PS5 Binary:**
   - Because PS5LM (`v0.13.0`), `PS5_Vulkan`, and `patches/mesa/0007–0009` are licensed under **GPL-3.0(-or-later)**, linking or combining them into the unified native **ORBIT** PS5 executable makes that combined binary a **GPL-3.0-or-later covered work**.
   - If ORBIT binaries (`eboot.bin` / title folders / ELFs) are distributed publicly, you **must**:
     - Release the complete corresponding source code (including build scripts, patches, and `orbit-core`/`orbit-inference`/`orbit-server`/`orbit-ps5` modifications) under **GPL-3.0-or-later**.
     - Preserve original copyright notices, `LICENSE`, and mark modified files clearly as changed (GPL v3 §5(a)).
     - Retain permissive upstream notices (`MIT` for `llama.cpp`, `SIL OFL 1.1` for Manrope, etc.).
2. **Keeping Decoupled Modules Clean:**
   - Add an explicit root `LICENSE` file (recommended: **GPL-3.0-or-later** for the repository/unified PS5 app) and SPDX headers on ORBIT files so licensing is unambiguous.
   - `orbit-client` (if kept strictly separate and communicating solely over HTTP/JSON with the PS5) can retain its own compatible permissive license (e.g., MIT or Apache-2.0), since HTTP IPC does not create a combined binary.
3. **What Must NEVER Be Committed:**
   - Proprietary Sony SDK headers, firmware dumps, encryption keys, or `libc.prx` blobs sourced from retail consoles.
   - Copyrighted game assets or model weight files (`.gguf` / `mmproj`).
   - Hardcoded API keys or private pairing tokens.

*Attribution note: "PlayStation" and "PS5" are trademarks of Sony Interactive Entertainment. ORBIT is an independent project not affiliated with Sony Interactive Entertainment. PS5LM is created by Mert Çobanov (`cobanov`) and contributors (`abhi245y`, `mihawk-99`, `BlackBearReloaded`, `ps5-payload-dev`, `Marice`, `drakmor`).*
