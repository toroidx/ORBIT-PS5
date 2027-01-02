#!/usr/bin/env bash
# Compiles and runs the host integration tests for ORBIT's unified PS5 OrbitApp
# shell, Ps5PlatformBridge, and portable orbit-ps5 C++17 core.
#
# Shared object files are compiled once in parallel into orbit-ps5/build/host_objs/
# to avoid recompiling the full core ~15x sequentially in CI.
set -euo pipefail

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
ORBIT_CORE="$REPO_ROOT/orbit-ps5"
PS5_APP="$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app"
OUT_DIR="$ORBIT_CORE/build"
OBJ_DIR="$OUT_DIR/host_objs"
CXX="${CXX:-g++}"
JOBS="${JOBS:-$(command -v nproc >/dev/null 2>&1 && nproc || echo 2)}"

mkdir -p "$OUT_DIR" "$OBJ_DIR"

COMMON_FLAGS=(-std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread -I"$ORBIT_CORE/src" -I"$PS5_APP")

CORE_SRCS=(
  "$ORBIT_CORE/src/core/json_min.cpp"
  "$ORBIT_CORE/src/core/personality.cpp"
  "$ORBIT_CORE/src/core/config_store.cpp"
  "$ORBIT_CORE/src/core/memory_store.cpp"
  "$ORBIT_CORE/src/core/memory_store_v2.cpp"
  "$ORBIT_CORE/src/core/memory_retriever.cpp"
  "$ORBIT_CORE/src/core/memory_context.cpp"
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp"
  "$ORBIT_CORE/src/core/game_notes.cpp"
  "$ORBIT_CORE/src/core/knowledge_store.cpp"
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp"
  "$ORBIT_CORE/src/core/knowledge_importer.cpp"
  "$ORBIT_CORE/src/core/knowledge_context.cpp"
  "$ORBIT_CORE/src/core/conversation_manager.cpp"
  "$ORBIT_CORE/src/core/resource_manager.cpp"
  "$ORBIT_CORE/src/core/visual_input.cpp"
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp"
  "$ORBIT_CORE/src/core/inference_scheduler.cpp"
  "$ORBIT_CORE/src/core/observation_controller.cpp"
  "$ORBIT_CORE/src/core/voice_core.cpp"
  "$ORBIT_CORE/src/core/pcm_resampler.cpp"
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp"
  "$ORBIT_CORE/src/core/tts_engine.cpp"
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp"
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp"
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp"
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp"
)

APP_SRCS=(
  "$PS5_APP/orbit_ps5_adapter.cpp"
  "$PS5_APP/orbit_app.cpp"
  "$PS5_APP/audio_probe.cpp"
)

obj_for() {
  local src="$1"
  local rel="${src#"$REPO_ROOT"/}"
  echo "$OBJ_DIR/${rel//\//_}.o"
}

