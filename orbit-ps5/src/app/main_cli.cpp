#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <string>

#include "core/config_store.hpp"
#include "core/conversation_manager.hpp"
#include "core/game_notes.hpp"
#include "core/memory_store.hpp"
#include "providers/offline_fallback_provider.hpp"
#include "providers/openai_http_provider.hpp"
#include "providers/posix_http_transport.hpp"

namespace {

void print_usage(const char* argv0) {
  std::cout << "Usage: " << argv0 << " [options] [host] [port] [model]\n"
            << "Options:\n"
            << "  --config <path>     Load runtime JSON config\n"
            << "  --preset <name>     auto | qwen3.5-0.8b | qwen3.5-4b | qwen3.5-9b\n"
            << "  --host <addr>       Inference server host (default: 127.0.0.1)\n"
            << "  --port <num>        Inference server port (default: 8080)\n"
            << "  --model <id>        Explicit model ID (empty = auto from /v1/models)\n"
            << "  --tone <preset>     quiet_jarvis | tactical_coop | lore_archivist | concise_coach\n"
            << "  --max-tokens <n>    Maximum response tokens\n"
            << "  --temp <float>      Sampling temperature (0.0 - 2.0)\n"
            << "  --ctx <n>           Context window hint (chars scaled conservatively)\n"
            << "  --no-stream         Disable SSE streaming\n"
            << "  --no-fallback       Disable offline fallback on connection errors\n"
            << "  --probe-only        Check /v1/models and exit\n"
            << "  --once <message>    Send one prompt, stream reply, and exit\n"
            << "  --help              Show this help message\n";
}

bool parse_args(int argc, char** argv, orbit::RuntimeConfig& cfg, bool& probe_only,
                std::string& once_msg, std::string& config_path, std::string& error_out) {
  // First pass: check --config so explicit flags always override config file values.
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--config" && i + 1 < argc) {
      config_path = argv[++i];
      if (!orbit::load_runtime_config(config_path, cfg, error_out)) {
        return false;
      }
    }
  }

  int positional = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      std::exit(0);
    } else if (arg == "--config" && i + 1 < argc) {
      ++i;  // Already processed.
    } else if (arg == "--preset" && i + 1 < argc) {
      const std::string name = argv[++i];
      if (!orbit::apply_model_preset(name, cfg)) {
        error_out = "Unknown preset: " + name;
        return false;
      }
    } else if (arg == "--host" && i + 1 < argc) {
      cfg.provider.host = argv[++i];
    } else if (arg == "--port" && i + 1 < argc) {
      const int p = std::atoi(argv[++i]);
      if (p < 1 || p > 65535) {
        error_out = "Port must be in range 1..65535";
        return false;
      }
      cfg.provider.port = static_cast<std::uint16_t>(p);
    } else if (arg == "--model" && i + 1 < argc) {
      cfg.provider.model = argv[++i];
    } else if (arg == "--tone" && i + 1 < argc) {
      orbit::TonePreset t = cfg.personality.tone;
      const std::string name = argv[++i];
      if (!orbit::parse_tone_preset(name, t)) {
        error_out = "Unknown tone preset: " + name;
        return false;
      }
      cfg.personality.tone = t;
    } else if (arg == "--max-tokens" && i + 1 < argc) {
      cfg.provider.max_tokens = std::clamp(std::atoi(argv[++i]), 16, 16384);
    } else if (arg == "--temp" && i + 1 < argc) {
      cfg.provider.temperature = std::clamp(std::atof(argv[++i]), 0.0, 2.0);
    } else if (arg == "--ctx" && i + 1 < argc) {
      cfg.provider.context_size = std::clamp(std::atoi(argv[++i]), 512, 262144);
    } else if (arg == "--no-stream") {
      cfg.provider.stream = false;
    } else if (arg == "--no-fallback") {
      cfg.provider.auto_fallback_offline = false;
    } else if (arg == "--probe-only") {
      probe_only = true;
    } else if (arg == "--once" && i + 1 < argc) {
      once_msg = argv[++i];
    } else if (arg.rfind("--", 0) == 0) {
      error_out = "Unknown option or missing value: " + arg;
      return false;
    } else {
      // Preserve backwards-compatible positional usage: orbit_cli <host> <port> [model]
      if (positional == 0) cfg.provider.host = arg;
      else if (positional == 1) cfg.provider.port = static_cast<std::uint16_t>(std::atoi(arg.c_str()));
      else if (positional == 2) cfg.provider.model = arg;
      ++positional;
    }
  }
  return true;
}

