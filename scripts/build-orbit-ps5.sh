#!/usr/bin/env bash
# Preflight wrapper for building ORBIT's PS5 native title from source/ps5lm/PS5LM-main/.
# Fails cleanly with an explicit missing-tool report if run on an unprepared host
# (e.g., Debian 12 without LLVM 19 / CMake / Ninja / Meson / SPIR-V tooling).
#
# Usage:
#   bash scripts/build-orbit-ps5.sh [--check-only]
#
# Environment overrides:
#   ORBIT_PREBUILT_UI=OFF   (mapped to PS5LM_PREBUILT_UI; defaults to OFF for ORBIT POC)
#   BUILD_JOBS=2            (sets CMAKE_BUILD_PARALLEL_LEVEL)
set -euo pipefail
export LC_ALL=C

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
FOUNDATION="$REPO_ROOT/source/ps5lm/PS5LM-main"
CHECK_ONLY=0
if [[ "${1:-}" == "--check-only" ]]; then
    CHECK_ONLY=1
fi

missing_tools=()
for tool in git clang clang++ lld llvm-ar llvm-objcopy cmake ninja meson glslc glslangValidator python3 curl patch pkg-config; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        missing_tools+=("$tool")
    fi
done

if (( ${#missing_tools[@]} > 0 )); then
    echo "build-orbit-ps5: MISSING required host tools: ${missing_tools[*]}" >&2
    echo "build-orbit-ps5: Use scripts/Dockerfile.ps5-build (Debian trixie + LLVM 19) on a Docker-capable Linux host." >&2
    exit 2
fi

missing_deps=()
for path in \
    "$FOUNDATION/third_party/llama.cpp/.git" \
    "$FOUNDATION/third_party/ps5-homebrew-ui/.git" \
    "$FOUNDATION/third_party/ftpsrv/.git" \
    "$FOUNDATION/.deps/src/PS5_Vulkan/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a" \
    "$FOUNDATION/.deps/src/PS5_Vulkan/runtime/libc.prx" \
    "$FOUNDATION/.deps/src/PS5_Vulkan/build/host/ps5-native-tool"; do
    [[ -e "$path" ]] || missing_deps+=("$path")
done

if (( ${#missing_deps[@]} > 0 )); then
    echo "build-orbit-ps5: MISSING required pinned dependencies:" >&2
    printf '  - %s\n' "${missing_deps[@]}" >&2
    echo "build-orbit-ps5: Run: bash scripts/setup-ps5-deps.sh" >&2
    exit 2
fi

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    echo "build-orbit-ps5: preflight OK (tools and dependencies present)."
    exit 0
fi

export CMAKE_BUILD_PARALLEL_LEVEL="${BUILD_JOBS:-2}"
export PS5LM_PREBUILT_UI="${ORBIT_PREBUILT_UI:-OFF}"
exec bash "$FOUNDATION/scripts/build-app.sh"
