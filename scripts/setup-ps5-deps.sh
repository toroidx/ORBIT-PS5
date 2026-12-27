#!/usr/bin/env bash
# Fetches, verifies, and (unless --fetch-only) builds all exact pinned
# dependencies required by ORBIT's PS5 native foundation (source/ps5lm/PS5LM-main/).
#
# Important: source/ps5lm/PS5LM-main/ is an extracted ZIP archive (NOT a Git
# checkout), so `git submodule update` will NOT work inside it. Every pinned
# repository is cloned directly at its exact verified 40-char commit SHA.
#
# Safe repeatability: existing repos are verified for exact HEAD and clean
# tracked state (never overwritten or reset). Existing archives are SHA-256
# checked before reuse.
#
# Does NOT download any LLM/GGUF model weights.
#
# Usage:
#   bash scripts/setup-ps5-deps.sh [--fetch-only] [--foundation-dir PATH]
#
# Environment overrides:
#   ORBIT_PS5_DEPS_SRC   shared source dir for PS5_Vulkan, PS5_PayloadSDK, PS5_Mesa
#   BUILD_JOBS           parallel compiler/ninja job limit (default: 2)
set -Eeuo pipefail
export LC_ALL=C

on_err() {
    local rc=$?
    echo "setup-ps5-deps: ERROR command failed (exit $rc) at line ${BASH_LINENO[0]}: $BASH_COMMAND" >&2
}
trap on_err ERR

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
FOUNDATION="$REPO_ROOT/source/ps5lm/PS5LM-main"
FETCH_ONLY=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --fetch-only) FETCH_ONLY=1; shift ;;
        --foundation-dir) FOUNDATION="$2"; shift 2 ;;
        *) echo "setup-ps5-deps: unknown argument: $1" >&2; exit 2 ;;
    esac
done

FOUNDATION="$(cd -- "$FOUNDATION" && pwd)"
DEPS_SRC="${ORBIT_PS5_DEPS_SRC:-$FOUNDATION/.deps/src}"
BUILD_JOBS="${BUILD_JOBS:-2}"
[[ "$BUILD_JOBS" =~ ^[1-9][0-9]*$ ]] || { echo "setup-ps5-deps: invalid BUILD_JOBS=$BUILD_JOBS" >&2; exit 2; }
export CMAKE_BUILD_PARALLEL_LEVEL="$BUILD_JOBS"

# Exact pinned revisions and archive SHA-256 hashes (verified against PS5LM
# .github/workflows/native-build.yml, docs/CI.md, patches/sdk/BASE,
# PS5_Vulkan scripts, and scripts/build-app.sh).
LLAMA_URL="https://github.com/ggml-org/llama.cpp.git"
LLAMA_REV="d2bceda3de6d61429b885f4f012bc983c6dcfd50"

UI_URL="https://github.com/Phononenom/ps5-homebrew-ui.git"
UI_REV="bf44d80384d5b8f8f4f213cf98d748887211328d"

FTPSRV_URL="https://github.com/drakmor/ftpsrv.git"
FTPSRV_REV="dc45a4924789eb67905d5934eed3227b16e3dce8"

PS5_VULKAN_URL="https://github.com/mihawk-99/PS5_Vulkan.git"
PS5_VULKAN_REV="f410e67a0241b3e8edcdbcd2a9b285dfc4a412ed"

PS5_SDK_URL="https://github.com/mihawk-99/PS5_PayloadSDK.git"
PS5_SDK_REV="b83202be73e930050e00de0f1b4d9ec46c0391bf"

PS5_MESA_URL="https://github.com/mihawk-99/PS5_Mesa.git"
PS5_MESA_BASE="1ba9874f478657ccf6da72ce55f0260164cc0bd0"
PS5_MESA_PATCHED="97859a72269931a8e03df0de999c6960dc21eed0"

BC7ENC_URL="https://github.com/richgel999/bc7enc_rdo.git"
BC7ENC_REV="b9438627eef73a1157e84201b6fa6eb2ffd6d9f0"

