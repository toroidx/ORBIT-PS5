# ORBIT — PS5 Application Identity & Metadata Specification

> **Phase:** 2.1A — Provisional ORBIT Identity  
> **Warning:** Establishing an application identity in `param.json` and source **does NOT** prove the title is installable, launchable, or stable on **PS5 Firmware 14.42**.

---

## 1. Format Constraints Checked (Against `PS5LM` `param.json` & SDK Rules)

| Field | PS5 Format Constraint | PS5LM Original | **ORBIT Provisional** | Status |
| :--- | :--- | :--- | :--- | :---: |
| **`titleId`** | `PPSA` + 5 digits (9 chars) | `PPSA99575` | **`PPSA94700`** | Provisional — verify no collision on user's PS5 |
| **`conceptId`** | 5-digit numeric string | `99575` | **`94700`** | Provisional |
| **`contentId`** | 36 chars: `UP9000-<titleId>_00-<16 alnum>` | `UP9000-PPSA99575_00-PS5LMVULKAN00001` | **`UP9000-PPSA94700_00-ORBITCOMPANION01`** (36 chars) | Provisional |
| **`titleName`** | Display name in `localizedParameters.en-US` | `PS5LM` | **`ORBIT`** | Set |
| **`contentVersion`** | `XX.YYY.ZZZ` | `01.013.000` | **`01.002.001`** | Aligned with `ORBIT_VERSION "0.2.1"` & `release-app.sh` |
| **`downloadDataSize`** | MiB for `/download0` app storage | `16384` (16 GiB) | **`16384`** (16 GiB) | Preserved |
| **`kernel.flexibleMemorySize`** | Bytes (no `amm` block!) | `268435456` (256 MiB) | **`268435456`** (256 MiB) | Preserved (re-measure on FW 14.42) |
| **`requiredSystemSoftwareVersion`** | Hex string | `0x0000000000000000` | **`0x0000000000000000`** | Preserved |
| **Executable outputs** | Signed `fSELF` | `eboot.bin` (`0x1D3D154F`), `eboot-ppr.bin` (`0xEEF51454`) | `build/app-ps5/title/PPSA94700/eboot.bin`, `eboot-ppr.bin`, `launch-PPSA94700.elf` | Driven dynamically by `build-app.sh:322` |
| **Runtime data roots** | Writable storage | `/data/PS5LM`, `/download0/PS5LM` | **`/data/ORBIT`**, **`/download0/ORBIT`** | Set |
| **Log prefix** | `app.log` line tag | `ps5lm-app:` | **`orbit-app:`** | Set |
| **Version macro** | `version.hpp` | `PS5LM_VERSION "0.13.0"` | **`ORBIT_VERSION "0.2.1"`** *(temporary `PS5LM_VERSION` alias)* | Set |
| **Env var prefixes** | `env.txt` allowlist | `PS5LM_` | **`ORBIT_`** *(+ `PS5LM_` kept temporarily)* | Set |

---

## 2. Files Updated for Identity (Phase 2.1A)

- `source/ps5lm/PS5LM-main/ps5/app/sce_sys/param.json`
- `source/ps5lm/PS5LM-main/ps5/app/version.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/storage.hpp` & `storage.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/log.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/compat_app.c`
- `source/ps5lm/PS5LM-main/ps5/app/settings.hpp`
- `source/ps5lm/PS5LM-main/ps5/app/launch_app.c`
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp`
- `source/ps5lm/PS5LM-main/ps5/app/dashboard.cpp` (user-facing strings only)

---

## 3. Milestone Separation (Firmware 14.42)

Do **not** conflate these milestones — only item 1 is complete today:

1. **Source-level compatibility / identity prepared:** **YES** (Phase 2.1A)
2. **Cross-compilation (`prospero-clang18` + `RADV`):** **NOT RUN** (requires LLVM 19 Debian trixie host)
3. **ELF generation & `fSELF` signing (`eboot.bin` / `eboot-ppr.bin`):** **NOT RUN**
4. **Installation / registration (`ShadowMountPlus` on FW 14.42):** **UNVERIFIED**
5. **Launch from Home on FW 14.42 (no panic, `/data` vs `/download0`, memory sizes):** **UNVERIFIED**
6. **Local Qwen model inference on FW 14.42:** **UNVERIFIED**

---

## 4. Values Requiring Confirmation Before Release

- Confirm **`PPSA94700`** does not collide with any title installed on your PS5 or in `ShadowMountPlus`.
- Confirm whether `OnionHEN` (or your FW 14.42 HEN) requires `PPSA94700` added to `/data/OnionHEN/config.ini` under `app_jailbreak.exact_title_ids`.
- Replace inherited `sce_sys/icon0.png` and `source/background.png` artwork with ORBIT dark/cyan assets in Phase 4 (kept intact for now so `build-app.sh` asset packaging continues working).
- Complete internal symbol/namespace renaming (`namespace ps5lm` → `orbit::ps5`, `ps5lm-ftpsrv.elf`, `ps5lm_ckpt_`) in Phase 2.1B+ once cross-compilation can verify every change.