echo "[host-tests] Compiling ${#CORE_SRCS[@]} core + ${#APP_SRCS[@]} app objects once (-j$JOBS)..."
pids=()
compile_one() {
  local src="$1"
  local out_o="$2"
  "$CXX" "${COMMON_FLAGS[@]}" -c "$src" -o "$out_o" &
  pids+=("$!")
  if (( ${#pids[@]} >= JOBS )); then
    wait "${pids[0]}"
    pids=("${pids[@]:1}")
  fi
}

CORE_OBJS=()
for s in "${CORE_SRCS[@]}"; do
  o="$(obj_for "$s")"
  CORE_OBJS+=("$o")
  compile_one "$s" "$o"
done

for s in "${APP_SRCS[@]}"; do
  compile_one "$s" "$(obj_for "$s")"
done
for pid in "${pids[@]}"; do wait "$pid"; done

ADAPTER_OBJ="$(obj_for "$PS5_APP/orbit_ps5_adapter.cpp")"
APP_OBJ="$(obj_for "$PS5_APP/orbit_app.cpp")"
AUDIO_PROBE_OBJ="$(obj_for "$PS5_APP/audio_probe.cpp")"
RM_OBJ="$(obj_for "$ORBIT_CORE/src/core/resource_manager.cpp")"
JSON_OBJ="$(obj_for "$ORBIT_CORE/src/core/json_min.cpp")"
KS_OBJ="$(obj_for "$ORBIT_CORE/src/core/knowledge_store.cpp")"
KR_OBJ="$(obj_for "$ORBIT_CORE/src/core/knowledge_retriever.cpp")"
KI_OBJ="$(obj_for "$ORBIT_CORE/src/core/knowledge_importer.cpp")"
MV2_OBJ="$(obj_for "$ORBIT_CORE/src/core/memory_store_v2.cpp")"
VC_OBJ="$(obj_for "$ORBIT_CORE/src/core/voice_core.cpp")"
RESAMP_OBJ="$(obj_for "$ORBIT_CORE/src/core/pcm_resampler.cpp")"
WHISPER_OBJ="$(obj_for "$ORBIT_CORE/src/core/whisper_transcriber.cpp")"
TTS_OBJ="$(obj_for "$ORBIT_CORE/src/core/tts_engine.cpp")"

# Match dashboard.cpp's C++20 compilation mode for headers it includes.
echo "[host-tests] C++20 syntax check on dashboard-included headers..."
printf '#include "orbit_ui_state.hpp"\n#include "core/pcm_resampler.hpp"\n#include "core/whisper_transcriber.hpp"\n#include "core/tts_engine.hpp"\n#include "core/voice_ui_controller.hpp"\n' | \
  "$CXX" -std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic \
    -I"$ORBIT_CORE/src" \
    -I"$PS5_APP" \
    -x c++ -

link_and_run() {
  local name="$1"
  local test_src="$2"
  shift 2
  local bin="$OUT_DIR/$name"
  echo "[host-tests] Linking $name..."
  "$CXX" "${COMMON_FLAGS[@]}" "$@" "$test_src" -o "$bin"
  echo "[host-tests] Running $name..."
  "$bin"
}

link_and_run orbit_app_ps5_host_test             "$ORBIT_CORE/tests/orbit_app_ps5_host_test.cpp"             "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run orbit_ui_host_test                  "$ORBIT_CORE/tests/orbit_ui_host_test.cpp"                  "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run resource_manager_tests              "$ORBIT_CORE/tests/resource_manager_tests.cpp"              "$RM_OBJ"
link_and_run visual_input_tests                  "$ORBIT_CORE/tests/visual_input_tests.cpp"                  "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run observation_controller_tests        "$ORBIT_CORE/tests/observation_controller_tests.cpp"        "${CORE_OBJS[@]}"
link_and_run multimodal_adapter_tests            "$ORBIT_CORE/tests/multimodal_adapter_tests.cpp"            "${CORE_OBJS[@]}"
link_and_run knowledge_store_tests               "$ORBIT_CORE/tests/knowledge_store_tests.cpp"               "$JSON_OBJ" "$RM_OBJ" "$KS_OBJ"
link_and_run knowledge_retriever_tests           "$ORBIT_CORE/tests/knowledge_retriever_tests.cpp"           "$JSON_OBJ" "$RM_OBJ" "$KS_OBJ" "$KR_OBJ"
link_and_run knowledge_importer_tests            "$ORBIT_CORE/tests/knowledge_importer_tests.cpp"            "$JSON_OBJ" "$RM_OBJ" "$KS_OBJ" "$KR_OBJ" "$KI_OBJ"
link_and_run knowledge_inference_integration_tests "$ORBIT_CORE/tests/knowledge_inference_integration_tests.cpp" "${CORE_OBJS[@]}"
link_and_run game_library_tests                  "$ORBIT_CORE/tests/game_library_tests.cpp"                  "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run memory_store_v2_tests               "$ORBIT_CORE/tests/memory_store_v2_tests.cpp"               "$JSON_OBJ" "$RM_OBJ" "$KS_OBJ" "$MV2_OBJ"
link_and_run memory_retrieval_tests              "$ORBIT_CORE/tests/memory_retrieval_tests.cpp"              "${CORE_OBJS[@]}"
link_and_run memory_cutover_tests                "$ORBIT_CORE/tests/memory_cutover_tests.cpp"                "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run episodic_lifecycle_tests            "$ORBIT_CORE/tests/episodic_lifecycle_tests.cpp"            "${CORE_OBJS[@]}"
link_and_run episodic_consolidation_tests        "$ORBIT_CORE/tests/episodic_consolidation_tests.cpp"        "${CORE_OBJS[@]}"
link_and_run memory_ui_tests                     "$ORBIT_CORE/tests/memory_ui_tests.cpp"                     "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run phase_2_6e_ui_tests                 "$ORBIT_CORE/tests/phase_2_6e_ui_tests.cpp"
link_and_run audio_probe_tests                   "$ORBIT_CORE/tests/audio_probe_tests.cpp"                   "$AUDIO_PROBE_OBJ" "$ADAPTER_OBJ"
link_and_run voice_core_tests                    "$ORBIT_CORE/tests/voice_core_tests.cpp"                    "$RM_OBJ" "$VC_OBJ"
link_and_run stt_tests                           "$ORBIT_CORE/tests/stt_tests.cpp"                           "$RM_OBJ" "$VC_OBJ" "$RESAMP_OBJ" "$WHISPER_OBJ"
link_and_run tts_tests                           "$ORBIT_CORE/tests/tts_tests.cpp"                           "$RM_OBJ" "$VC_OBJ" "$RESAMP_OBJ" "$TTS_OBJ"
link_and_run voice_ui_tests                      "$ORBIT_CORE/tests/voice_ui_tests.cpp"                      "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"
link_and_run android_api_stage3_tests            "$ORBIT_CORE/tests/android_api_stage3_tests.cpp"            "${CORE_OBJS[@]}"
link_and_run stage4_runtime_integration_tests      "$ORBIT_CORE/tests/stage4_runtime_integration_tests.cpp"      "${CORE_OBJS[@]}" "$ADAPTER_OBJ" "$APP_OBJ"

bash "$REPO_ROOT/scripts/test-version-consistency.sh"