OPENGL_SDK_URL="https://github.com/cobanov/PS5LM/releases/download/deps-ps5-opengl-1.0.0/ps5-opengl-sdk-1.0.0.tar.gz"
OPENGL_SDK_SHA="a3ce70a1d3278a2367c3135f034d4925dc85cc4bda30916f44aa474d37241053"

ZLIB_URL="https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz"
ZLIB_SHA="bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16"

EXPORTER_URL="https://github.com/Marice/ps5-exporter/releases/download/v0.2.0/ps5-exporter.elf"
EXPORTER_SHA="0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8"

verify_clean_repo() {
    local dir="$1" expected="$2"
    local head
    head="$(git -C "$dir" rev-parse HEAD)"
    if [[ "$head" != "$expected" ]]; then
        echo "setup-ps5-deps: ERROR $dir is at $head, expected $expected" >&2
        exit 2
    fi
    if ! git -C "$dir" diff --quiet HEAD --; then
        echo "setup-ps5-deps: ERROR tracked files modified in $dir (refusing to overwrite)" >&2
        exit 2
    fi
}

ensure_origin_remote() {
    local dir="$1" url="$2"
    if git -C "$dir" remote get-url origin >/dev/null 2>&1; then
        local current_url
        current_url="$(git -C "$dir" remote get-url origin)"
        if [[ "$current_url" != "$url" ]]; then
            git -C "$dir" remote set-url origin "$url"
        fi
    else
        git -C "$dir" remote add origin "$url"
    fi
}

fetch_pinned() {
    local url="$1" dir="$2" rev="$3"
    if [[ -d "$dir/.git" ]]; then
        verify_clean_repo "$dir" "$rev"
        ensure_origin_remote "$dir" "$url"
        echo "setup-ps5-deps: OK (existing) $dir @ $rev"
        return 0
    fi
    if [[ -e "$dir" ]] && [[ -n "$(ls -A "$dir" 2>/dev/null)" ]]; then
        echo "setup-ps5-deps: ERROR refusing non-empty non-git directory $dir" >&2
        exit 2
    fi
    mkdir -p "$dir"
    git -C "$dir" init -q
    ensure_origin_remote "$dir" "$url"
    timeout 180 git -C "$dir" fetch -q --depth 1 origin "$rev"
    git -C "$dir" checkout -q --detach FETCH_HEAD
    verify_clean_repo "$dir" "$rev"
    echo "setup-ps5-deps: OK (fetched) $dir @ $rev"
}

fetch_verified_file() {
    local url="$1" dest="$2" expected_sha="$3" label="$4"
    if [[ -f "$dest" ]]; then
        if printf '%s  %s\n' "$expected_sha" "$dest" | sha256sum --check --strict --quiet; then
            echo "setup-ps5-deps: OK (existing) $label sha256 verified"
            return 0
        fi
        echo "setup-ps5-deps: ERROR existing $dest failed SHA-256 verification (expected $expected_sha)" >&2
        exit 2
    fi
    mkdir -p "$(dirname "$dest")"
    curl -fL --retry 2 --max-time 300 -o "$dest.part" "$url"
    if ! printf '%s  %s\n' "$expected_sha" "$dest.part" | sha256sum --check --strict --quiet; then
        rm -f "$dest.part"
        echo "setup-ps5-deps: ERROR downloaded $label failed SHA-256 check (expected $expected_sha)" >&2
        exit 2
    fi
    mv "$dest.part" "$dest"
    echo "setup-ps5-deps: OK (fetched) $label sha256 verified"
}

echo "=== ORBIT-PS5 Pinned Dependency Setup ==="
echo "Foundation: $FOUNDATION"
echo "Deps src  : $DEPS_SRC"
mkdir -p "$DEPS_SRC"

# Check SDK patch base file matches pinned SDK revision.
sdk_base="$(<"$FOUNDATION/patches/sdk/BASE")"
if [[ "$sdk_base" != "$PS5_SDK_REV" ]]; then
    echo "setup-ps5-deps: ERROR patches/sdk/BASE is $sdk_base, expected $PS5_SDK_REV" >&2
    exit 2
