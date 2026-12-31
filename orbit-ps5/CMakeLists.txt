cmake_minimum_required(VERSION 3.16)
project(orbit_ps5 VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ORBIT_ENABLE_SQLITE "Enable SQLite3 persistent memory backend" OFF)
option(ORBIT_BUILD_TESTS "Build portable unit test suite" ON)
option(ORBIT_BUILD_CLI "Build interactive host CLI harness" ON)
option(ORBIT_BUILD_PS5_STUB "Compile PS5 entry stub (no invented SDK headers)" OFF)

set(ORBIT_CORE_SOURCES
    src/core/json_min.cpp
    src/core/personality.cpp
    src/core/config_store.cpp
    src/core/memory_store.cpp
    src/core/memory_store_v2.cpp
    src/core/memory_retriever.cpp
    src/core/memory_context.cpp
    src/core/episodic_consolidator.cpp
    src/core/game_notes.cpp
    src/core/knowledge_store.cpp
    src/core/knowledge_retriever.cpp
    src/core/knowledge_importer.cpp
    src/core/knowledge_context.cpp
    src/core/conversation_manager.cpp
    src/core/resource_manager.cpp
    src/core/visual_input.cpp
    src/core/lan_frame_ingest.cpp
    src/core/inference_scheduler.cpp
    src/core/observation_controller.cpp
    src/core/voice_core.cpp
    src/core/pcm_resampler.cpp
    src/core/whisper_transcriber.cpp
    src/core/tts_engine.cpp
    src/core/voice_ui_controller.cpp
    src/providers/posix_http_transport.cpp
    src/providers/openai_http_provider.cpp
    src/providers/multimodal_adapter.cpp
)

add_library(orbit_core STATIC ${ORBIT_CORE_SOURCES})
target_include_directories(orbit_core PUBLIC src)
target_compile_options(orbit_core PRIVATE -Wall -Wextra -Wpedantic)

if(ORBIT_ENABLE_SQLITE)
    find_package(SQLite3 REQUIRED)
    target_compile_definitions(orbit_core PUBLIC ORBIT_HAVE_SQLITE3)
    target_link_libraries(orbit_core PUBLIC SQLite::SQLite3)
endif()

if(ORBIT_BUILD_CLI)
    add_executable(orbit_cli src/app/main_cli.cpp)
    target_link_libraries(orbit_cli PRIVATE orbit_core)
endif()

if(ORBIT_BUILD_TESTS)
    find_package(Threads REQUIRED)
    enable_testing()
    add_executable(orbit_tests tests/orbit_core_tests.cpp)
    target_link_libraries(orbit_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME orbit_core_tests COMMAND orbit_tests)
    add_executable(resource_manager_tests tests/resource_manager_tests.cpp)
    target_link_libraries(resource_manager_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME resource_manager_tests COMMAND resource_manager_tests)
    add_executable(visual_input_tests tests/visual_input_tests.cpp)
    target_link_libraries(visual_input_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME visual_input_tests COMMAND visual_input_tests)
    add_executable(observation_controller_tests tests/observation_controller_tests.cpp)
    target_link_libraries(observation_controller_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME observation_controller_tests COMMAND observation_controller_tests)
    add_executable(multimodal_adapter_tests tests/multimodal_adapter_tests.cpp)
    target_link_libraries(multimodal_adapter_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME multimodal_adapter_tests COMMAND multimodal_adapter_tests)
    add_executable(knowledge_store_tests tests/knowledge_store_tests.cpp)
    target_link_libraries(knowledge_store_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME knowledge_store_tests COMMAND knowledge_store_tests)
    add_executable(knowledge_retriever_tests tests/knowledge_retriever_tests.cpp)
    target_link_libraries(knowledge_retriever_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME knowledge_retriever_tests COMMAND knowledge_retriever_tests)
    add_executable(knowledge_importer_tests tests/knowledge_importer_tests.cpp)
    target_link_libraries(knowledge_importer_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME knowledge_importer_tests COMMAND knowledge_importer_tests)
    add_executable(knowledge_inference_integration_tests tests/knowledge_inference_integration_tests.cpp)
    target_link_libraries(knowledge_inference_integration_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME knowledge_inference_integration_tests COMMAND knowledge_inference_integration_tests)
    add_executable(memory_store_v2_tests tests/memory_store_v2_tests.cpp)
    target_link_libraries(memory_store_v2_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME memory_store_v2_tests COMMAND memory_store_v2_tests)
    add_executable(memory_retrieval_tests tests/memory_retrieval_tests.cpp)
    target_link_libraries(memory_retrieval_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME memory_retrieval_tests COMMAND memory_retrieval_tests)
    add_executable(episodic_consolidation_tests tests/episodic_consolidation_tests.cpp)
    target_link_libraries(episodic_consolidation_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME episodic_consolidation_tests COMMAND episodic_consolidation_tests)
    add_executable(voice_core_tests tests/voice_core_tests.cpp)
    target_link_libraries(voice_core_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME voice_core_tests COMMAND voice_core_tests)
    add_executable(stt_tests tests/stt_tests.cpp)
    target_link_libraries(stt_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME stt_tests COMMAND stt_tests)
    add_executable(tts_tests tests/tts_tests.cpp)
    target_link_libraries(tts_tests PRIVATE orbit_core Threads::Threads)
    add_test(NAME tts_tests COMMAND tts_tests)
endif()

if(ORBIT_BUILD_PS5_STUB)
    add_executable(orbit_ps5_stub src/platform/ps5/ps5_entry_stub.cpp)
    target_link_libraries(orbit_ps5_stub PRIVATE orbit_core)
endif()
