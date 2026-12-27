#!/usr/bin/env bash
# Validates the static ORBIT PS5 Target B (PPSA94700) deployment artifact
# layout, metadata, required assets/payloads, executable mode bits, absence of
# nesting/temp files, SHA-256 checksums, and optional ZIP archive integrity.
#
# Does NOT modify Target A, backup ZIPs, or any source files.
# Does NOT claim PS5 Firmware 14.42 runtime compatibility.
#
# Usage:
#   bash scripts/verify-orbit-artifact.sh \
#     [--app-dir PATH] \
#     [--title-id ID] \
#     [--write-checksums] \
#     [--verify-zip PATH] \
#     [--skip-exporter-sha]
set -Eeuo pipefail
export LC_ALL=C

on_err() {
    local rc=$?
    echo "verify-orbit-artifact: ERROR command failed (exit $rc) at line ${BASH_LINENO[0]}: $BASH_COMMAND" >&2
}
trap on_err ERR

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
APP_DIR="$REPO_ROOT/source/ps5lm/PS5LM-main/build/app-ps5"
TITLE_ID="PPSA94700"
EXPECTED_CONTENT_ID="UP9000-PPSA94700_00-ORBITCOMPANION01"
EXPECTED_TITLE_NAME="ORBIT"
EXPECTED_FLEX_MEM=268435456
EXPECTED_DOWNLOAD_DATA=16384
EXPECTED_EXPORTER_SHA="0d19f7a293eeb30178ba562a3712abfdc50f6b6ebbe180ceaad92dc557948ba8"
WRITE_CHECKSUMS=0
VERIFY_ZIP=""
SKIP_EXPORTER_SHA=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app-dir) APP_DIR="$2"; shift 2 ;;
        --title-id) TITLE_ID="$2"; shift 2 ;;
        --write-checksums) WRITE_CHECKSUMS=1; shift ;;
        --verify-zip) VERIFY_ZIP="$2"; shift 2 ;;
        --skip-exporter-sha) SKIP_EXPORTER_SHA=1; shift ;;
        *) echo "verify-orbit-artifact: unknown argument: $1" >&2; exit 2 ;;
    esac
done

APP_DIR="$(cd -- "$APP_DIR" && pwd)"
TITLE_DIR="$APP_DIR/title/$TITLE_ID"
LAUNCH_ELF="$APP_DIR/launch-$TITLE_ID.elf"

[[ -d "$TITLE_DIR" ]] || { echo "verify-orbit-artifact: ERROR missing title dir: $TITLE_DIR" >&2; exit 1; }
[[ -s "$LAUNCH_ELF" ]] || { echo "verify-orbit-artifact: ERROR missing or empty launch helper: $LAUNCH_ELF" >&2; exit 1; }

VERSION_HPP="$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app/version.hpp"

python3 - "$APP_DIR" "$TITLE_ID" "$EXPECTED_CONTENT_ID" "$EXPECTED_TITLE_NAME" \
    "$EXPECTED_FLEX_MEM" "$EXPECTED_DOWNLOAD_DATA" "$EXPECTED_EXPORTER_SHA" \
    "$WRITE_CHECKSUMS" "$VERIFY_ZIP" "$SKIP_EXPORTER_SHA" "$VERSION_HPP" <<'PY'
import hashlib
import json
import os
import re
import stat
import sys
import zipfile
from pathlib import Path

(
    app_dir_s,
    title_id,
    expected_content_id,
    expected_title_name,
    expected_flex_s,
    expected_dl_s,
    expected_exporter_sha,
    write_checksums_s,
    verify_zip_s,
    skip_exporter_sha_s,
    version_hpp_s,
) = sys.argv[1:12]

app_dir = Path(app_dir_s)
title_dir = app_dir / "title" / title_id
launch_elf = app_dir / f"launch-{title_id}.elf"
expected_flex = int(expected_flex_s)
expected_dl = int(expected_dl_s)
write_checksums = write_checksums_s == "1"
skip_exporter_sha = skip_exporter_sha_s == "1"

