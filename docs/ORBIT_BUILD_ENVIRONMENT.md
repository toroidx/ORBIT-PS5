# ORBIT — Build Environment Audit & Reproducible Setup

> **Phase:** 2.1A.1 — Cross-Build Verification & Build Pipeline Hardening  
> **Critical Distinction:** The Docker digest, all 40 Debian trixie packages, the exact `PS5_Mesa` patched commit SHA, and all 3 downloadable archive SHA-256 hashes are **empirically verified**. The Docker image build, Target A stock PS5LM cross-build, and Target B ORBIT cross-build have **NOT** been executed inside AI Studio because LLVM 19, cross-build tools, `docker`, and `sudo` are absent here.

---

## 1. AI Studio Container Audit (Measured Directly)

| Item | Result |
| :--- | :--- |
| **OS / Kernel** | Debian GNU/Linux 12 (`bookworm`), `x86_64`, `4.19.0-gvisor` |
| **User / Privileges** | `uid=1000(appuser)` — **no `sudo`** (cannot `apt-get install`) |
| **CPU / RAM / Swap** | `2` cores · `4.0 GiB` total (`3.2 GiB` available) · `0B` swap |
| **Disk Free** | `283 GB` free |
| **Git Checkout Status** | Root `.git`: **NO** · `source/ps5lm/PS5LM-main/.git`: **NO** (archive extraction — `git submodule update` cannot run inside it) |
| **Network Access** | **OK** — Docker Hub digest, all 40 Debian trixie packages, all pinned Git repos, and all 3 archives verified HTTP `200` |
| **Present Tools** | `gcc`/`g++` (`Debian 12.2.0`), `make` (`4.3`), `python3` (`3.11.2`), `git`, `curl`, `tar`, `unzip` |
| **Missing Tools** | `clang`, `clang++`, `ld.lld`, `llvm-ar`, `llvm-objcopy`, `llvm-config`, `cmake`, `ninja`, `meson`, `rsync`, `glslangValidator`, `glslc`, `spirv-as`, `docker`, `pkg-config`, `xxd`, `patch` |
| **Missing Python Mods** | `mako`, `yaml`, `packaging`, `setuptools`, `numpy`, `fontTools`, `brotli` |
| **Missing SDK / Env** | `PS5_PAYLOAD_SDK`, `PS5_VULKAN_ROOT`, `PS5_Mesa`, `libsqlite3-dev` (`sqlite3.h`) |

> **Why Debian 12 cannot build PS5LM directly:** PS5LM's CI (`source/ps5lm/PS5LM-main/.github/workflows/native-build.yml:104`) requires **Debian trixie** (`debian:trixie-20261020-slim@sha256:62bd423aeee912639ca8ee681c2b762cb3e25137e0a92b20be455898a9f034ad`) with **LLVM 19** (`clang-19`, `lld-19`, `llvm-19-dev`, `libclc-19-dev`, `libllvmspirvlib-19-dev`), SPIR-V tooling, Meson, Ninja, and CMake. All 40 packages returned HTTP 200 on `packages.debian.org/trixie/`.

---

## 2. Exact Pinned Dependency Manifest (Empirically Verified)

