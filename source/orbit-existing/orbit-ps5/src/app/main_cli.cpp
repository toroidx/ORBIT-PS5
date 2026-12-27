#include <cstdlib>
#include <iostream>
#include <string>

#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/memory_store.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

int main(int argc, char** argv) {
  orbit::ProviderConfig cfg;
  if (argc >= 2) cfg.host = argv[1];
  if (argc >= 3) cfg.port = static_cast<std::uint16_t>(std::atoi(argv[2]));
  if (argc >= 4) cfg.model = argv[3];

  // Optional API key read strictly from environment variable — never hardcoded.
  if (const char* env_key = std::getenv("ORBIT_API_KEY"); env_key && env_key[0] != '\0') {
    cfg.api_key = env_key;
  }

  orbit::FileMemoryStore store("orbit_local_memory.json");
  std::string err;
  if (!store.open(err)) {
    std::cerr << "[memory] " << err << "\n";
  }

  orbit::GameNotesManager games;
  games.upsert_game({
      "elden-ring",
      "Elden Ring",
      "PS5",
      "Playing",
      "Reach Leyndell Royal Capital with Vigor at 40.",
      "Dex / Faith · Uchigatana +14",
      "Exhaust Roundtable Hold dialogue after each Great Rune.",
      {
          {"er-1", "Level Vigor to 40", "Character", false},
          {"er-2", "Collect Smithing-Stone Miner's Bell Bearing [2]", "Upgrades", true},
      },
      {},
  });

  orbit::ConversationManager orbit(store, games, "cli-session");
  orbit.load(err);

  orbit::PosixHttpTransport transport;
  orbit::OpenAiHttpProvider pocketpal(transport, cfg);
  orbit::OfflineFallbackProvider offline;

  std::cout << "ORBIT Native C++ Prototype (portable host harness)\n";
  std::cout << "Target LAN endpoint: http://" << cfg.host << ":" << cfg.port << cfg.path_prefix << "\n";

  const auto status = pocketpal.probe();
  std::cout << "Status: " << orbit::to_string(status.state) << " — " << status.message << "\n";
  if (!status.available_models.empty()) {
    std::cout << "Available models:";
    for (const auto& m : status.available_models) std::cout << " " << m;
    std::cout << "\n";
  }
  std::cout << "Type messages ('/remember <fact>' to save, '/quit' to exit).\n\n";

  std::string line;
  while (true) {
    std::cout << "you> " << std::flush;
    if (!std::getline(std::cin, line)) break;
    if (line == "/quit" || line == "/exit") break;
    if (line.empty()) continue;

    std::cout << "orbit> " << std::flush;
    bool streamed_any = false;
    const auto res = orbit.send_user_message(
        line, pocketpal, &offline, cfg.auto_fallback_offline,
        [&](const std::string& delta) {
          streamed_any = true;
          std::cout << delta << std::flush;
        });

    if (!res.ok) {
      std::cout << "[error: " << res.error << "]\n";
      continue;
    }

    if (!streamed_any) {
      std::cout << res.assistant_message.content;
    }
    std::cout << "\n";
    if (res.assistant_message.is_fallback) {
      std::cout << "  [fallback to " << res.assistant_message.model_id
                << " · reason: " << res.assistant_message.fallback_reason << "]\n";
    }
  }

  return 0;
}
