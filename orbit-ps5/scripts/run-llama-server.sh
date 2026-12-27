#!/usr/bin/env bash
# Starts a local llama-server (from llama.cpp baseline b12602 / d2bceda3d)
# exposing an OpenAI-compatible HTTP API for ORBIT's desktop prototype.
#
# Usage:
#   ./orbit-ps5/scripts/run-llama-server.sh /path/to/Qwen3.5-0.8B-Q4_K_M.gguf
#
# Optional environment overrides:
#   LLAMA_SERVER_BIN  Path to llama-server binary (default: llama-server on PATH)
#   LLAMA_HOST        Bind address (default: 127.0.0.1)
#   LLAMA_PORT        Bind port (default: 8080)
#   LLAMA_CTX         Context size (default: 4096)
#   LLAMA_THREADS     CPU threads (default: host core count)
#   LLAMA_NGL         GPU layers offloaded (default: 0 for portable CPU mode)
#   LLAMA_REASONING   Thinking mode: off | auto | on (default: off for concise replies)
#   ORBIT_API_KEY     Optional Bearer API key passed to --api-key
set -euo pipefail

MODEL_PATH="${1:-${MODEL_PATH:-}}"
if [[ -z "${MODEL_PATH}" ]]; then
  echo "Usage: $0 <path-to-model.gguf>" >&2
  exit 2
fi
if [[ ! -f "${MODEL_PATH}" ]]; then
  echo "Model file not found: ${MODEL_PATH}" >&2
  exit 2
fi

SERVER_BIN="${LLAMA_SERVER_BIN:-llama-server}"
HOST="${LLAMA_HOST:-127.0.0.1}"
PORT="${LLAMA_PORT:-8080}"
CTX="${LLAMA_CTX:-4096}"
THREADS="${LLAMA_THREADS:-$(nproc 2>/dev/null || echo 2)}"
NGL="${LLAMA_NGL:-0}"
REASONING="${LLAMA_REASONING:-off}"

args=(
  -m "${MODEL_PATH}"
  --host "${HOST}"
  --port "${PORT}"
  -c "${CTX}"
  -t "${THREADS}"
  -ngl "${NGL}"
  --reasoning "${REASONING}"
)

if [[ -n "${ORBIT_API_KEY:-}" ]]; then
  args+=(--api-key "${ORBIT_API_KEY}")
fi

echo "Starting llama-server on http://${HOST}:${PORT} (ctx=${CTX}, threads=${THREADS}, ngl=${NGL}, reasoning=${REASONING})"
exec "${SERVER_BIN}" "${args[@]}"