version_hpp = Path(version_hpp_s)
orbit_version = ""
expected_content_version = ""
if not version_hpp.is_file():
    raise SystemExit(f"verify-orbit-artifact: FAIL: missing version header: {version_hpp}")
m_ver = re.search(r'^#define\s+ORBIT_VERSION\s+"(\d+)\.(\d+)\.(\d+)"', version_hpp.read_text(encoding="utf-8"), re.M)
if not m_ver:
    raise SystemExit(f"verify-orbit-artifact: FAIL: invalid or missing ORBIT_VERSION in {version_hpp}")
orbit_major, orbit_minor, orbit_patch = (int(m_ver.group(1)), int(m_ver.group(2)), int(m_ver.group(3)))
orbit_version = f"{orbit_major}.{orbit_minor}.{orbit_patch}"
expected_content_version = f"{orbit_major + 1:02d}.{orbit_minor:03d}.{orbit_patch:03d}"

REQUIRED_FILES = [
    "eboot.bin",
    "sce_sys/param.json",
    "sce_sys/icon0.png",
    "sce_sys/pic0.dds",
    "sce_sys/pic1.dds",
    "sce_module/libc.prx",
    "assets/fonts/manrope-200.huifont",
    "assets/fonts/manrope-500.huifont",
    "assets/fonts/manrope-600.huifont",
    "assets/fonts/manrope-LICENSE.txt",
    "assets/fonts/dejavu-sans-mono.huifont",
    "assets/fonts/DejaVu-LICENSE.txt",
    "assets/audio/sfx/glass/NOTICE.txt",
    "assets/audio/sfx/glass/back_01.wav",
    "assets/audio/sfx/glass/complete_01.wav",
    "assets/audio/sfx/glass/error_01.wav",
    "assets/audio/sfx/glass/focus_01.wav",
    "assets/audio/sfx/glass/launch_01.wav",
    "assets/audio/sfx/glass/modal_close_01.wav",
    "assets/audio/sfx/glass/modal_open_01.wav",
    "assets/audio/sfx/glass/notify_01.wav",
    "assets/audio/sfx/glass/select_01.wav",
    "assets/audio/sfx/glass/tab_01.wav",
    "assets/audio/sfx/glass/toggle_01.wav",
    "assets/audio/sfx/glass/type_01.wav",
    "payloads/ps5-exporter.elf",
    "payloads/ps5-exporter-NOTICE.txt",
    "payloads/ps5lm-ftpsrv.elf",
    "payloads/ps5lm-ftpsrv-LICENSE.txt",
    "payloads/ps5lm-ftpsrv-NOTICE.txt",
]

EXEC_FILES = [
    "eboot.bin",
    "sce_module/libc.prx",
]

FORBIDDEN_EXTS = {
    ".o", ".a", ".so", ".part", ".tmp", ".log", ".gguf", ".bak", ".orig", ".swp", ".pyc",
}
FORBIDDEN_NAMES = {
    ".DS_Store",
    "Thumbs.db",
    "llvm-pie.elf",
    "eboot.elf",
    "eboot-ppr.bin",
    f"launch-{title_id}.elf",
}
FORBIDDEN_TOP_DIRS = {title_id, "title", "build", "obj", "stubs", "sdk-heap", ".git", ".deps"}
ALLOWED_TOP_ENTRIES = {"eboot.bin", "sce_sys", "sce_module", "assets", "payloads"}

errors = []

def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()

# 1. Validate top-level layout inside title/<TITLE_ID>/ (no unexpected nesting).
top_entries = {p.name for p in title_dir.iterdir()}
unexpected_top = sorted(top_entries - ALLOWED_TOP_ENTRIES)
if unexpected_top:
    errors.append(f"Unexpected top-level entries inside {title_id}/: {unexpected_top}")
for bad_dir in sorted(top_entries & FORBIDDEN_TOP_DIRS):
    errors.append(f"Forbidden nested directory inside {title_id}/: {bad_dir}")

