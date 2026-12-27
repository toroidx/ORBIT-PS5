# ORBIT — Build Environment Audit & Reproducible Setup

> **Phase:** 2.1A — Environment Audit & Prepared Build Infrastructure  
> **Critical Distinction:** The build scripts and Dockerfile below are **prepared and syntax-checked**, **NOT** executed to completion inside AI Studio because required cross-build packages and root privileges are absent here.

---

## 1. AI Studio Container Audit (Measured Directly)

| Item | Result |
| :--- | :--- |
| **OS / Kernel** | Debian GNU/Linux 12 (`bookworm`), `x86_64`, `4.19.0-gvisor` |
| **User / Privileges** | `uid=1000(appuser)` — **no `sudo`** (cannot `apt-get install`) |
| **CPU / RAM / Swap** | `2` cores · `4.0 GiB` total (`3.2 GiB` available) · `0B` swap |
| **Disk Free** | `283 GB` free |
| **Git Checkout Status** | Root `.git`: **NO** · `source/ps5lm/PS5LM-main/.git`: **NO** (archive extraction — `git submodule update` cannot run inside it) |
| **Network Access** | **OK** — GitHub returned HTTP `200` for all 6 dependency repos, `deps-ps5-opengl-1.0.0`, and `ps5-exporter` v0.2.0 |
| **Present Tools** | `gcc`/`g++` (`Debian 12.2.0`), `make` (`4.3`), `python3` (`3.11.2`), `git`, `curl`, `tar`, `unzip` |
| **Missing Tools** | `clang`, `clang++`, `ld.lld`, `llvm-ar`, `llvm-objcopy`, `cmake`, `ninja`, `meson`, `glslangValidator`, `glslc`, `spirv-as`, `docker`, `pkg-config` |
| **Missing Python Mods** | `mako`, `yaml`, `packaging`, `setuptools`, `numpy`, `fontTools`, `brotli` |
| **Missing SDK / Env** | `PS5_PAYLOAD_SDK`, `PS5_VULKAN_ROOT`, `PS5_Mesa`, `libsqlite3-dev` (`sqlite3.h`) |

> **Why Debian 12 cannot build PS5LM directly:** PS5LM's CI (`source/ps5lm/PS5LM-main/.github/workflows/native-build.yml:104`) requires **Debian trixie** with **LLVM 19** (`clang-19`, `lld-19`, `llvm-19-dev`, `libclc-19-dev`, `libllvmspirvlib-19-dev`), SPIR-V tooling, Meson, Ninja, and CMake.

---

## 2. Exact Pinned Dependency Manifest (All Verified HTTP 200)

| Dependency | Exact URL | Exact Pinned Revision / SHA-256 |
| :--- | :--- | :--- |
| **`llama.cpp`** | `https://github.com/ggml-org/llama.cpp.git` | `d2bceda3de6d61429b885f4f012bc983c6dcfd50` |
| **`ps5-homebrew-ui`** | `https://github.com/Phononenom/ps5-homebrew-ui.git` | `bf44d80384d5b8f8f4f213cf98d748887211328d` |
| **`ftpsrv`** | `https://github.com/drakmor/ftpsrv.git` | `dc45a4924789eb67905d5934eed3227b16e3dce8` |
| **`PS5_Vulkan`** | `https://github.com/mihawk-99/PS5_Vulkan.git` | `f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed` |
| **`PS5_PayloadSDK`** | `https://github.com/mihawk-99/PS5_PayloadSDK.git` | `b83202be73e930050e00de0f1b4d9ec46c0391bf` |
| **`PS5_Mesa` (base)** | `https://github.com/mihawk-99/PS5_Mesa.git` | `1ba9874f478657ccf6da72ce55f0260164cc0bd0` (+ `patches/mesa/0007..0010`) |
| **`ps5-opengl-sdk-1.0.0`** | `https://github.com/cobanov/PS5LM/releases/download/deps-ps5-opengl-1.0.0/ps5-opengl-sdk-1.0.0.tar.gz` | SHA-256 `a3ce70a1d3278a2367c3135f034d4925dc85cc4bda30916f44aa474d37241053` |
| **`zlib-1.3.2`** | `https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz` | SHA-256 `bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16` |
| **`ps5-exporter` v0.2.0** *(optional)* | `https://github.com/Marice/ps5-exporter/releases/download/v0.2.0/ps5-exporter.elf` | SHA-256 `0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8` |

> **Zero model weights** are downloaded by any setup script.

---

## 3. Reproducible Build Scripts Created (Phase 2.1A)

- **`scripts/Dockerfile.ps5-build`**: Digest-pinned `debian:trixie-20261020-slim@sha256:62bd423a...` image matching PS5LM CI packages verbatim.
- **`scripts/setup-ps5-deps.sh`**: Clones all 6 pinned Git repos directly (working around the extracted non-git ZIP layout), verifies `patches/sdk/BASE`, checks `ps5-opengl-sdk-1.0.0` and `zlib-1.3.2` SHA-256s, applies `patches/mesa/0007..0010` in exact order, and builds `libc.prx`, `ps5-native-tool`, and patched `RADV`. Supports `--fetch-only`.
- **`scripts/build-orbit-ps5.sh`**: Preflight wrapper checking all required tools and dependencies before invoking `source/ps5lm/PS5LM-main/scripts/build-app.sh` (defaults `ORBIT_PREBUILT_UI=OFF`). Supports `--check-only`.

### Running on a Docker-Capable Linux Host

```sh
docker build -f scripts/Dockerfile.ps5-build -t orbit-ps5-build .
docker run --rm -v "$PWD:/work" -w /work orbit-ps5-build bash scripts/setup-ps5-deps.sh
docker run --rm -v "$PWD:/work" -w /work orbit-ps5-build bash scripts/build-orbit-ps5.sh
```

Recommended host specs (`ESTIMATED`): x86-64 Linux, ≥25 GB free disk, ≥8–16 GiB RAM (`BUILD_JOBS=2`).
