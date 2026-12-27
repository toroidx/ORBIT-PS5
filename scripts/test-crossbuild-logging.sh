#!/usr/bin/env bash
# Regression tests for ORBIT-PS5 cross-build shell logging & exit-code behavior
# (guards against Run 52107006297: missing logs/ dir wiped by actions/checkout
# caused tee to exit 1 after setup-ps5-deps.sh printed its completion message).
set -euo pipefail
export LC_ALL=C

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "=== ORBIT-PS5 Cross-Build Logging & Exit-Code Regression Tests ==="

# 1. Verify scripts parse cleanly.
bash -n "$REPO_ROOT/scripts/setup-ps5-deps.sh"
bash -n "$REPO_ROOT/scripts/build-orbit-ps5.sh"
echo "[PASS] bash -n on setup-ps5-deps.sh and build-orbit-ps5.sh"

# 2. Reproduce original Run 52107006297 failure mode (missing logs/ + tee + pipefail).
set +e
repro_out="$(
    cd "$TMP_DIR"
    set -o pipefail
    { bash -c 'echo "=== ORBIT-PS5 dependency build complete ==="' 2>&1 | tee missing_logs/setup-shared-deps.log; } 2>&1
)"
repro_rc=$?
set -e
[[ "$repro_rc" -eq 1 ]] || { echo "[FAIL] expected repro exit=1, got $repro_rc" >&2; exit 1; }
grep -q "=== ORBIT-PS5 dependency build complete ===" <<<"$repro_out" || {
    echo "[FAIL] repro did not print completion message" >&2; exit 1;
}
grep -q "No such file or directory" <<<"$repro_out" || {
    echo "[FAIL] repro did not report missing log directory" >&2; exit 1;
}
echo "[PASS] reproduced Run 52107006297 (completion line printed, tee exited 1)"

# Helper matching workflow PIPESTATUS diagnostic pattern.
run_logged() {
    local step="$1" logfile="$2"
    shift 2
    set -euo pipefail
    mkdir -p "$(dirname "$logfile")"
    set +e
    "$@" 2>&1 | tee "$logfile"
    local pipe_rc=("${PIPESTATUS[@]}")
    set -e
    echo "[diag] step='$step' cmd_exit=${pipe_rc[0]} tee_exit=${pipe_rc[1]}"
    if [[ "${pipe_rc[0]}" -ne 0 ]]; then
        return "${pipe_rc[0]}"
    fi
    if [[ "${pipe_rc[1]}" -ne 0 ]]; then
        return "${pipe_rc[1]}"
    fi
}

# 3. Normal success writes log and exits 0.
mkdir -p "$TMP_DIR/ok"
ok_out="$(run_logged "ok-step" "$TMP_DIR/ok/logs/test.log" bash -c 'echo "hello-ok"')"
[[ -f "$TMP_DIR/ok/logs/test.log" ]] || { echo "[FAIL] log file not created" >&2; exit 1; }
grep -q "cmd_exit=0 tee_exit=0" <<<"$ok_out" || { echo "[FAIL] missing cmd_exit=0 tee_exit=0" >&2; exit 1; }
echo "[PASS] fixed pattern creates logs/ and exits 0 when command and tee succeed"

# 4. Command failure preserves exact non-zero exit code (42).
set +e
cmd_fail_out="$(run_logged "cmd-fail" "$TMP_DIR/fail/logs/cmd.log" bash -c 'echo "boom"; exit 42')"
cmd_fail_rc=$?
set -e
[[ "$cmd_fail_rc" -eq 42 ]] || { echo "[FAIL] expected cmd_exit=42, got $cmd_fail_rc" >&2; exit 1; }
grep -q "cmd_exit=42 tee_exit=0" <<<"$cmd_fail_out" || { echo "[FAIL] missing cmd_exit=42 diag" >&2; exit 1; }
echo "[PASS] fixed pattern preserves real command exit code (42)"

