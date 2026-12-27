#!/usr/bin/env bash
# Validates ORBIT version consistency across version.hpp, param.json,
# dashboard UI, diagnostics/logs, CHANGELOG.md, build/release/verify scripts,
# and active deployment/identity docs so no component can silently drift.
set -euo pipefail

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"

python3 - "$REPO_ROOT" <<'PY'
import json
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
ps5_app = root / "source/ps5lm/PS5LM-main/ps5/app"
errors = []

# 1. Single source of truth: ps5/app/version.hpp
version_hpp = (ps5_app / "version.hpp").read_text(encoding="utf-8")
m_ver = re.search(r'^#define\s+ORBIT_VERSION\s+"(\d+)\.(\d+)\.(\d+)"\s*$', version_hpp, re.M)
if not m_ver:
    raise SystemExit("test-version-consistency: FAIL: missing or invalid ORBIT_VERSION in ps5/app/version.hpp")
major, minor, patch = int(m_ver.group(1)), int(m_ver.group(2)), int(m_ver.group(3))
orbit_version = f"{major}.{minor}.{patch}"
expected_content_version = f"{major + 1:02d}.{minor:03d}.{patch:03d}"

if not re.search(r'^#define\s+PS5LM_VERSION\s+ORBIT_VERSION\s*$', version_hpp, re.M):
    errors.append("version.hpp must keep PS5LM_VERSION aliased to ORBIT_VERSION")

# 2. PS5 param.json metadata & immutable identity
param = json.loads((ps5_app / "sce_sys/param.json").read_text(encoding="utf-8"))
if param.get("titleId") != "PPSA94700":
    errors.append(f"param.json titleId={param.get('titleId')!r}, expected 'PPSA94700'")
if param.get("contentId") != "UP9000-PPSA94700_00-ORBITCOMPANION01":
    errors.append(f"param.json contentId={param.get('contentId')!r}, expected 'UP9000-PPSA94700_00-ORBITCOMPANION01'")
if param.get("localizedParameters", {}).get("en-US", {}).get("titleName") != "ORBIT":
    errors.append("param.json titleName must remain 'ORBIT'")
if param.get("contentVersion") != expected_content_version:
    errors.append(
        f"param.json contentVersion={param.get('contentVersion')!r}, expected {expected_content_version!r} "
        f"for ORBIT_VERSION {orbit_version!r}"
    )

# 3. Dashboard header must render ORBIT_VERSION dynamically (no hardcoded vX.Y.Z literal)
dashboard_cpp = (ps5_app / "dashboard.cpp").read_text(encoding="utf-8")
if '"v" ORBIT_VERSION' not in dashboard_cpp:
    errors.append('dashboard.cpp must display "v" ORBIT_VERSION')
if '"v" PS5LM_VERSION' in dashboard_cpp:
    errors.append('dashboard.cpp must not use legacy "v" PS5LM_VERSION')
hardcoded_dash = re.findall(r'"v\d+\.\d+\.\d+"', dashboard_cpp)
if hardcoded_dash:
    errors.append(f"dashboard.cpp contains hardcoded version literal(s): {hardcoded_dash}")

# 4. Diagnostics report & startup log in main.cpp must reference ORBIT_VERSION dynamically
main_cpp = (ps5_app / "main.cpp").read_text(encoding="utf-8")
if "in.version = ORBIT_VERSION;" not in main_cpp:
    errors.append("main.cpp must set debug report in.version = ORBIT_VERSION;")
if '"ORBIT version " ORBIT_VERSION' not in main_cpp:
    errors.append('main.cpp startup log must use "ORBIT version " ORBIT_VERSION')
hardcoded_main = re.findall(r'"(?:ORBIT version |v)\d+\.\d+\.\d+', main_cpp)
if hardcoded_main:
    errors.append(f"main.cpp contains hardcoded ORBIT version literal(s): {hardcoded_main}")

# 5. CHANGELOG.md must contain an entry for the current ORBIT_VERSION
changelog = (root / "source/ps5lm/PS5LM-main/CHANGELOG.md").read_text(encoding="utf-8")
if not re.search(rf'^## \[{re.escape(orbit_version)}\]', changelog, re.M):
    errors.append(f"CHANGELOG.md missing section header: ## [{orbit_version}]")

# 6. Release, build & verify scripts must read ORBIT_VERSION & track contentVersion
release_sh = (root / "source/ps5lm/PS5LM-main/scripts/release-app.sh").read_text(encoding="utf-8")
if "ORBIT_VERSION" not in release_sh or 'orbit-app-v$version.zip' not in release_sh:
    errors.append("release-app.sh must read ORBIT_VERSION and output orbit-app-v$version.zip")

build_sh = (root / "scripts/build-orbit-ps5.sh").read_text(encoding="utf-8")
if '"orbit_version":' not in build_sh or '"content_version":' not in build_sh:
    errors.append("build-orbit-ps5.sh manifest must emit orbit_version and content_version")

verify_sh = (root / "scripts/verify-orbit-artifact.sh").read_text(encoding="utf-8")
if "expected_content_version" not in verify_sh or '"orbit_version":' not in verify_sh:
    errors.append("verify-orbit-artifact.sh must validate contentVersion against ORBIT_VERSION and emit orbit_version")

# 7. Active docs must reflect both ORBIT_VERSION and contentVersion
doc_paths = [
    root / "source/ps5lm/PS5LM-main/ORBIT_FORK.md",
    root / "docs/ORBIT_PS5_IDENTITY.md",
    root / "docs/RELEASE_AND_UPDATES.md",
    root / "ps5/DEPLOYMENT_README.md",
    root / "docs/BRANDING_AND_ASSET_AUDIT.md",
    root / "docs/PHASE_2_3_MODEL_RUNTIME_REPORT.md",
    root / "docs/BUILD_STATUS.md",
]
for dp in doc_paths:
    text = dp.read_text(encoding="utf-8")
    rel = dp.relative_to(root).as_posix()
    if orbit_version not in text:
        errors.append(f"{rel} does not reference ORBIT_VERSION {orbit_version}")
    if expected_content_version not in text:
        errors.append(f"{rel} does not reference contentVersion {expected_content_version}")

if errors:
    for e in errors:
        print(f"test-version-consistency: FAIL: {e}", file=sys.stderr)
    raise SystemExit(1)

print(
    f"test-version-consistency: OK orbit_version={orbit_version} "
    f"contentVersion={expected_content_version} titleId=PPSA94700"
)
PY
