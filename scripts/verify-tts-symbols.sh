#!/usr/bin/env bash
# ORBIT Phase 2.7E — Fail-closed symbol isolation guard for liborbit_flite_isolated.a.
#
# Verifies that the localized CMU Flite static archive:
#   1. Exports ONLY approved Flite C API entry points:
#      ^_?(flite_|delete_wave$|register_cmu_us_|unregister_cmu_us_)
#   2. Exports NO forbidden namespaces (ggml_*, llama_*, mtmd_*, stbi_*, whisper_*, cst_*).
#   3. Has ZERO duplicate global defined symbols against existing archives when --check-dir given.
#
# Usage:
#   scripts/verify-tts-symbols.sh --tts-lib PATH [--check-dir DIR] [--nm TOOL]
set -euo pipefail
export LC_ALL=C

tts_lib=""
check_dir=""
nm_tool=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --tts-lib)
            tts_lib="${2:-}"
            shift 2
            ;;
        --check-dir)
            check_dir="${2:-}"
            shift 2
            ;;
        --nm)
            nm_tool="${2:-}"
            shift 2
            ;;
        -h|--help)
            sed -n '2,12p' "$0"
            exit 0
            ;;
        *)
            echo "verify-tts-symbols: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [ -z "$tts_lib" ]; then
    echo "verify-tts-symbols: --tts-lib PATH is required" >&2
    exit 2
fi
if [ ! -f "$tts_lib" ]; then
    echo "verify-tts-symbols: archive not found: $tts_lib" >&2
    exit 2
fi

if [ -z "$nm_tool" ]; then
    if command -v llvm-nm >/dev/null 2>&1; then
        nm_tool="llvm-nm"
    elif command -v nm >/dev/null 2>&1; then
        nm_tool="nm"
    else
        echo "verify-tts-symbols: neither llvm-nm nor nm found in PATH" >&2
        exit 2
    fi
fi

tmp_dir="$(mktemp -d)"
trap 'rm -rf -- "$tmp_dir"' EXIT

extract_global_syms() {
    "$nm_tool" --defined-only -g "$@" 2>/dev/null \
        | awk 'NF >= 3 && $2 ~ /^[A-Za-z]$/ { print $3 }' \
        | sort -u
}

extract_global_syms "$tts_lib" > "$tmp_dir/tts_syms.txt"

if [ ! -s "$tmp_dir/tts_syms.txt" ]; then
    echo "verify-tts-symbols: FAIL — no global defined symbols found in $tts_lib" >&2
    exit 1
fi

allowed_re='^_?(flite_|delete_wave$|register_cmu_us_|unregister_cmu_us_)'
grep -Ev "$allowed_re" "$tmp_dir/tts_syms.txt" > "$tmp_dir/leaked_syms.txt" || true
if [ -s "$tmp_dir/leaked_syms.txt" ]; then
    echo "verify-tts-symbols: FAIL — unapproved global symbols leaked from $tts_lib:" >&2
    head -n 50 "$tmp_dir/leaked_syms.txt" >&2
    exit 1
fi

grep -E '^_?(ggml|llama|mtmd|stbi|whisper|cst)_' "$tmp_dir/tts_syms.txt" > "$tmp_dir/forbidden_syms.txt" || true
if [ -s "$tmp_dir/forbidden_syms.txt" ]; then
    echo "verify-tts-symbols: FAIL — forbidden internal symbols exported by $tts_lib:" >&2
    head -n 50 "$tmp_dir/forbidden_syms.txt" >&2
    exit 1
fi

if [ -n "$check_dir" ]; then
    if [ ! -d "$check_dir" ]; then
        echo "verify-tts-symbols: --check-dir not found: $check_dir" >&2
        exit 2
    fi
    mapfile -t other_libs < <(find "$check_dir" -type f -name '*.a' | sort)
    if [ "${#other_libs[@]}" -eq 0 ]; then
        echo "verify-tts-symbols: FAIL — no .a archives found under $check_dir" >&2
        exit 1
    fi
    extract_global_syms "${other_libs[@]}" > "$tmp_dir/other_syms.txt"
    comm -12 "$tmp_dir/tts_syms.txt" "$tmp_dir/other_syms.txt" > "$tmp_dir/dups.txt"
    if [ -s "$tmp_dir/dups.txt" ]; then
        echo "verify-tts-symbols: FAIL — duplicate global symbols vs archives in $check_dir:" >&2
        head -n 50 "$tmp_dir/dups.txt" >&2
        exit 1
    fi
fi

sym_count="$(wc -l < "$tmp_dir/tts_syms.txt" | tr -d ' ')"
echo "verify-tts-symbols: PASS ($sym_count isolated Flite global symbols in $tts_lib)"