# 5. tee failure preserves non-zero exit code (1) — never suppressed.
set +e
tee_fail_out="$(
    mkdir -p "$TMP_DIR/teefail/logs"
    mkdir -p "$TMP_DIR/teefail/logs/is-a-dir.log"
    run_logged "tee-fail" "$TMP_DIR/teefail/logs/is-a-dir.log" bash -c 'echo "cmd-ok"'
)"
tee_fail_rc=$?
set -e
[[ "$tee_fail_rc" -eq 1 ]] || { echo "[FAIL] expected tee_exit=1, got $tee_fail_rc" >&2; exit 1; }
grep -q "cmd_exit=0 tee_exit=1" <<<"$tee_fail_out" || { echo "[FAIL] missing tee_exit=1 diag" >&2; exit 1; }
echo "[PASS] fixed pattern propagates tee exit code (1) without suppressing"

# 6. ERR trap prints line, command, and exact exit status while preserving exit code.
set +e
trap_out="$(
    bash -c '
        set -Eeuo pipefail
        on_err() {
            local rc=$?
            echo "diag: ERROR command failed (exit $rc) at line ${BASH_LINENO[0]}: $BASH_COMMAND" >&2
        }
        trap on_err ERR
        f() { (exit 17); }
        f
    ' 2>&1
)"
trap_rc=$?
set -e
[[ "$trap_rc" -eq 17 ]] || { echo "[FAIL] expected ERR trap exit=17, got $trap_rc" >&2; exit 1; }
grep -q "ERROR command failed (exit 17) at line" <<<"$trap_out" || {
    echo "[FAIL] ERR trap did not emit line/exit diagnostics: $trap_out" >&2; exit 1;
}
echo "[PASS] ERR trap emits line, command, and exact exit code (17)"

# 7. Verify GitHub Actions workflow ordering and diagnostics invariants.
python3 - "$REPO_ROOT/.github/workflows/orbit-ps5-crossbuild.yml" <<'PY'
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text()
assert "\t" not in text, "workflow contains tab characters"

checkout_pos = text.index("uses: actions/checkout@", text.index("ps5-crossbuild:"))
before_checkout = text[text.index("ps5-crossbuild:"):checkout_pos]
assert "logs/" not in before_checkout, "ps5-crossbuild writes logs/ before actions/checkout!"

for step_log in (
    "logs/environment.txt",
    "logs/setup-shared-deps.log",
    "logs/target-a-stock-build.log",
    "logs/setup-orbit-deps.log",
    "logs/target-b-orbit-build.log",
    "logs/metadata-validation.txt",
):
    assert step_log in text, f"missing expected log path: {step_log}"
    pos = text.index(step_log)
    step_start = text.rfind("- name:", 0, pos)
    block = text[step_start:text.find("\n      - ", pos)]
    assert "mkdir -p logs" in block, f"step for {step_log} missing mkdir -p logs"
    if step_log != "logs/environment.txt":
        assert "PIPESTATUS" in block, f"step for {step_log} missing PIPESTATUS diagnostic"

print("[PASS] workflow invariants OK (no logs/ before checkout, mkdir -p logs + PIPESTATUS in all logged steps)")
PY

# 8. Verify foundation helper scripts & compiler wrappers are executable locally
#    and defensively restored by build-orbit-ps5.sh (guards against Run #2 exit 126).
for exec_file in \
    "$REPO_ROOT/source/ps5lm/PS5LM-main/scripts/apply-patches.sh" \
    "$REPO_ROOT/source/ps5lm/PS5LM-main/scripts/build-app.sh" \
    "$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app/ps5cc" \
    "$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app/ps5cxx"; do
    [[ -x "$exec_file" ]] || { echo "[FAIL] missing +x bit: $exec_file" >&2; exit 1; }
done
grep -q 'ps5/app/ps5cc' "$REPO_ROOT/scripts/build-orbit-ps5.sh" || { echo "[FAIL] build-orbit-ps5.sh missing ps5cc chmod guard" >&2; exit 1; }
grep -q 'ps5/app/ps5cxx' "$REPO_ROOT/scripts/build-orbit-ps5.sh" || { echo "[FAIL] build-orbit-ps5.sh missing ps5cxx chmod guard" >&2; exit 1; }
grep -q 'scripts/"\*\.sh' "$REPO_ROOT/scripts/build-orbit-ps5.sh" || { echo "[FAIL] build-orbit-ps5.sh missing scripts/*.sh chmod guard" >&2; exit 1; }
echo "[PASS] foundation executable mode bits and build-orbit-ps5.sh chmod guard OK"

echo "=== All cross-build logging regression tests passed ==="
