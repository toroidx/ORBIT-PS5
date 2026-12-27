#!/usr/bin/env bash
# Fetches and verifies all exact pinned third-party sources required to build
# ORBIT's PS5 foundation (source/ps5lm/PS5LM-main/).
#
# Important: source/ps5lm/PS5LM-main/ is an extracted ZIP archive (NOT a Git
# checkout), so `git submodule update` will NOT work inside it. This script
# clones each pinned dependency directly at its exact verified commit SHA.
#
# Does NOT download any LLM/GGUF model weights.
# Use --fetch-only to clone & verify sources without compiling RADV/libc.
set -euo pipefail
export LC_ALL=C

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
FOUNDATION="$REPO_ROOT/source/ps5lm/PS5LM-main"
DEPS_SRC="${ORBIT_PS5_DEPS_SRC:-$FOUNDATION/.deps/src}"
FETCH_ONLY=0

if [[ "${1:-}" == "--fetch-only" ]]; then
    FETCH_ONLY=1
fi

# Exact pinned revisions (verified from PS5LM .github/workflows/native-build.yml,
# docs/CI.md, patches/sdk/BASE, PS5_Vulkan setup/build scripts, and GitHub tree).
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

OPENGL_SDK_URL="https://github.com/cobanov/PS5LM/releases/download/deps-ps5-opengl-1.0.0/ps5-opengl-sdk-1.0.0.tar.gz"
OPENGL_SDK_SHA="a3ce70a1d3278a2367c3135f034d4925dc85cc4bda30916f44aa474d37241053"

ZLIB_URL="https://github.com/madler/zlib/releases/download/v1.3.2/zlib-1.3.2.tar.gz"
ZLIB_SHA="bb329a0a2cd0274d05519d61c667c062e06990d72e125ee2dfa8de64f0119d16"

fetch_pinned() {
    local url="$1" dir="$2" rev="$3"
    if [[ -d "$dir/.git" ]]; then
        local head
        head="$(git -C "$dir" rev-parse HEAD)"
        if [[ "$head" != "$rev" ]]; then
            echo "setup-ps5-deps: $dir is at $head, expected $rev" >&2
            exit 2
        fi
        echo "setup-ps5-deps: OK (existing) $dir @ $rev"
        return 0
    fi
    if [[ -e "$dir" ]] && [[ -n "$(ls -A "$dir" 2>/dev/null)" ]]; then
        echo "setup-ps5-deps: refusing non-empty non-git directory $dir" >&2
        exit 2
    fi
    mkdir -p "$dir"
    git -C "$dir" init -q
    git -C "$dir" remote add origin "$url"
    git -C "$dir" fetch -q --depth 1 origin "$rev"
    git -C "$dir" checkout -q --detach "$rev"
    [[ "$(git -C "$dir" rev-parse HEAD)" == "$rev" ]] || {
        echo "setup-ps5-deps: failed to verify $rev in $dir" >&2
        exit 2
    }
    echo "setup-ps5-deps: OK (fetched) $dir @ $rev"
}

echo "=== ORBIT-PS5 Pinned Dependency Setup ==="
mkdir -p "$DEPS_SRC"

# Check SDK patch base file matches pinned SDK revision.
if [[ "$(cat "$FOUNDATION/patches/sdk/BASE")" != "$PS5_SDK_REV" ]]; then
    echo "setup-ps5-deps: patches/sdk/BASE mismatch!" >&2
    exit 2
fi

# 1. Populate PS5LM's three unpopulated third_party directories directly.
fetch_pinned "$LLAMA_URL"  "$FOUNDATION/third_party/llama.cpp"       "$LLAMA_REV"
fetch_pinned "$UI_URL"     "$FOUNDATION/third_party/ps5-homebrew-ui" "$UI_REV"
fetch_pinned "$FTPSRV_URL" "$FOUNDATION/third_party/ftpsrv"          "$FTPSRV_REV"

