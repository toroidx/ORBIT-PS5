#include "core/config_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#include "core/json_min.hpp"

namespace orbit {

namespace {

std::string lower_copy(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

double get_number_or(const json::Value& obj, const std::string& key, double fallback) {
  const auto* v = obj.get(key);
  return (v && v->is_number()) ? v->num_val : fallback;
}

bool get_bool_or(const json::Value& obj, const std::string& key, bool fallback) {
  const auto* v = obj.get(key);
  return (v && v->is_bool()) ? v->bool_val : fallback;
}

int get_int_or(const json::Value& obj, const std::string& key, int fallback, int min_v, int max_v) {
  const auto* v = obj.get(key);
  if (!v || !v->is_number()) return fallback;
  const int val = static_cast<int>(v->num_val);
  return std::clamp(val, min_v, max_v);
}

}  // namespace

RuntimeConfig::RuntimeConfig() {
  // Desktop-friendly local loopback defaults for llama-server (override in config or CLI).
  provider.host = "127.0.0.1";
  provider.port = 8080;
  provider.path_prefix = "/v1";
  provider.model = "";  // Auto-discover from GET /v1/models by default.
  provider.temperature = 0.5;
  provider.max_tokens = 512;
  provider.context_size = 4096;
  provider.stream = true;
  provider.connect_timeout_ms = 4000;
  provider.read_timeout_ms = 60000;
  provider.max_retries = 1;
  provider.retry_backoff_ms = 300;
  provider.auto_fallback_offline = true;
}

const char* tone_to_string(TonePreset tone) {
  switch (tone) {
    case TonePreset::QuietJarvis:
      return "quiet_jarvis";
    case TonePreset::TacticalCoop:
      return "tactical_coop";
    case TonePreset::LoreArchivist:
      return "lore_archivist";
    case TonePreset::ConciseCoach:
      return "concise_coach";
  }
  return "quiet_jarvis";
}

bool parse_tone_preset(const std::string& s, TonePreset& out) {
  const std::string k = lower_copy(s);
  if (k == "quiet_jarvis" || k == "quietjarvis" || k == "jarvis") {
    out = TonePreset::QuietJarvis;
    return true;
  }
  if (k == "tactical_coop" || k == "tacticalcoop" || k == "tactical") {
    out = TonePreset::TacticalCoop;
    return true;
  }
  if (k == "lore_archivist" || k == "lorearchivist" || k == "lore" || k == "archivist") {
    out = TonePreset::LoreArchivist;
    return true;
  }
  if (k == "concise_coach" || k == "concisecoach" || k == "coach" || k == "concise") {
    out = TonePreset::ConciseCoach;
    return true;
  }
  return false;
}

const char* verbosity_to_string(Verbosity v) {
  switch (v) {
    case Verbosity::Brief:
      return "brief";
    case Verbosity::Balanced:
      return "balanced";
    case Verbosity::Detailed:
      return "detailed";
  }
  return "brief";
}

bool parse_verbosity(const std::string& s, Verbosity& out) {
  const std::string k = lower_copy(s);
  if (k == "brief") {
    out = Verbosity::Brief;
    return true;
  }
  if (k == "balanced") {
    out = Verbosity::Balanced;
    return true;
  }
  if (k == "detailed") {
    out = Verbosity::Detailed;
    return true;
  }
  return false;
}

bool apply_model_preset(const std::string& preset_name, RuntimeConfig& cfg) {
  const std::string k = lower_copy(preset_name);
  if (k == "auto") {
    cfg.model_preset = "auto";
    cfg.provider.context_size = 4096;
    cfg.provider.max_tokens = 512;
    cfg.provider.temperature = 0.5;
    return true;
  }
  if (k == "qwen3.5-0.8b" || k == "0.8b") {
    cfg.model_preset = "qwen3.5-0.8b";
    cfg.provider.context_size = 4096;
    cfg.provider.max_tokens = 384;
    cfg.provider.temperature = 0.5;
    return true;
  }
  if (k == "qwen3.5-4b" || k == "4b") {
    cfg.model_preset = "qwen3.5-4b";
    cfg.provider.context_size = 8192;
    cfg.provider.max_tokens = 512;
    cfg.provider.temperature = 0.5;
    return true;
  }
  if (k == "qwen3.5-9b" || k == "9b") {
    cfg.model_preset = "qwen3.5-9b";
    cfg.provider.context_size = 8192;
    cfg.provider.max_tokens = 768;
    cfg.provider.temperature = 0.5;
    return true;
  }
  return false;
}

void resolve_api_key_from_env(RuntimeConfig& cfg) {
  if (cfg.api_key_env.empty()) {
    cfg.provider.api_key.clear();
    return;
  }
  if (const char* env_key = std::getenv(cfg.api_key_env.c_str()); env_key && env_key[0] != '\0') {
    cfg.provider.api_key = env_key;
  } else {
    cfg.provider.api_key.clear();
  }
}

bool load_runtime_config(const std::string& path, RuntimeConfig& cfg, std::string& error_out) {
  error_out.clear();
  std::ifstream in(path);
  if (!in.is_open()) {
    error_out = "Unable to open config file: " + path;
    return false;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  const auto parsed = json::parse(ss.str());
  if (!parsed.ok || !parsed.value.is_object()) {
    error_out = "Invalid config JSON: " + parsed.error;
    return false;
  }

  const auto& root = parsed.value;
  if (const std::string preset = root.get_string("model_preset"); !preset.empty()) {
    apply_model_preset(preset, cfg);
  }
  if (const std::string mem_path = root.get_string("memory_path"); !mem_path.empty()) {
    cfg.memory_path = mem_path;
  }
  if (const std::string games_path = root.get_string("games_path"); !games_path.empty()) {
    cfg.games_path = games_path;
  }
  if (const std::string conv_id = root.get_string("conversation_id"); !conv_id.empty()) {
    cfg.conversation_id = conv_id;
  }
  if (const std::string key_env = root.get_string("api_key_env"); !key_env.empty()) {
    cfg.api_key_env = key_env;
  }
  if (const std::string spoiler = lower_copy(root.get_string("knowledge_max_spoiler"));
      spoiler == "none" || spoiler == "mid" || spoiler == "late") {
    cfg.knowledge_max_spoiler = spoiler;
  }

  if (const auto* prov = root.get("provider"); prov && prov->is_object()) {
    if (const std::string h = prov->get_string("host"); !h.empty()) cfg.provider.host = h;
    cfg.provider.port = static_cast<std::uint16_t>(
        get_int_or(*prov, "port", static_cast<int>(cfg.provider.port), 1, 65535));
    if (const std::string p = prov->get_string("path_prefix"); !p.empty()) {
      cfg.provider.path_prefix = p;
    }
    if (prov->get("model") && prov->get("model")->is_string()) {
      cfg.provider.model = prov->get_string("model");
    }
    cfg.provider.temperature =
        std::clamp(get_number_or(*prov, "temperature", cfg.provider.temperature), 0.0, 2.0);
    cfg.provider.max_tokens = get_int_or(*prov, "max_tokens", cfg.provider.max_tokens, 16, 16384);
    cfg.provider.context_size =
        get_int_or(*prov, "context_size", cfg.provider.context_size, 512, 262144);
    cfg.provider.stream = get_bool_or(*prov, "stream", cfg.provider.stream);
    cfg.provider.connect_timeout_ms =
        get_int_or(*prov, "connect_timeout_ms", cfg.provider.connect_timeout_ms, 100, 60000);
    cfg.provider.read_timeout_ms =
        get_int_or(*prov, "read_timeout_ms", cfg.provider.read_timeout_ms, 100, 300000);
    cfg.provider.max_retries = get_int_or(*prov, "max_retries", cfg.provider.max_retries, 0, 5);
    cfg.provider.retry_backoff_ms =
        get_int_or(*prov, "retry_backoff_ms", cfg.provider.retry_backoff_ms, 0, 10000);
    cfg.provider.auto_fallback_offline =
        get_bool_or(*prov, "auto_fallback_offline", cfg.provider.auto_fallback_offline);
  }

  if (const auto* pers = root.get("personality"); pers && pers->is_object()) {
    if (const std::string name = pers->get_string("assistant_name"); !name.empty()) {
      cfg.personality.assistant_name = name;
    }
    if (const std::string tone_s = pers->get_string("tone"); !tone_s.empty()) {
      TonePreset t = cfg.personality.tone;
      if (parse_tone_preset(tone_s, t)) cfg.personality.tone = t;
    }
    if (const std::string verb_s = pers->get_string("verbosity"); !verb_s.empty()) {
      Verbosity v = cfg.personality.verbosity;
      if (parse_verbosity(verb_s, v)) cfg.personality.verbosity = v;
    }
    if (pers->get("custom_instructions") && pers->get("custom_instructions")->is_string()) {
      cfg.personality.custom_instructions = pers->get_string("custom_instructions");
    }
  }

  resolve_api_key_from_env(cfg);
  return true;
}

bool save_runtime_config(const std::string& path, const RuntimeConfig& cfg, std::string& error_out) {
  error_out.clear();
  // Explicitly omit provider.api_key so secrets are never written to disk.
  auto prov = json::Value::make_object({
      {"host", json::Value::make_string(cfg.provider.host)},
      {"port", json::Value::make_number(static_cast<double>(cfg.provider.port))},
      {"path_prefix", json::Value::make_string(cfg.provider.path_prefix)},
      {"model", json::Value::make_string(cfg.provider.model)},
      {"temperature", json::Value::make_number(cfg.provider.temperature)},
      {"max_tokens", json::Value::make_number(static_cast<double>(cfg.provider.max_tokens))},
      {"context_size", json::Value::make_number(static_cast<double>(cfg.provider.context_size))},
      {"stream", json::Value::make_bool(cfg.provider.stream)},
      {"connect_timeout_ms",
       json::Value::make_number(static_cast<double>(cfg.provider.connect_timeout_ms))},
      {"read_timeout_ms",
       json::Value::make_number(static_cast<double>(cfg.provider.read_timeout_ms))},
      {"max_retries", json::Value::make_number(static_cast<double>(cfg.provider.max_retries))},
      {"retry_backoff_ms",
       json::Value::make_number(static_cast<double>(cfg.provider.retry_backoff_ms))},
      {"auto_fallback_offline", json::Value::make_bool(cfg.provider.auto_fallback_offline)},
  });

  auto pers = json::Value::make_object({
      {"assistant_name", json::Value::make_string(cfg.personality.assistant_name)},
      {"tone", json::Value::make_string(tone_to_string(cfg.personality.tone))},
      {"verbosity", json::Value::make_string(verbosity_to_string(cfg.personality.verbosity))},
      {"custom_instructions", json::Value::make_string(cfg.personality.custom_instructions)},
  });

  auto root = json::Value::make_object({
      {"model_preset", json::Value::make_string(cfg.model_preset)},
      {"memory_path", json::Value::make_string(cfg.memory_path)},
      {"games_path", json::Value::make_string(cfg.games_path)},
      {"conversation_id", json::Value::make_string(cfg.conversation_id)},
      {"api_key_env", json::Value::make_string(cfg.api_key_env)},
      {"knowledge_max_spoiler", json::Value::make_string(cfg.knowledge_max_spoiler)},
      {"provider", std::move(prov)},
      {"personality", std::move(pers)},
  });

  const std::string payload = json::stringify(root);
  const std::string tmp_path = path + ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      error_out = "Unable to write temporary config file: " + tmp_path;
      return false;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.flush();
    if (!out.good()) {
      error_out = "Failed writing config payload: " + tmp_path;
      return false;
    }
  }
  if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
    std::remove(tmp_path.c_str());
    error_out = "Failed renaming temporary config file into place: " + path;
    return false;
  }
  return true;
}

}  // namespace orbit