| Dependency | Exact URL | Exact Pinned Revision / SHA-256 | Verification |
| :--- | :--- | :--- | :--- |
| **`llama.cpp`** | `https://github.com/ggml-org/llama.cpp.git` | `d2bceda3de6d61429b885f4f012bc983c6dcfd50` | HTTP 200 |
| **`ps5-homebrew-ui`** | `https://github.com/Phononenom/ps5-homebrew-ui.git` | `bf44d80384d5b8f8f4f213cf98d748887211328d` | HTTP 200 |
| **`ftpsrv`** | `https://github.com/drakmor/ftpsrv.git` | `dc45a4924789eb67905d5934eed3227b16e3dce8` | HTTP 200 |
| **`PS5_Vulkan`** | `https://github.com/mihawk-99/PS5_Vulkan.git` | `f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed` | HTTP 200 |
| **`PS5_PayloadSDK`** | `https://github.com/mihawk-99/PS5_PayloadSDK.git` | `b83202be73e930050e00de0f1b4d9ec46c0391bf` | Matches `patches/sdk/BASE` |
| **`PS5_Mesa` (base → patched)** | `https://github.com/mihawk-99/PS5_Mesa.git` | `1ba9874f478657ccf6da72ce55f0260164cc0bd0` → **`97859a72269931a8e03df0de999c6960dc21eed0`** | **Empirically reproduced** (`4/4` reverse checks clean with `PS5LM CI <ci@ps5lm.invalid>`) |
| **`bc7enc_rdo`** | `https://github.com/richgel999/bc7enc_rdo.git` | `b9438627eef73a1157e84201b6fa6eb2ffd6d9f0` | HTTP 200 (required for `pic0.dds`/`pic1.dds`) |
| **`ps5-opengl-sdk-1.0.0`** | `https://github.com/cobanov/PS5LM/releases/download/deps-ps5-opengl-1.0.0/ps5-opengl-sdk-1.0.0.tar.gz` | SHA-256 `a3ce70a1d3278a2367c3135f034d4925dc85cc4bda30916f44aa474d37241053` | **Verified exact SHA-256** (`40,776,869` B) |
| **`zlib-1.3.2`** | `https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz` | SHA-256 `bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16` | **Verified exact SHA-256** (`1,502,830` B) |
| **`ps5-exporter` v0.2.0** | `https://github.com/Marice/ps5-exporter/releases/download/v0.2.0/ps5-exporter.elf` | SHA-256 `0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8` | **Verified exact SHA-256** (`155,352` B) |

> **Zero model weights** are downloaded by any setup script or CI workflow.

---

## 3. Reproducible Build Scripts & CI Workflow (Hardened in Phase 2.1A.1)

- **`scripts/Dockerfile.ps5-build`**: Digest-pinned `debian:trixie-20261020-slim@sha256:62bd423aeee912639ca8ee681c2b762cb3e25137e0a92b20be455898a9f034ad` image with all 40 verified trixie packages.
- **`scripts/setup-ps5-deps.sh`**: Clones all 7 pinned Git repos directly (incl. `bc7enc_rdo`), verifies clean trees and `patches/sdk/BASE`, SHA-256 verifies all 3 archives (even when cached), applies `patches/mesa/0007..0010` using exact upstream `PS5LM CI <ci@ps5lm.invalid>` committer identity + `--committer-date-is-author-date`, hard-checks `HEAD == 97859a72...` and reverse-checks all 4 patches, copies `ps5-native-tool` to `build/host/`, wraps `ninja -j $BUILD_JOBS`, and verifies `RADV_PS5_SUBMIT_STATS`. Supports `--fetch-only` and `--foundation-dir`.
- **`scripts/build-orbit-ps5.sh`**: Full preflight wrapper checking all required tools (incl. `ld.lld`, `llvm-config`, `patch`), dependencies, Mesa SHA, SDK revision, and RADV patch 0010 marker; runs `build-app.sh`, `inspect.sh`, and `ps5-native-tool self --inspect`; writes a JSON build manifest (`eboot.elf`, `eboot-ppr.bin`, `launch-<TITLE_ID>.elf`, `eboot.bin`, `libc.prx`, etc.). Supports `--check-only`, `--foundation-dir`, `--output-json`.
- **`.github/workflows/orbit-ps5-crossbuild.yml`**: 2-job workflow (`orbit-desktop-tests` + `ps5-crossbuild`) running in the pinned Debian trixie container, building shared SDK/libc/RADV once, then running **Target A** (stock `PS5LM.zip` `PPSA99575`) and **Target B** (ORBIT `PPSA94700`) with `param.json` validation and static artifact upload. **Not yet executed on GitHub.**

### Running on a Docker-Capable Linux Host

```sh
docker build -f scripts/Dockerfile.ps5-build -t orbit-ps5-build .
docker run --rm -v "$PWD:/work" -w /work orbit-ps5-build bash scripts/setup-ps5-deps.sh
docker run --rm -v "$PWD:/work" -w /work orbit-ps5-build bash scripts/build-orbit-ps5.sh
```

See `docs/PHASE_2_1A_1_BUILD_REPORT.md` for full empirical evidence and Phase 2.1B gate status. Recommended host specs (`ESTIMATED`): x86-64 Linux, ≥25 GB free disk, ≥8–16 GiB RAM (`BUILD_JOBS=2`).