# 2. Validate param.json.
param_path = title_dir / "sce_sys" / "param.json"
if not param_path.is_file() or param_path.stat().st_size == 0:
    errors.append(f"Missing or empty param.json: {param_path}")
else:
    try:
        param = json.loads(param_path.read_text(encoding="utf-8"))
    except Exception as exc:
        errors.append(f"Invalid JSON in param.json: {exc}")
        param = None
    if param is not None:
        if param.get("titleId") != title_id:
            errors.append(f"param.json titleId={param.get('titleId')!r}, expected {title_id!r}")
        cid = param.get("contentId", "")
        if cid != expected_content_id or len(cid) != 36:
            errors.append(f"param.json contentId={cid!r} (len {len(cid)}), expected {expected_content_id!r} (len 36)")
        tname = param.get("localizedParameters", {}).get("en-US", {}).get("titleName")
        if tname != expected_title_name:
            errors.append(f"param.json en-US titleName={tname!r}, expected {expected_title_name!r}")
        if "amm" in param:
            errors.append("param.json must NOT contain 'amm' block")
        flex = param.get("kernel", {}).get("flexibleMemorySize")
        if flex != expected_flex:
            errors.append(f"param.json kernel.flexibleMemorySize={flex!r}, expected {expected_flex}")
        dldata = param.get("downloadDataSize")
        if dldata != expected_dl:
            errors.append(f"param.json downloadDataSize={dldata!r}, expected {expected_dl}")
        cver = param.get("contentVersion", "")
        if cver != expected_content_version:
            errors.append(
                f"param.json contentVersion={cver!r}, expected {expected_content_version!r} "
                f"(derived from ORBIT_VERSION {orbit_version!r})"
            )

# 3. Required files exist and are non-empty.
for rel in REQUIRED_FILES:
    fp = title_dir / rel
    if not fp.is_file():
        errors.append(f"Missing required file: {title_id}/{rel}")
    elif fp.stat().st_size == 0:
        errors.append(f"Empty required file: {title_id}/{rel}")

# 4. Executable permissions preserved on eboot.bin & libc.prx.
for rel in EXEC_FILES:
    fp = title_dir / rel
    if fp.is_file():
        mode = stat.S_IMODE(fp.stat().st_mode)
        if mode != 0o755:
            errors.append(f"Expected mode 0755 on {title_id}/{rel}, got {oct(mode)}")

# 5. Exporter pinned SHA-256 check.
exporter_fp = title_dir / "payloads" / "ps5-exporter.elf"
if exporter_fp.is_file() and not skip_exporter_sha:
    actual_exp_sha = sha256_file(exporter_fp)
    if actual_exp_sha != expected_exporter_sha:
        errors.append(f"ps5-exporter.elf SHA-256 mismatch: got {actual_exp_sha}, expected {expected_exporter_sha}")

# 6. Scan entire title dir for forbidden temp/build files or unexpected nesting.
deploy_files = []
for root, dirs, files in os.walk(title_dir):
    root_p = Path(root)
    for d in dirs:
        if d in {title_id, "title", ".git", ".deps"}:
            rel_d = (root_p / d).relative_to(title_dir)
            errors.append(f"Unexpected nested directory: {title_id}/{rel_d}")
    for fname in sorted(files):
        fp = root_p / fname
        rel_f = fp.relative_to(title_dir)
        if fname in FORBIDDEN_NAMES or fp.suffix.lower() in FORBIDDEN_EXTS:
            errors.append(f"Forbidden temporary/build file inside {title_id}/: {rel_f}")
        deploy_files.append(fp)

# Check launch helper outside title/<TITLE_ID>/
if not launch_elf.is_file() or launch_elf.stat().st_size == 0:
    errors.append(f"Missing or empty launch helper: {launch_elf.name}")

