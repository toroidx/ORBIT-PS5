#!/usr/bin/env bash
# Self-test for scripts/verify-orbit-artifact.sh (positive + negative cases).
set -euo pipefail

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
VERIFIER="$REPO_ROOT/scripts/verify-orbit-artifact.sh"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

APP="$TMP/app-ps5"
T="$APP/title/PPSA94700"

make_valid_fixture() {
    rm -rf "$APP"
    mkdir -p "$T/sce_sys" "$T/sce_module" "$T/assets/fonts" "$T/assets/audio/sfx/glass" "$T/payloads"
    cp "$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app/sce_sys/param.json" "$T/sce_sys/param.json"
    cp "$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app/sce_sys/icon0.png" "$T/sce_sys/icon0.png"
    printf 'DDS_STUB_0' > "$T/sce_sys/pic0.dds"
    printf 'DDS_STUB_1' > "$T/sce_sys/pic1.dds"
    printf 'EBOOT_STUB' > "$T/eboot.bin"
    printf 'LIBC_STUB' > "$T/sce_module/libc.prx"
    chmod 755 "$T/eboot.bin" "$T/sce_module/libc.prx"
    for f in manrope-200.huifont manrope-500.huifont manrope-600.huifont manrope-LICENSE.txt \
             dejavu-sans-mono.huifont DejaVu-LICENSE.txt; do
        printf 'FONT_%s' "$f" > "$T/assets/fonts/$f"
    done
    for f in NOTICE.txt back_01.wav complete_01.wav error_01.wav focus_01.wav launch_01.wav \
             modal_close_01.wav modal_open_01.wav notify_01.wav select_01.wav tab_01.wav \
             toggle_01.wav type_01.wav; do
        printf 'SFX_%s' "$f" > "$T/assets/audio/sfx/glass/$f"
    done
    for f in ps5-exporter.elf ps5-exporter-NOTICE.txt ps5lm-ftpsrv.elf \
             ps5lm-ftpsrv-LICENSE.txt ps5lm-ftpsrv-NOTICE.txt; do
        printf 'PAY_%s' "$f" > "$T/payloads/$f"
    done
    printf 'LAUNCH_STUB' > "$APP/launch-PPSA94700.elf"
}

expect_fail() {
    local label="$1"
    shift
    if "$@" >/dev/null 2>&1; then
        echo "test-verify-orbit-artifact: FAIL (expected failure for: $label)" >&2
        exit 1
    fi
    echo "  [PASS] rejected: $label"
}

echo "Running verify-orbit-artifact.sh self-tests..."

# 1. Positive fixture + checksum generation + ZIP check
make_valid_fixture
bash "$VERIFIER" --app-dir "$APP" --write-checksums --skip-exporter-sha >/dev/null
test -s "$APP/SHA256SUMS.txt"
test -s "$APP/artifact-manifest.json"
echo "  [PASS] valid fixture verified & SHA256SUMS.txt + artifact-manifest.json generated"

python3 - "$APP" "$TMP/test.zip" <<'PY'
import sys, zipfile
from pathlib import Path
app, zp = Path(sys.argv[1]), Path(sys.argv[2])
with zipfile.ZipFile(zp, "w", compression=zipfile.ZIP_DEFLATED) as zf:
    for p in sorted((app / "title" / "PPSA94700").rglob("*")):
        if p.is_file():
            zf.write(p, p.relative_to(app).as_posix())
    zf.write(app / "launch-PPSA94700.elf", "launch-PPSA94700.elf")
PY
bash "$VERIFIER" --app-dir "$APP" --verify-zip "$TMP/test.zip" --skip-exporter-sha >/dev/null
echo "  [PASS] valid ZIP archive verified (paths + 0755 modes + CRC)"

# 2. Negative: non-executable eboot.bin
make_valid_fixture
chmod 644 "$T/eboot.bin"
expect_fail "non-executable eboot.bin" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 3. Negative: unexpected nested PPSA94700/PPSA94700/
make_valid_fixture
mkdir -p "$T/PPSA94700"
expect_fail "nested PPSA94700 directory" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 4. Negative: temporary/build file inside title dir
make_valid_fixture
printf 'temp' > "$T/eboot.bin.part"
expect_fail "temporary .part file" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 5. Negative: wrong contentId in param.json
make_valid_fixture
python3 -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["contentId"]="UP9000-PPSA99575_00-WRONGCONTENTID01"; json.dump(d,open(p,"w"))' "$T/sce_sys/param.json"
expect_fail "wrong contentId" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 6. Negative: missing pic1.dds
make_valid_fixture
rm "$T/sce_sys/pic1.dds"
expect_fail "missing pic1.dds" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 7. Negative: missing launch-PPSA94700.elf
make_valid_fixture
rm "$APP/launch-PPSA94700.elf"
expect_fail "missing launch-PPSA94700.elf" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

# 8. Negative: exporter SHA-256 mismatch when not skipped
make_valid_fixture
expect_fail "ps5-exporter.elf SHA-256 mismatch" bash "$VERIFIER" --app-dir "$APP"

# 9. Negative: param.json contentVersion does not match ORBIT_VERSION
make_valid_fixture
python3 -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["contentVersion"]="01.002.001"; json.dump(d,open(p,"w"))' "$T/sce_sys/param.json"
expect_fail "mismatched contentVersion" bash "$VERIFIER" --app-dir "$APP" --skip-exporter-sha

echo "All 9 verify-orbit-artifact.sh self-tests passed!"