fi
echo "setup-ps5-deps: OK patches/sdk/BASE == $PS5_SDK_REV"

# 1. Populate the foundation's three unpopulated third_party directories directly.
fetch_pinned "$LLAMA_URL"  "$FOUNDATION/third_party/llama.cpp"       "$LLAMA_REV"
fetch_pinned "$UI_URL"     "$FOUNDATION/third_party/ps5-homebrew-ui" "$UI_REV"
fetch_pinned "$FTPSRV_URL" "$FOUNDATION/third_party/ftpsrv"          "$FTPSRV_REV"

# 2. Fetch repacked ps5-opengl SDK archive and verify SHA-256 (even if cached).
glcache="$FOUNDATION/third_party/ps5-homebrew-ui/.deps/ps5-opengl"
glarchive="$glcache/ps5-opengl-sdk-1.0.0-extracted.tar.gz"
fetch_verified_file "$OPENGL_SDK_URL" "$glarchive" "$OPENGL_SDK_SHA" "ps5-opengl-sdk-1.0.0"
if [[ ! -f "$glcache/ps5-opengl-sdk-1.0.0/sdk/manifest.sha256" ]]; then
    tar -xzf "$glarchive" -C "$glcache"
    echo "setup-ps5-deps: OK extracted ps5-opengl-sdk-1.0.0"
fi
if [[ -x "$FOUNDATION/third_party/ps5-homebrew-ui/tools/fetch-opengl-sdk.sh" ]]; then
    bash "$FOUNDATION/third_party/ps5-homebrew-ui/tools/fetch-opengl-sdk.sh" > /dev/null
    echo "setup-ps5-deps: OK ps5-opengl manifest verified by upstream fetcher"
fi

# 3. Pre-fetch ps5-exporter v0.2.0 (required by scripts/build-app.sh:359-365).
fetch_verified_file "$EXPORTER_URL" "$FOUNDATION/.deps/ps5-exporter-0.2.0.elf" "$EXPORTER_SHA" "ps5-exporter-0.2.0.elf"

# 4. Clone PS5_Vulkan, PS5_PayloadSDK, and bc7enc_rdo (used by prepare-assets.sh for pic0/pic1.dds).
vk="$DEPS_SRC/PS5_Vulkan"
sdk_fork="$DEPS_SRC/PS5_PayloadSDK"
mesa="$DEPS_SRC/PS5_Mesa"

fetch_pinned "$PS5_VULKAN_URL" "$vk"       "$PS5_VULKAN_REV"
fetch_pinned "$PS5_SDK_URL"    "$sdk_fork" "$PS5_SDK_REV"
fetch_pinned "$BC7ENC_URL"     "$vk/.deps/native/bc7enc_rdo" "$BC7ENC_REV"

# 5. Fetch PS5_Mesa at exact base SHA, apply patches/mesa/0007..0010 using the
# EXACT upstream CI committer identity and --committer-date-is-author-date
# (PS5LM scripts/test-native-build.sh:206-207), and hard-fail on any SHA mismatch.
if [[ ! -d "$mesa/.git" ]]; then
    if [[ -e "$mesa" ]] && [[ -n "$(ls -A "$mesa" 2>/dev/null)" ]]; then
        echo "setup-ps5-deps: ERROR refusing non-empty non-git directory $mesa" >&2
        exit 2
    fi
    mkdir -p "$mesa"
    git -C "$mesa" init -q
    ensure_origin_remote "$mesa" "$PS5_MESA_URL"
    timeout 180 git -C "$mesa" fetch -q --depth 1 origin "$PS5_MESA_BASE"
    git -C "$mesa" checkout -q --detach FETCH_HEAD
fi
ensure_origin_remote "$mesa" "$PS5_MESA_URL"
if ! git -C "$mesa" diff --quiet HEAD --; then
    echo "setup-ps5-deps: ERROR modified tracked files in $mesa (refusing to overwrite)" >&2
    exit 2
