#!/usr/bin/env bash
# Preflight and cross-build wrapper for ORBIT's PS5 native foundation
# (and optionally a clean stock PS5LM baseline for comparison).
#
# Fails cleanly with an explicit missing-tool / missing-dep report if run on
# an unprepared host (such as the AI Studio Debian 12 container).
#
# Usage:
#   bash scripts/build-orbit-ps5.sh [--check-only] [--foundation-dir PATH] [--output-json PATH]
#
# Environment overrides:
#   ORBIT_PS5_DEPS_SRC   shared dir containing PS5_Vulkan, PS5_PayloadSDK, PS5_Mesa
#   ORBIT_PREBUILT_UI    OFF (default) or ON (mapped to PS5LM_PREBUILT_UI)
#   BUILD_JOBS           parallel compiler jobs (default: 2)
set -Eeuo pipefail
export LC_ALL=C

on_err() {
    local rc=$?
    echo "build-orbit-ps5: ERROR command failed (exit $rc) at line ${BASH_LINENO[0]}: $BASH_COMMAND" >&2
}
trap on_err ERR

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
FOUNDATION="$REPO_ROOT/source/ps5lm/PS5LM-main"
CHECK_ONLY=0
OUTPUT_JSON=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --check-only) CHECK_ONLY=1; shift ;;
        --foundation-dir) FOUNDATION="$2"; shift 2 ;;
        --output-json) OUTPUT_JSON="$2"; shift 2 ;;
        *) echo "build-orbit-ps5: unknown argument: $1" >&2; exit 2 ;;
    esac
done

FOUNDATION="$(cd -- "$FOUNDATION" && pwd)"
DEPS_SRC="${ORBIT_PS5_DEPS_SRC:-$FOUNDATION/.deps/src}"
MESA_PATCHED_EXPECTED="97859a72269931a8e03df0de999c6960dc21eed0"
SDK_EXPECTED="b83202be73e930050e00de0f1b4d9ec46c0391bf"

missing_tools=()
for tool in git clang clang++ ld.lld llvm-ar llvm-objcopy make wget unzip sha256sum timeout python3 cmake ninja meson rsync glslangValidator glslc pkg-config curl ffmpeg xxd patch; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        missing_tools+=("$tool")
    fi
done
llvm_config_bin="${LLVM_CONFIG:-llvm-config}"
if ! command -v "$llvm_config_bin" >/dev/null 2>&1; then
    missing_tools+=("$llvm_config_bin")
fi

