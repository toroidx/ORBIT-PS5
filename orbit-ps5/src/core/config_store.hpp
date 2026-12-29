#pragma once

#include <string>

#include "core/personality.hpp"
#include "core/types.hpp"

namespace orbit {

// Portable runtime configuration for ORBIT (host prototype and future PS5 title).
// Intentionally does NOT store plaintext API keys in JSON; reads optional key strictly
// from the environment variable named by `api_key_env` (default: "ORBIT_API_KEY").
struct RuntimeConfig {
  std::string model_preset = "qwen3.5-0.8b";  // auto | qwen3.5-0.8b | qwen3.5-4b | qwen3.5-9b
  std::string memory_path = "orbit_local_memory.json";
  std::string games_path = "orbit_game_notes.json";
  std::string conversation_id = "cli-session";
  std::string api_key_env = "ORBIT_API_KEY";
  std::string knowledge_max_spoiler = "none";  // none | mid | late (default: none / no spoilers)
  ProviderConfig provider;
  PersonalityConfig personality;

  RuntimeConfig();
};

// Applies recommended context/token/temperature defaults for a named model preset
// without hardcoding a required server model ID (empty `provider.model` lets /v1/models choose).
// Returns false if `preset_name` is unrecognized.
bool apply_model_preset(const std::string& preset_name, RuntimeConfig& cfg);

// Converts TonePreset <-> string ("quiet_jarvis", "tactical_coop", "lore_archivist", "concise_coach").
const char* tone_to_string(TonePreset tone);
bool parse_tone_preset(const std::string& s, TonePreset& out);

// Converts Verbosity <-> string ("brief", "balanced", "detailed").
const char* verbosity_to_string(Verbosity v);
bool parse_verbosity(const std::string& s, Verbosity& out);

// Loads runtime configuration from a JSON file (missing keys retain defaults).
bool load_runtime_config(const std::string& path, RuntimeConfig& cfg, std::string& error_out);

// Atomically saves runtime configuration to JSON (never writes provider.api_key).
bool save_runtime_config(const std::string& path, const RuntimeConfig& cfg, std::string& error_out);

// Resolves optional API key strictly from environment variable `cfg.api_key_env`.
void resolve_api_key_from_env(RuntimeConfig& cfg);

}  // namespace orbit