fi
mesa_head="$(git -C "$mesa" rev-parse HEAD)"
if [[ "$mesa_head" == "$PS5_MESA_BASE" ]]; then
    git -C "$mesa" -c user.name='PS5LM CI' -c user.email='ci@ps5lm.invalid' \
        -c commit.gpgsign=false am --committer-date-is-author-date "$FOUNDATION"/patches/mesa/*.patch
    mesa_head="$(git -C "$mesa" rev-parse HEAD)"
fi
if [[ "$mesa_head" != "$PS5_MESA_PATCHED" ]]; then
    echo "setup-ps5-deps: ERROR PS5_Mesa HEAD is $mesa_head, expected $PS5_MESA_PATCHED" >&2
    exit 2
fi
for p in "$FOUNDATION"/patches/mesa/*.patch; do
    git -C "$mesa" apply --reverse --check "$p" || {
        echo "setup-ps5-deps: ERROR reverse check failed for $p" >&2
        exit 2
    }
done
echo "setup-ps5-deps: OK PS5_Mesa verified @ $mesa_head (all 4 Mesa patches reverse-check clean)"

# 6. Pre-fetch zlib 1.3.2 from GitHub mirror with exact SHA-256 verification.
zlib_archive="$vk/.deps/native/zlib/zlib-1.3.2.tar.gz"
fetch_verified_file "$ZLIB_URL" "$zlib_archive" "$ZLIB_SHA" "zlib-1.3.2.tar.gz"

if [[ "$FETCH_ONLY" -eq 1 ]]; then
    echo "=== Fetch-only verification complete (no toolchain builds run, no models downloaded) ==="
    exit 0
fi

# 7. Verify cross-build toolchain prerequisites before compiling SDK/libc/RADV.
llvm_config="$(command -v "${LLVM_CONFIG:-llvm-config}")" || {
    echo "setup-ps5-deps: ERROR missing LLVM_CONFIG tool (${LLVM_CONFIG:-llvm-config})" >&2
    exit 2
}
export LLVM_CONFIG="$llvm_config"
for tool in git clang clang++ make wget unzip sha256sum timeout python3 cmake ninja meson rsync glslangValidator glslc pkg-config curl ffmpeg patch; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "setup-ps5-deps: ERROR missing required tool: $tool" >&2
        exit 2
    }
done

# 8. Build SDK host setup, clean-room libc.prx + ps5-native-tool, and patched RADV.
export PS5_PAYLOAD_SDK_FORK="$sdk_fork"
export PS5_VULKAN_ROOT="$vk"
timeout 300 bash "$vk/tools/setup-native-dependencies.sh"
export PS5_PAYLOAD_SDK="$vk/.deps/native/ps5-payload-sdk"
[[ "$(cat "$PS5_PAYLOAD_SDK/.ps5-sdk-revision")" == "$PS5_SDK_REV" ]] || {
    echo "setup-ps5-deps: ERROR installed SDK revision mismatch" >&2
    exit 2
}

timeout 180 make -C "$vk" libc

# Copy ps5-native-tool where build-app.sh:22 expects it (without building demo title).
mkdir -p "$vk/build/host"
cp "$vk/build/runtime-shim/ps5-native-tool" "$vk/build/host/ps5-native-tool"

# Bound Ninja parallelism during RADV compilation.
wrap_dir="$DEPS_SRC/.bin"
mkdir -p "$wrap_dir"
ninja_real="$(command -v ninja)"
printf '#!/bin/sh\nexec "%s" -j "%s" "$@"\n' "$ninja_real" "$BUILD_JOBS" > "$wrap_dir/ninja"
chmod +x "$wrap_dir/ninja"
export NINJA="$wrap_dir/ninja"

export PS5_MESA_FORK="$mesa"
export PS5_MESA_REVISION="$PS5_MESA_PATCHED"
timeout 1800 bash "$vk/tools/build-radv.sh" release

radv_archive="$vk/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"
if ! grep -aq RADV_PS5_SUBMIT_STATS "$radv_archive"; then
    echo "setup-ps5-deps: ERROR $radv_archive lacks RADV_PS5_SUBMIT_STATS (Mesa patch 0010)" >&2
    exit 2
fi

echo "=== ORBIT-PS5 dependency build complete ==="