if (( ${#missing_tools[@]} > 0 )); then
    echo "build-orbit-ps5: MISSING required host tools: ${missing_tools[*]}" >&2
    echo "build-orbit-ps5: Use scripts/Dockerfile.ps5-build (Debian trixie + LLVM 19) or .github/workflows/orbit-ps5-crossbuild.yml." >&2
    exit 2
fi

vk="$DEPS_SRC/PS5_Vulkan"
sdk_fork="$DEPS_SRC/PS5_PayloadSDK"
mesa="$DEPS_SRC/PS5_Mesa"
sdk="$vk/.deps/native/ps5-payload-sdk"
radv_archive="$vk/.deps/native/radv-release/lib/libvulkan_radeon.ps5.a"
tool="$vk/build/host/ps5-native-tool"
glcache="$FOUNDATION/third_party/ps5-homebrew-ui/.deps/ps5-opengl/ps5-opengl-sdk-1.0.0"

missing_deps=()
for path in \
    "$FOUNDATION/third_party/llama.cpp/.git" \
    "$FOUNDATION/third_party/ps5-homebrew-ui/.git" \
    "$FOUNDATION/third_party/ftpsrv/.git" \
    "$glcache/sdk/manifest.sha256" \
    "$FOUNDATION/.deps/ps5-exporter-0.2.0.elf" \
    "$sdk/.ps5-sdk-revision" \
    "$radv_archive" \
    "$vk/runtime/libc.prx" \
    "$tool" \
    "$mesa/.git"; do
    [[ -e "$path" ]] || missing_deps+=("$path")
done

if (( ${#missing_deps[@]} > 0 )); then
    echo "build-orbit-ps5: MISSING required pinned dependencies:" >&2
    printf '  - %s\n' "${missing_deps[@]}" >&2
    echo "build-orbit-ps5: Run: bash scripts/setup-ps5-deps.sh --foundation-dir \"$FOUNDATION\"" >&2
    exit 2
fi

# Verify Mesa patched SHA and RADV patch 0010 marker.
mesa_head="$(git -C "$mesa" rev-parse HEAD)"
if [[ "$mesa_head" != "$MESA_PATCHED_EXPECTED" ]]; then
    echo "build-orbit-ps5: ERROR PS5_Mesa HEAD is $mesa_head, expected $MESA_PATCHED_EXPECTED" >&2
    exit 2
fi
if ! grep -aq RADV_PS5_SUBMIT_STATS "$radv_archive"; then
    echo "build-orbit-ps5: ERROR $radv_archive lacks RADV_PS5_SUBMIT_STATS (Mesa patch 0010)" >&2
    exit 2
fi
if [[ "$(cat "$sdk/.ps5-sdk-revision")" != "$SDK_EXPECTED" ]]; then
    echo "build-orbit-ps5: ERROR SDK revision mismatch in $sdk/.ps5-sdk-revision" >&2
    exit 2
fi

if [[ "$CHECK_ONLY" -eq 1 ]]; then
    echo "build-orbit-ps5: preflight OK (tools, deps, Mesa SHA, SDK rev, and RADV patch 0010 verified)."
    exit 0
fi

export LLVM_CONFIG="$(command -v "$llvm_config_bin")"
export PS5_VULKAN_ROOT="$vk"
export PS5_PAYLOAD_SDK_FORK="$sdk_fork"
export PS5_PAYLOAD_SDK="$sdk"
export PS5_MESA_FORK="$mesa"
export PS5_MESA_REVISION="$mesa_head"
export PS5_OPENGL_SDK="$(bash "$FOUNDATION/third_party/ps5-homebrew-ui/tools/fetch-opengl-sdk.sh")"
export CMAKE_BUILD_PARALLEL_LEVEL="${BUILD_JOBS:-2}"
export PS5LM_PREBUILT_UI="${ORBIT_PREBUILT_UI:-OFF}"

# Restore executable mode bits if Git/ZIP sync stripped POSIX permissions (Run #2: apply-patches.sh exit 126).
for exec_file in \
    "$FOUNDATION/scripts/"*.sh \
    "$FOUNDATION/ps5/app/ps5cc" \
    "$FOUNDATION/ps5/app/ps5cxx"; do
    if [[ -f "$exec_file" && ! -x "$exec_file" ]]; then
        chmod +x "$exec_file"
        echo "build-orbit-ps5: restored +x on $exec_file"
    fi
done

bash "$FOUNDATION/scripts/build-app.sh"

title_id="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' "$FOUNDATION/ps5/app/sce_sys/param.json")"
app="$FOUNDATION/build/app-ps5/title/$title_id"

bash "$vk/tools/inspect.sh" "$FOUNDATION/build/app-ps5/eboot.elf"
bash "$vk/tools/inspect.sh" "$app/eboot.bin"
"$tool" self --inspect --file "$app/eboot.bin"

if [[ -n "$OUTPUT_JSON" ]]; then
    mkdir -p "$(dirname "$OUTPUT_JSON")"
    python3 - "$OUTPUT_JSON" "$FOUNDATION" "$app" "$title_id" "$mesa_head" "$sdk" "$vk" <<'PY'
import hashlib, json, subprocess, sys
from pathlib import Path

out_json, foundation, app = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])
title_id, mesa_head, sdk, vk = sys.argv[4:8]

def sha256(p: Path):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def git_head(p: Path):
    return subprocess.check_output(["git", "-C", str(p), "rev-parse", "HEAD"], text=True).strip()

param = json.loads((app / "sce_sys/param.json").read_text())
version_hpp = (foundation / "ps5/app/version.hpp").read_text()
import re
m_ver = re.search(r'^#define\s+ORBIT_VERSION\s+"([^"]+)"', version_hpp, re.M)
orbit_version = m_ver.group(1) if m_ver else "unknown"
artifacts = {}
for rel in ("eboot.bin", "sce_module/libc.prx", "sce_sys/param.json",
            "sce_sys/icon0.png", "sce_sys/pic0.dds", "sce_sys/pic1.dds",
            "payloads/ps5-exporter.elf", "payloads/ps5lm-ftpsrv.elf"):
    fp = app / rel
    if fp.is_file():
        artifacts[rel] = {"bytes": fp.stat().st_size, "sha256": sha256(fp)}

for rel in ("eboot.elf", "eboot-ppr.bin", f"launch-{title_id}.elf"):
    fp = foundation / "build/app-ps5" / rel
    if fp.is_file():
        artifacts[f"build/app-ps5/{rel}"] = {"bytes": fp.stat().st_size, "sha256": sha256(fp)}

result = {
    "status": "cross-build-and-fself-inspect-passed",
    "scope": "Static PS5 cross-build and ELF/fSELF inspection ONLY; NOT Firmware 14.42 installation, launch, or inference",
    "orbit_version": orbit_version,
    "content_version": param.get("contentVersion"),
    "title_id": title_id,
    "content_id": param.get("contentId"),
    "title_name": param.get("localizedParameters", {}).get("en-US", {}).get("titleName"),
    "versions": {
        "clang": subprocess.check_output(["clang", "--version"], text=True).splitlines()[0],
        "ps5_payload_sdk": Path(sdk, ".ps5-sdk-revision").read_text().strip(),
        "ps5_vulkan": git_head(Path(vk)),
        "ps5_mesa_patched": mesa_head,
        "llama_cpp": git_head(foundation / "third_party/llama.cpp"),
        "ps5_homebrew_ui": git_head(foundation / "third_party/ps5-homebrew-ui"),
        "ftpsrv": git_head(foundation / "third_party/ftpsrv"),
    },
    "artifacts": artifacts,
}
out_json.write_text(json.dumps(result, indent=2) + "\n")
print(json.dumps(result, indent=2))
PY
fi
