// ORBIT Native PS5 Entry Stub
//
// Target: PlayStation 5 Digital Edition (Firmware 14.42)
// Deployment: Compatible ELF executable launched externally by the user.
//
// IMPORTANT:
// This file intentionally does NOT invent libSceVideoOut, libScePad, libSceAudioOut,
// or libSceAudioIn headers/signatures. Replace the null platform adapters below only
// after verifying exact headers and stub libraries inside your installed PS5_PAYLOAD_SDK.

#include <cstdio>
#include <string>

#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/memory_store.hpp"
#include "platform/platform_interfaces.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace {

class NullAudioOutput : public orbit::platform::IAudioOutput {
 public:
  bool is_supported() const override { return false; }
  bool init(std::string&) override { return true; }
  bool play_pcm16_stereo(const std::int16_t*, std::size_t, std::uint32_t) override { return false; }
  void shutdown() override {}
};

class NullAudioInput : public orbit::platform::IAudioInput {
 public:
  bool is_supported() const override { return false; }
  bool init(std::string&) override { return true; }
  bool start_capture(std::string& error_out) override {
    error_out = "Audio input not verified on PS5 14.42 ELF payloads; use LAN phone voice or text.";
    return false;
  }
  void stop_capture() override {}
  std::size_t read_pcm16_mono(std::int16_t*, std::size_t) override { return 0; }
  void shutdown() override {}
};

}  // namespace

int main() {
  // TODO(PS5-14.42): Verify writable data path in your ELF loader environment before shipping.
  const std::string data_path = "/data/orbit/orbit_memory.json";

  orbit::FileMemoryStore store(data_path);
  std::string err;
  if (!store.open(err)) {
    std::fprintf(stderr, "ORBIT: memory store open failed: %s\n", err.c_str());
  }

  orbit::GameNotesManager games;
  orbit::ConversationManager core(store, games, "ps5-main");
  core.load(err);

  orbit::PosixHttpTransport transport;
  orbit::ProviderConfig cfg;
  // Populate host/port/model/api_key from a local runtime config file (never hardcode secrets).
  cfg.host = "192.168.1.50";
  cfg.port = 8080;
  cfg.path_prefix = "/v1";
  cfg.model = "";  // Auto-select from /v1/models or load from config.

  orbit::OpenAiHttpProvider pocketpal(transport, cfg);
  orbit::OfflineFallbackProvider offline;
  NullAudioOutput audio_out;
  NullAudioInput audio_in;
  (void)audio_out;
  (void)audio_in;
  (void)offline;

  const orbit::EndpointStatus status = pocketpal.probe();
  std::printf("ORBIT PS5 skeleton ready. Provider state: %s (%s)\n",
              orbit::to_string(status.state), status.message.c_str());

  // TODO(PS5-14.42):
  // 1. Bind verified IRenderer (libSceVideoOut or SDL2 Prospero port) drawing dark core + panel.
  // 2. Bind verified IInputController (libScePad DualSense polling).
  // 3. Optionally bind verified IAudioOutput (libSceAudioOut) and test IAudioInput safely.
  // 4. Add on-screen keyboard fallback for controller text input.
  return 0;
}
