#!/usr/bin/env bash
# ORBIT Phase 2.7D — Fail-closed symbol isolation guard for liborbit_whisper_isolated.a.
#
# Verifies that the localized whisper.cpp static archive:
#   1. Exports ONLY ^_?whisper_ global defined symbols (no leaked ggml_*/llama_*/mtmd_*/stbi_*).
#   2. Has ZERO duplicate global defined symbols against llama.cpp archives (when --llama-dir given).
#
# Usage:
#   scripts/verify-whisper-symbols.sh --whisper-lib PATH [--llama-dir DIR] [--nm TOOL]
set -euo pipefail
export LC_ALL=C

whisper_lib=""
llama_dir=""
nm_tool=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --whisper-lib)
            whisper_lib="${2:-}"
            shift 2
            ;;
        --llama-dir)
            llama_dir="${2:-}"
            shift 2
            ;;
        --nm)
            nm_tool="${2:-}"
            shift 2
            ;;
        -h|--help)
            sed -n '2,10p' "$0"
            exit 0
            ;;
        *)
            echo "verify-whisper-symbols: unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [ -z "$whisper_lib" ]; then
    echo "verify-whisper-symbols: --whisper-lib PATH is required" >&2
    exit 2
fi
if [ ! -f "$whisper_lib" ]; then
    echo "verify-whisper-symbols: archive not found: $whisper_lib" >&2
    exit 2
fi

if [ -z "$nm_tool" ]; then
    if command -v llvm-nm >/dev/null 2>&1; then
        nm_tool="llvm-nm"
    elif command -v nm >/dev/null 2>&1; then
        nm_tool="nm"
    else
        echo "verify-whisper-symbols: neither llvm-nm nor nm found in PATH" >&2
        exit 2
    fi
fi

tmp_dir="$(mktemp -d)"
trap 'rm -rf -- "$tmp_dir"' EXIT

# Extract unique defined global symbol names (columns vary slightly between nm and llvm-nm).
extract_global_syms() {
    "$nm_tool" --defined-only -g "$@" 2>/dev/null \
        | awk 'NF >= 3 && $2 ~ /^[A-Za-z]$/ { print $3 }' \
        | sort -u
}

extract_global_syms "$whisper_lib" > "$tmp_dir/whisper_syms.txt"

if [ ! -s "$tmp_dir/whisper_syms.txt" ]; then
    echo "verify-whisper-symbols: FAIL — no global defined symbols found in $whisper_lib" >&2
    exit 1
fi

# Strictly require ONLY whisper_* C API symbols to remain globally exported.
grep -Ev '^_?whisper_' "$tmp_dir/whisper_syms.txt" > "$tmp_dir/leaked_syms.txt" || true
if [ -s "$tmp_dir/leaked_syms.txt" ]; then
    echo "verify-whisper-symbols: FAIL — non-whisper global symbols leaked from $whisper_lib:" >&2
    head -n 50 "$tmp_dir/leaked_syms.txt" >&2
    exit 1
fi

# Explicit defense-in-depth check for forbidden namespaces (ggml, llama, mtmd, stbi).
grep -E '^_?(ggml|llama|mtmd|stbi)_' "$tmp_dir/whisper_syms.txt" > "$tmp_dir/forbidden_syms.txt" || true
if [ -s "$tmp_dir/forbidden_syms.txt" ]; then
    echo "verify-whisper-symbols: FAIL — forbidden symbols exported by $whisper_lib:" >&2
    head -n 50 "$tmp_dir/forbidden_syms.txt" >&2
    exit 1
fi

if [ -n "$llama_dir" ]; then
    if [ ! -d "$llama_dir" ]; then
        echo "verify-whisper-symbols: --llama-dir not found: $llama_dir" >&2
        exit 2
    fi
    mapfile -t llama_libs < <(find "$llama_dir" -type f -name '*.a' | sort)
    if [ "${#llama_libs[@]}" -eq 0 ]; then
        echo "verify-whisper-symbols: FAIL — no .a archives found under $llama_dir" >&2
        exit 1
    fi
    extract_global_syms "${llama_libs[@]}" > "$tmp_dir/llama_syms.txt"
    comm -12 "$tmp_dir/whisper_syms.txt" "$tmp_dir/llama_syms.txt" > "$tmp_dir/dups.txt"
    if [ -s "$tmp_dir/dups.txt" ]; then
        echo "verify-whisper-symbols: FAIL — duplicate global symbols vs llama.cpp archives:" >&2
        head -n 50 "$tmp_dir/dups.txt" >&2
        exit 1
    fi
fi

sym_count="$(wc -l < "$tmp_dir/whisper_syms.txt" | tr -d ' ')"
echo "verify-whisper-symbols: PASS ($sym_count isolated whisper_* global symbols in $whisper_lib)"