void print_status(const orbit::EndpointStatus& status) {
  std::cout << "Status: " << orbit::to_string(status.state) << " — " << status.message;
  if (status.latency_ms >= 0) std::cout << " (" << status.latency_ms << " ms)";
  std::cout << "\n";
  if (!status.available_models.empty()) {
    std::cout << "Available models:";
    for (const auto& m : status.available_models) std::cout << " " << m;
    std::cout << "\n";
  }
}

}  // namespace

int main(int argc, char** argv) {
  orbit::RuntimeConfig cfg;
  bool probe_only = false;
  std::string once_msg;
  std::string config_path;
  std::string parse_err;

  if (!parse_args(argc, argv, cfg, probe_only, once_msg, config_path, parse_err)) {
    std::cerr << "[config] " << parse_err << "\n";
    return 2;
  }

  // Always check env var for optional API key — never hardcoded or stored in JSON.
  orbit::resolve_api_key_from_env(cfg);

  orbit::FileMemoryStore store(cfg.memory_path);
  std::string err;
  if (!store.open(err)) {
    std::cerr << "[memory] " << err << "\n";
  }

  orbit::GameNotesManager games;
  std::string games_err;
  const bool games_loaded = games.open(cfg.games_path, games_err);
  if (!games_loaded) {
    std::cerr << "[games] " << games_err << "\n";
  } else if (games.games().empty()) {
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
  }

  orbit::ConversationManager orbit(store, games, cfg.conversation_id);
  orbit.set_personality(cfg.personality);
  // Conservatively reserve ~50% of configured token budget (~3 chars/token) for chat history.
  const std::size_t ctx_chars =
      static_cast<std::size_t>(std::max(1024, (cfg.provider.context_size * 3) / 2));
  orbit.set_max_context_chars(ctx_chars);
  orbit.load(err);

  orbit::PosixHttpTransport transport;
  orbit::OpenAiHttpProvider local_llm(transport, cfg.provider);
  orbit::OfflineFallbackProvider offline;

  std::cout << "ORBIT Native C++ Prototype (Phase 1 — desktop-hosted local inference)\n";
  if (!config_path.empty()) std::cout << "Config: " << config_path << "\n";
  std::cout << "Endpoint: http://" << cfg.provider.host << ":" << cfg.provider.port
            << cfg.provider.path_prefix << " | preset: " << cfg.model_preset
            << " | tone: " << orbit::tone_to_string(cfg.personality.tone)
            << " | stream: " << (cfg.provider.stream ? "on" : "off")
            << " | ctx: " << cfg.provider.context_size << "\n";

  const auto status = local_llm.probe();
  print_status(status);
  if (probe_only) {
    return status.state == orbit::EndpointState::Connected ? 0 : 1;
  }

  auto run_turn = [&](const std::string& input) -> bool {
    std::cout << "orbit> " << std::flush;
    bool streamed_any = false;
    const auto res = orbit.send_user_message(
        input, local_llm, &offline, cfg.provider.auto_fallback_offline,
        [&](const std::string& delta) {
          streamed_any = true;
          std::cout << delta << std::flush;
        });

    if (!res.ok) {
      std::cout << "[error: " << res.error << "]\n";
      return false;
    }

    if (!streamed_any) {
      std::cout << res.assistant_message.content;
    }
    std::cout << "\n";
    if (res.assistant_message.is_fallback) {
      std::cout << "  [fallback to " << res.assistant_message.model_id
                << " · reason: " << res.assistant_message.fallback_reason << "]\n";
    } else if (res.provider_status.latency_ms >= 0) {
      std::cout << "  [" << res.assistant_message.model_id << " · "
                << res.provider_status.latency_ms << " ms]\n";
    }
    return true;
  };

  if (!once_msg.empty()) {
    return run_turn(once_msg) ? 0 : 1;
  }

  std::cout << "Commands: '/remember <fact>', '/tone <preset>', '/status', '/quit'\n\n";

  std::string line;
  while (true) {
    std::cout << "you> " << std::flush;
    if (!std::getline(std::cin, line)) break;
    if (line == "/quit" || line == "/exit") break;
    if (line.empty()) continue;

    if (line == "/status") {
      print_status(local_llm.probe());
      continue;
    }
    if (line.rfind("/tone ", 0) == 0) {
      orbit::TonePreset t = cfg.personality.tone;
      if (orbit::parse_tone_preset(line.substr(6), t)) {
        cfg.personality.tone = t;
        orbit.set_personality(cfg.personality);
        std::cout << "ORBIT tone set to: " << orbit::tone_to_string(t) << "\n";
      } else {
        std::cout << "Unknown tone. Use: quiet_jarvis | tactical_coop | lore_archivist | concise_coach\n";
      }
      continue;
    }

    run_turn(line);
  }

  return 0;
}
