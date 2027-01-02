# ORBIT Native C/C++ Build Configuration
#
# Host build & tests (Linux / WSL2 / macOS):
#   make test
#   make cli
#   make SQLITE=1 test      (when libsqlite3-dev is installed)
#
# PS5 cross-compile (requires verified ps5-payload-sdk installed locally):
#   PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk make ps5-stub
#
# No jailbreak, exploit, or package installer logic is included.

CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Isrc
LDFLAGS ?=

ifeq ($(SQLITE),1)
  CXXFLAGS += -DORBIT_HAVE_SQLITE3
  LDFLAGS += -lsqlite3
endif

BUILD_DIR := build

CORE_SRCS := \
	src/core/json_min.cpp \
	src/core/personality.cpp \
	src/core/config_store.cpp \
	src/core/memory_store.cpp \
	src/core/memory_store_v2.cpp \
	src/core/memory_retriever.cpp \
	src/core/memory_context.cpp \
	src/core/episodic_consolidator.cpp \
	src/core/game_notes.cpp \
	src/core/knowledge_store.cpp \
	src/core/knowledge_retriever.cpp \
	src/core/knowledge_importer.cpp \
	src/core/knowledge_context.cpp \
	src/core/conversation_manager.cpp \
	src/core/resource_manager.cpp \
	src/core/visual_input.cpp \
	src/core/lan_frame_ingest.cpp \
	src/core/inference_scheduler.cpp \
	src/core/observation_controller.cpp \
	src/core/voice_core.cpp \
	src/core/pcm_resampler.cpp \
	src/core/whisper_transcriber.cpp \
	src/core/tts_engine.cpp \
	src/core/voice_ui_controller.cpp \
	src/providers/posix_http_transport.cpp \
	src/providers/openai_http_provider.cpp \
	src/providers/multimodal_adapter.cpp

CORE_OBJS := $(patsubst %.cpp,$(BUILD_DIR)/%.o,$(CORE_SRCS))

.PHONY: all cli test ps5-stub clean

all: cli test

$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

cli: $(CORE_OBJS) src/app/main_cli.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/app/main_cli.cpp -o $(BUILD_DIR)/orbit_cli $(LDFLAGS)

test: $(CORE_OBJS) tests/orbit_core_tests.cpp tests/resource_manager_tests.cpp tests/visual_input_tests.cpp tests/observation_controller_tests.cpp tests/multimodal_adapter_tests.cpp tests/knowledge_store_tests.cpp tests/knowledge_retriever_tests.cpp tests/knowledge_importer_tests.cpp tests/knowledge_inference_integration_tests.cpp tests/memory_store_v2_tests.cpp tests/memory_retrieval_tests.cpp tests/episodic_lifecycle_tests.cpp tests/episodic_consolidation_tests.cpp tests/voice_core_tests.cpp tests/stt_tests.cpp tests/tts_tests.cpp tests/android_api_stage3_tests.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/orbit_core_tests.cpp -o $(BUILD_DIR)/orbit_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/src/core/resource_manager.o tests/resource_manager_tests.cpp -o $(BUILD_DIR)/resource_manager_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/visual_input_tests.cpp -o $(BUILD_DIR)/visual_input_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/observation_controller_tests.cpp -o $(BUILD_DIR)/observation_controller_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/multimodal_adapter_tests.cpp -o $(BUILD_DIR)/multimodal_adapter_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/src/core/json_min.o $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/knowledge_store.o tests/knowledge_store_tests.cpp -o $(BUILD_DIR)/knowledge_store_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/src/core/json_min.o $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/knowledge_store.o $(BUILD_DIR)/src/core/knowledge_retriever.o tests/knowledge_retriever_tests.cpp -o $(BUILD_DIR)/knowledge_retriever_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/src/core/json_min.o $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/knowledge_store.o $(BUILD_DIR)/src/core/knowledge_retriever.o $(BUILD_DIR)/src/core/knowledge_importer.o tests/knowledge_importer_tests.cpp -o $(BUILD_DIR)/knowledge_importer_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/knowledge_inference_integration_tests.cpp -o $(BUILD_DIR)/knowledge_inference_integration_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(BUILD_DIR)/src/core/json_min.o $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/knowledge_store.o $(BUILD_DIR)/src/core/memory_store_v2.o tests/memory_store_v2_tests.cpp -o $(BUILD_DIR)/memory_store_v2_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/memory_retrieval_tests.cpp -o $(BUILD_DIR)/memory_retrieval_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(CORE_OBJS) tests/episodic_lifecycle_tests.cpp -o $(BUILD_DIR)/episodic_lifecycle_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(CORE_OBJS) tests/episodic_consolidation_tests.cpp -o $(BUILD_DIR)/episodic_consolidation_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/voice_core.o tests/voice_core_tests.cpp -o $(BUILD_DIR)/voice_core_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/voice_core.o $(BUILD_DIR)/src/core/pcm_resampler.o $(BUILD_DIR)/src/core/whisper_transcriber.o tests/stt_tests.cpp -o $(BUILD_DIR)/stt_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(BUILD_DIR)/src/core/resource_manager.o $(BUILD_DIR)/src/core/voice_core.o $(BUILD_DIR)/src/core/pcm_resampler.o $(BUILD_DIR)/src/core/tts_engine.o tests/tts_tests.cpp -o $(BUILD_DIR)/tts_tests -pthread $(LDFLAGS)
	$(CXX) $(CXXFLAGS) -Werror $(CORE_OBJS) tests/android_api_stage3_tests.cpp -o $(BUILD_DIR)/android_api_stage3_tests -pthread $(LDFLAGS)
	./$(BUILD_DIR)/orbit_tests
	./$(BUILD_DIR)/resource_manager_tests
	./$(BUILD_DIR)/visual_input_tests
	./$(BUILD_DIR)/observation_controller_tests
	./$(BUILD_DIR)/multimodal_adapter_tests
	./$(BUILD_DIR)/knowledge_store_tests
	./$(BUILD_DIR)/knowledge_retriever_tests
	./$(BUILD_DIR)/knowledge_importer_tests
	./$(BUILD_DIR)/knowledge_inference_integration_tests
	./$(BUILD_DIR)/memory_store_v2_tests
	./$(BUILD_DIR)/memory_retrieval_tests
	./$(BUILD_DIR)/episodic_lifecycle_tests
	./$(BUILD_DIR)/episodic_consolidation_tests
	./$(BUILD_DIR)/voice_core_tests
	./$(BUILD_DIR)/stt_tests
	./$(BUILD_DIR)/tts_tests
	./$(BUILD_DIR)/android_api_stage3_tests

# Cross-compile entry stub using ps5-payload-sdk toolchain when present.
# Verify exact compiler wrapper & linker flags against your SDK release.
ps5-stub:
ifndef PS5_PAYLOAD_SDK
	$(error PS5_PAYLOAD_SDK is not set. Point it to your installed ps5-payload-sdk directory.)
endif
	@mkdir -p $(BUILD_DIR)/ps5
	$(PS5_PAYLOAD_SDK)/bin/prospero-clang++ -std=c++17 -O2 -Wall -Wextra -Isrc \
		$(CORE_SRCS) src/platform/ps5/ps5_entry_stub.cpp \
		-o $(BUILD_DIR)/ps5/orbit.elf $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR)
