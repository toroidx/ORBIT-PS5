#!/usr/bin/env bash
# Compiles and runs the host integration test for ORBIT's unified PS5 OrbitApp
# shell and Ps5PlatformBridge against the portable orbit-ps5 C++17 core.
set -euo pipefail

REPO_ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
ORBIT_CORE="$REPO_ROOT/orbit-ps5"
PS5_APP="$REPO_ROOT/source/ps5lm/PS5LM-main/ps5/app"
OUT_DIR="$ORBIT_CORE/build"
BIN="$OUT_DIR/orbit_app_ps5_host_test"

mkdir -p "$OUT_DIR"

CXX="${CXX:-g++}"
"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/orbit_app_ps5_host_test.cpp" \
  -o "$BIN"

UI_BIN="$OUT_DIR/orbit_ui_host_test"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/orbit_ui_host_test.cpp" \
  -o "$UI_BIN"

RM_BIN="$OUT_DIR/resource_manager_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/tests/resource_manager_tests.cpp" \
  -o "$RM_BIN"

VI_BIN="$OUT_DIR/visual_input_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/visual_input_tests.cpp" \
  -o "$VI_BIN"

OBS_BIN="$OUT_DIR/observation_controller_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/observation_controller_tests.cpp" \
  -o "$OBS_BIN"

MM_BIN="$OUT_DIR/multimodal_adapter_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/multimodal_adapter_tests.cpp" \
  -o "$MM_BIN"

KB_BIN="$OUT_DIR/knowledge_store_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/tests/knowledge_store_tests.cpp" \
  -o "$KB_BIN"

KR_BIN="$OUT_DIR/knowledge_retriever_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/tests/knowledge_retriever_tests.cpp" \
  -o "$KR_BIN"

KI_BIN="$OUT_DIR/knowledge_importer_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/tests/knowledge_importer_tests.cpp" \
  -o "$KI_BIN"

KE_BIN="$OUT_DIR/knowledge_inference_integration_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/knowledge_inference_integration_tests.cpp" \
  -o "$KE_BIN"

GL_BIN="$OUT_DIR/game_library_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/game_library_tests.cpp" \
  -o "$GL_BIN"

# Match dashboard.cpp's C++20 compilation mode for headers it includes.
printf '#include "orbit_ui_state.hpp"\n#include "core/pcm_resampler.hpp"\n#include "core/whisper_transcriber.hpp"\n#include "core/tts_engine.hpp"\n#include "core/voice_ui_controller.hpp"\n' | "$CXX" -std=c++20 -fsyntax-only -Wall -Wextra -Wpedantic \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  -x c++ -

MV2_BIN="$OUT_DIR/memory_store_v2_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/tests/memory_store_v2_tests.cpp" \
  -o "$MV2_BIN"

MR_BIN="$OUT_DIR/memory_retrieval_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/memory_retrieval_tests.cpp" \
  -o "$MR_BIN"

MC_BIN="$OUT_DIR/memory_cutover_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/memory_cutover_tests.cpp" \
  -o "$MC_BIN"

EP_BIN="$OUT_DIR/episodic_lifecycle_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/episodic_lifecycle_tests.cpp" \
  -o "$EP_BIN"

EC_BIN="$OUT_DIR/episodic_consolidation_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$ORBIT_CORE/tests/episodic_consolidation_tests.cpp" \
  -o "$EC_BIN"

MUI_BIN="$OUT_DIR/memory_ui_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/memory_ui_tests.cpp" \
  -o "$MUI_BIN"

UI26E_BIN="$OUT_DIR/phase_2_6e_ui_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/tests/phase_2_6e_ui_tests.cpp" \
  -o "$UI26E_BIN"

AP_BIN="$OUT_DIR/audio_probe_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$PS5_APP/audio_probe.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$ORBIT_CORE/tests/audio_probe_tests.cpp" \
  -o "$AP_BIN"

VC_BIN="$OUT_DIR/voice_core_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/tests/voice_core_tests.cpp" \
  -o "$VC_BIN"

STT_BIN="$OUT_DIR/stt_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/tests/stt_tests.cpp" \
  -o "$STT_BIN"

TTS_BIN="$OUT_DIR/tts_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/tests/tts_tests.cpp" \
  -o "$TTS_BIN"

VUI_BIN="$OUT_DIR/voice_ui_tests"

"$CXX" -std=c++17 -O2 -Wall -Wextra -Wpedantic -Werror -pthread \
  -I"$ORBIT_CORE/src" \
  -I"$PS5_APP" \
  "$ORBIT_CORE/src/core/json_min.cpp" \
  "$ORBIT_CORE/src/core/personality.cpp" \
  "$ORBIT_CORE/src/core/config_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store.cpp" \
  "$ORBIT_CORE/src/core/memory_store_v2.cpp" \
  "$ORBIT_CORE/src/core/memory_retriever.cpp" \
  "$ORBIT_CORE/src/core/memory_context.cpp" \
  "$ORBIT_CORE/src/core/episodic_consolidator.cpp" \
  "$ORBIT_CORE/src/core/game_notes.cpp" \
  "$ORBIT_CORE/src/core/knowledge_store.cpp" \
  "$ORBIT_CORE/src/core/knowledge_retriever.cpp" \
  "$ORBIT_CORE/src/core/knowledge_importer.cpp" \
  "$ORBIT_CORE/src/core/knowledge_context.cpp" \
  "$ORBIT_CORE/src/core/conversation_manager.cpp" \
  "$ORBIT_CORE/src/core/resource_manager.cpp" \
  "$ORBIT_CORE/src/core/visual_input.cpp" \
  "$ORBIT_CORE/src/core/lan_frame_ingest.cpp" \
  "$ORBIT_CORE/src/core/inference_scheduler.cpp" \
  "$ORBIT_CORE/src/core/observation_controller.cpp" \
  "$ORBIT_CORE/src/core/voice_core.cpp" \
  "$ORBIT_CORE/src/core/pcm_resampler.cpp" \
  "$ORBIT_CORE/src/core/whisper_transcriber.cpp" \
  "$ORBIT_CORE/src/core/tts_engine.cpp" \
  "$ORBIT_CORE/src/core/voice_ui_controller.cpp" \
  "$ORBIT_CORE/src/providers/posix_http_transport.cpp" \
  "$ORBIT_CORE/src/providers/openai_http_provider.cpp" \
  "$ORBIT_CORE/src/providers/multimodal_adapter.cpp" \
  "$PS5_APP/orbit_ps5_adapter.cpp" \
  "$PS5_APP/orbit_app.cpp" \
  "$ORBIT_CORE/tests/voice_ui_tests.cpp" \
  -o "$VUI_BIN"

"$BIN"
"$UI_BIN"
"$RM_BIN"
"$VI_BIN"
"$OBS_BIN"
"$MM_BIN"
"$KB_BIN"
"$KR_BIN"
"$KI_BIN"
"$KE_BIN"
"$GL_BIN"
"$MV2_BIN"
"$MR_BIN"
"$MC_BIN"
"$EP_BIN"
"$EC_BIN"
"$MUI_BIN"
"$UI26E_BIN"
"$AP_BIN"
"$VC_BIN"
"$STT_BIN"
"$TTS_BIN"
"$VUI_BIN"
bash "$REPO_ROOT/scripts/test-version-consistency.sh"