# 7. Optional ZIP verification.
if verify_zip_s:
    zp = Path(verify_zip_s)
    if not zp.is_file():
        errors.append(f"ZIP file not found: {zp}")
    else:
        with zipfile.ZipFile(zp, "r") as zf:
            corrupt = zf.testzip()
            if corrupt is not None:
                errors.append(f"Corrupt ZIP member: {corrupt}")
            names = set(zf.namelist())
            for rel in REQUIRED_FILES:
                zname = f"title/{title_id}/{rel}"
                if zname not in names:
                    errors.append(f"ZIP missing required entry: {zname}")
                elif rel in EXEC_FILES:
                    info = zf.getinfo(zname)
                    zmode = stat.S_IMODE(info.external_attr >> 16)
                    if zmode != 0o755:
                        errors.append(f"ZIP entry {zname} has mode {oct(zmode)}, expected 0755")
            launch_zname = f"launch-{title_id}.elf"
            if launch_zname not in names:
                errors.append(f"ZIP missing required entry: {launch_zname}")
            for name in sorted(names):
                if name.endswith("/"):
                    continue
                if name.startswith(f"title/{title_id}/"):
                    inner = name[len(f"title/{title_id}/"):]
                    parts = Path(inner).parts
                    if parts[0] not in ALLOWED_TOP_ENTRIES:
                        errors.append(f"ZIP has unexpected entry in {title_id}/: {name}")
                    if Path(inner).name in FORBIDDEN_NAMES or Path(inner).suffix.lower() in FORBIDDEN_EXTS:
                        errors.append(f"ZIP has forbidden temp/build file: {name}")
                    if title_id in parts:
                        errors.append(f"ZIP has nested {title_id}/ directory: {name}")

if errors:
    for e in errors:
        print(f"verify-orbit-artifact: FAIL: {e}", file=sys.stderr)
    sys.exit(1)

# 8. Deterministic SHA-256 checksums for all deployable files.
all_targets = sorted(deploy_files + [launch_elf], key=lambda p: p.relative_to(app_dir).as_posix())
checksum_lines = []
manifest_files = {}
for fp in all_targets:
    rel_posix = fp.relative_to(app_dir).as_posix()
    digest = sha256_file(fp)
    checksum_lines.append(f"{digest}  {rel_posix}")
    manifest_files[rel_posix] = {
        "bytes": fp.stat().st_size,
        "mode": oct(stat.S_IMODE(fp.stat().st_mode)),
        "sha256": digest,
    }

if write_checksums:
    sums_path = app_dir / "SHA256SUMS.txt"
    sums_path.write_text("\n".join(checksum_lines) + "\n", encoding="utf-8")
    manifest_path = app_dir / "artifact-manifest.json"
    manifest = {
        "orbit_version": orbit_version,
        "content_version": expected_content_version,
        "title_id": title_id,
        "content_id": expected_content_id,
        "title_name": expected_title_name,
        "layout": f"title/{title_id}/ + launch-{title_id}.elf",
        "deploy_folder": f"title/{title_id}/",
        "ps5_target_path": f"/data/homebrew/{title_id}/",
        "file_count": len(all_targets),
        "total_bytes": sum(item["bytes"] for item in manifest_files.values()),
        "files": manifest_files,
        "hardware_status": "Launch & 7-page UI verified on PS5 Firmware 14.42; inference & retail-game coexistence UNVERIFIED",
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"verify-orbit-artifact: wrote {sums_path} ({len(checksum_lines)} entries)")
    print(f"verify-orbit-artifact: wrote {manifest_path}")

print(
    f"verify-orbit-artifact: OK version={orbit_version} contentVersion={expected_content_version} "
    f"title={title_id} contentId={expected_content_id} "
    f"name={expected_title_name} files={len(all_targets)} "
    f"bytes={sum(item['bytes'] for item in manifest_files.values())}"
)
if verify_zip_s:
    print(f"verify-orbit-artifact: ZIP OK {verify_zip_s}")
PY

if [[ "$WRITE_CHECKSUMS" -eq 1 ]]; then
    (cd "$APP_DIR" && sha256sum -c --strict --quiet SHA256SUMS.txt)
    echo "verify-orbit-artifact: sha256sum -c --strict passed"
fi