# 2. Fetch repacked ps5-opengl SDK archive and verify SHA-256.
glcache="$FOUNDATION/third_party/ps5-homebrew-ui/.deps/ps5-opengl"
glarchive="$glcache/ps5-opengl-sdk-1.0.0-extracted.tar.gz"
if [[ ! -f "$glcache/ps5-opengl-sdk-1.0.0/sdk/manifest.sha256" ]]; then
    mkdir -p "$glcache"
    curl -fL -o "$glarchive.part" "$OPENGL_SDK_URL"
    echo "$OPENGL_SDK_SHA  $glarchive.part" | sha256sum --check --strict --quiet
    mv "$glarchive.part" "$glarchive"
    tar -xzf "$glarchive" -C "$glcache"
    echo "setup-ps5-deps: OK ps5-opengl-sdk-1.0.0 verified"
fi

# 3. Clone PS5_Vulkan, PS5_PayloadSDK, and PS5_Mesa at exact pinned SHAs.
vk="$DEPS_SRC/PS5_Vulkan"
sdk_fork="$DEPS_SRC/PS5_PayloadSDK"
mesa="$DEPS_SRC/PS5_Mesa"

fetch_pinned "$PS5_VULKAN_URL" "$vk"       "$PS5_VULKAN_REV"
fetch_pinned "$PS5_SDK_URL"    "$sdk_fork" "$PS5_SDK_REV"

if [[ ! -d "$mesa/.git" ]]; then
    fetch_pinned "$PS5_MESA_URL" "$mesa" "$PS5_MESA_BASE"
    GIT_AUTHOR_NAME="ORBIT Build" GIT_AUTHOR_EMAIL="build@orbit.local" \
    GIT_COMMITTER_NAME="ORBIT Build" GIT_COMMITTER_EMAIL="build@orbit.local" \
      git -C "$mesa" am --committer-date-is-author-date "$FOUNDATION"/patches/mesa/*.patch
    echo "setup-ps5-deps: applied patches/mesa/0007..0010 on PS5_Mesa ($PS5_MESA_BASE -> $(git -C "$mesa" rev-parse HEAD))"
    echo "setup-ps5-deps: (note: PS5LM CI pinned patched commit $PS5_MESA_PATCHED using its fixed patch dates)"
fi

# 4. Pre-fetch zlib 1.3.2 from GitHub mirror with exact SHA-256 check.
zlib_archive="$vk/.deps/native/zlib/zlib-1.3.2.tar.gz"
if [[ ! -f "$zlib_archive" ]]; then
    mkdir -p "$(dirname "$zlib_archive")"
    curl -fL -o "$zlib_archive.part" "$ZLIB_URL"
    echo "$ZLIB_SHA  $zlib_archive.part" | sha256sum --check --strict --quiet
    mv "$zlib_archive.part" "$zlib_archive"
    echo "setup-ps5-deps: OK zlib-1.3.2 verified"
fi

if [[ "$FETCH_ONLY" -eq 1 ]]; then
    echo "=== Fetch-only complete. Run without --fetch-only on a Debian trixie / LLVM-19 build host to compile libc & RADV. ==="
    exit 0
fi

# 5. Build PS5_PayloadSDK setup, clean-room libc.prx + ps5-native-tool, and patched RADV.
export PS5_PAYLOAD_SDK_FORK="$sdk_fork"
export PS5_VULKAN_ROOT="$vk"
export PS5_MESA_FORK="$mesa"
export PS5_MESA_REVISION="$(git -C "$mesa" rev-parse HEAD)"

bash "$vk/tools/setup-native-dependencies.sh"
export PS5_PAYLOAD_SDK="$vk/.deps/native/ps5-payload-sdk"
make -C "$vk" libc
bash "$vk/tools/build-radv.sh" release

echo "=== ORBIT-PS5 dependency build complete ==="
