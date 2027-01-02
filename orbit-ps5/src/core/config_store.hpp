#pragma once

#include <string>

#include "core/personality.hpp"
#include "core/types.hpp"

namespace orbit {

// Persisted configuration for the optional Android remote inference host.
// Intentionally omits any api_key field so secrets can never be serialized to JSON.
struct RemoteHostConfig {
  bool enabled = false;
  std::string host;
  std::uint16_t port = 8080;
  std::string path_prefix = "/v1";
  std::string model;  // Optional override; empty selects first model from GET /v1/models.
  std::string api_key_env = "ORBIT_API_KEY";
  int connect_timeout_ms = 8000;
  int write_timeout_ms = 8000;
  int header_timeout_ms = 90000;
  int stream_idle_timeout_ms = 40000;
  double temperature = 0.5;
  bool has_top_p = false;
  double top_p = 0.95;
  bool has_repeat_penalty = false;
  double repeat_penalty = 1.0;
  int max_tokens = 512;
};

// Portable runtime configuration for ORBIT (host prototype and future PS5 title).
// Intentionally does NOT store plaintext API keys in JSON; reads optional key strictly
// from a dedicated 0600 token file or the environment variable named by `api_key_env`
// (default: "ORBIT_API_KEY").
struct RuntimeConfig {
  std::string model_preset = "qwen3.5-0.8b";  // auto | qwen3.5-0.8b | qwen3.5-4b | qwen3.5-9b
  std::string memory_path = "orbit_local_memory.json";
  std::string games_path = "orbit_game_notes.json";
  std::string conversation_id = "cli-session";
  std::string api_key_env = "ORBIT_API_KEY";
  std::string knowledge_max_spoiler = "none";  // none | mid | late (default: none / no spoilers)
  ProviderTargetMode active_target_mode = ProviderTargetMode::LocalPs5;
  RemoteHostConfig remote_host;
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

// Validates an IPv4 address or hostname for LAN remote inference (rejects schemes,
// embedded ports, credentials, paths, whitespace, control characters, and invalid IPv4 octets).
bool is_valid_ipv4_or_host(const std::string& host, std::string* error_out = nullptr);

// Normalizes an HTTP API path prefix (empty -> "/v1", single leading slash, no duplicate/trailing slashes).
std::string normalize_path_prefix(const std::string& raw);

// Builds "<host>:<port><normalized_prefix>" after validating host, port, and path prefix.
// Never includes credentials or URL schemes.
bool build_remote_endpoint_label(const RemoteHostConfig& cfg,
                                 std::string& out,
                                 std::string* error_out = nullptr);

// Clamps numeric fields and normalizes path_prefix on a RemoteHostConfig.
void sanitize_remote_host_config(RemoteHostConfig& cfg);

// Constructs a Stage 3 RemoteLanHost ProviderConfig from persisted RemoteHostConfig
// and an in-memory API key (auto_fallback_offline=false, stream=true, max_tokens<=4096,
// remote_cancel_verified=false).
ProviderConfig build_remote_provider_config(const RemoteHostConfig& remote,
                                            const std::string& api_key);

// Loads runtime configuration from a JSON file (missing keys retain defaults).
// Never reads plaintext API keys from JSON.
bool load_runtime_config(const std::string& path, RuntimeConfig& cfg, std::string& error_out);

// Atomically saves runtime configuration to JSON (never writes provider or remote API keys).
bool save_runtime_config(const std::string& path, const RuntimeConfig& cfg, std::string& error_out);

// Resolves optional API key strictly from environment variable `cfg.api_key_env`.
void resolve_api_key_from_env(RuntimeConfig& cfg);

// Resolves optional remote API key strictly from environment variable `remote.api_key_env`.
std::string resolve_remote_api_key_from_env(const RemoteHostConfig& remote);

// Dedicated 0600 secret token file helpers with lstat symlink rejection and atomic temp+rename.
// Note: On PS5 retail/homebrew storage, POSIX mode bits may not be strictly enforced by the
// underlying filesystem, so callers must still avoid logging, displaying, or exporting tokens.
bool save_secret_token_file(const std::string& path,
                            const std::string& token,
                            std::string& error_out);
bool load_secret_token_file(const std::string& path,
                            std::string& token_out,
                            std::string& error_out);
bool clear_secret_token_file(const std::string& path, std::string& error_out);

}  // namespace orbit
