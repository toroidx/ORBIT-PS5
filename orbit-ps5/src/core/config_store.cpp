#include "core/config_store.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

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

struct TempTokenFileGuard {
  std::string path;
  bool active = true;
  ~TempTokenFileGuard() {
    if (active && !path.empty()) {
      std::remove(path.c_str());
    }
  }
  void dismiss() { active = false; }
};

bool contains_crlf_or_nul(const std::string& s) {
  for (char c : s) {
    if (c == '\0' || c == '\r' || c == '\n') return true;
  }
  return false;
}

bool is_valid_ipv4_literal(const std::string& host) {
  int octets = 0;
  std::size_t i = 0;
  while (i < host.size()) {
    if (octets >= 4) return false;
    std::size_t start = i;
    int val = 0;
    while (i < host.size() && host[i] != '.') {
      const unsigned char c = static_cast<unsigned char>(host[i]);
      if (!std::isdigit(c)) return false;
      val = val * 10 + (host[i] - '0');
      if (val > 255) return false;
      ++i;
    }
    const std::size_t len = i - start;
    if (len == 0 || len > 3) return false;
    if (len > 1 && host[start] == '0') return false;
    ++octets;
    if (i < host.size()) {
      if (host[i] != '.' || i + 1 == host.size()) return false;
      ++i;
    }
  }
  return octets == 4;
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

bool is_valid_ipv4_or_host(const std::string& host, std::string* error_out) {
  auto fail = [&](const char* msg) {
    if (error_out) *error_out = msg;
    return false;
  };
  if (host.empty()) return fail("Remote host address is empty");
  if (host.size() > 253) return fail("Remote host exceeds 253 characters");
  if (host.find("://") != std::string::npos) return fail("Enter host or IP only without http://");
  for (unsigned char c : host) {
    if (c <= 0x20 || c >= 0x7F) return fail("Remote host contains invalid whitespace or control characters");
    if (c == '/' || c == '?' || c == '#' || c == '@' || c == ':' || c == '\\') {
      return fail("Enter host or IP only without scheme, credentials, port, or path");
    }
  }

  bool all_digits_and_dots = true;
  for (unsigned char c : host) {
    if (!std::isdigit(c) && c != '.') {
      all_digits_and_dots = false;
      break;
    }
  }
  if (all_digits_and_dots) {
    if (!is_valid_ipv4_literal(host)) {
      return fail("Invalid IPv4 address (expected four octets 0-255)");
    }
    return true;
  }

  // RFC 1123 hostname validation.
  if (host.front() == '.' || host.back() == '.') {
    return fail("Hostname cannot begin or end with a dot");
  }
  std::size_t i = 0;
  while (i < host.size()) {
    std::size_t start = i;
    while (i < host.size() && host[i] != '.') {
      const unsigned char c = static_cast<unsigned char>(host[i]);
      if (!std::isalnum(c) && c != '-') {
        return fail("Hostname contains invalid characters");
      }
      ++i;
    }
    const std::size_t label_len = i - start;
    if (label_len == 0 || label_len > 63) return fail("Invalid hostname label length");
    if (host[start] == '-' || host[i - 1] == '-') {
      return fail("Hostname label cannot begin or end with '-'");
    }
    if (i < host.size()) {
      if (i + 1 == host.size()) return fail("Hostname cannot end with a dot");
      ++i;
    }
  }
  return true;
}

std::string normalize_path_prefix(const std::string& raw) {
  std::string s = raw;
  // Strip leading/trailing ASCII whitespace.
  while (!s.empty() && static_cast<unsigned char>(s.front()) <= 0x20) s.erase(s.begin());
  while (!s.empty() && static_cast<unsigned char>(s.back()) <= 0x20) s.pop_back();
  // Drop query/fragment if provided accidentally.
  const std::size_t qpos = s.find_first_of("?#");
  if (qpos != std::string::npos) s.erase(qpos);
  if (s.empty()) return "/v1";

  std::string out;
  out.reserve(s.size() + 1);
  if (s.front() != '/') out.push_back('/');
  bool prev_slash = false;
  for (char c : s) {
    if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7F ||
        c == '\\' || c == '@') {
      continue;
    }
    if (c == '/') {
      if (prev_slash) continue;
      prev_slash = true;
    } else {
      prev_slash = false;
    }
    out.push_back(c);
  }
  while (out.size() > 1 && out.back() == '/') out.pop_back();
  return out.empty() ? std::string("/v1") : out;
}

bool build_remote_endpoint_label(const RemoteHostConfig& cfg,
                                 std::string& out,
                                 std::string* error_out) {
  out.clear();
  if (!is_valid_ipv4_or_host(cfg.host, error_out)) {
    return false;
  }
  if (cfg.port == 0) {
    if (error_out) *error_out = "Remote port must be between 1 and 65535";
    return false;
  }
  const std::string prefix = normalize_path_prefix(cfg.path_prefix);
  out = cfg.host + ":" + std::to_string(cfg.port) + prefix;
  return true;
}

void sanitize_remote_host_config(RemoteHostConfig& cfg) {
  cfg.path_prefix = normalize_path_prefix(cfg.path_prefix);
  if (cfg.api_key_env.empty()) cfg.api_key_env = "ORBIT_API_KEY";
  cfg.connect_timeout_ms = std::clamp(cfg.connect_timeout_ms, 500, 60000);
  cfg.write_timeout_ms = std::clamp(cfg.write_timeout_ms, 500, 60000);
  cfg.header_timeout_ms = std::clamp(cfg.header_timeout_ms, 500, 300000);
  cfg.stream_idle_timeout_ms = std::clamp(cfg.stream_idle_timeout_ms, 500, 300000);
  cfg.temperature = std::clamp(cfg.temperature, 0.0, 2.0);
  cfg.top_p = std::clamp(cfg.top_p, 0.0, 1.0);
  cfg.repeat_penalty = std::clamp(cfg.repeat_penalty, 0.5, 2.0);
  cfg.max_tokens = std::clamp(cfg.max_tokens, 1, 4096);
}

ProviderConfig build_remote_provider_config(const RemoteHostConfig& remote,
                                            const std::string& api_key) {
  RemoteHostConfig clean = remote;
  sanitize_remote_host_config(clean);
  ProviderConfig pc;
  pc.target_mode = ProviderTargetMode::RemoteLanHost;
  pc.host = clean.host;
  pc.port = clean.port;
  pc.path_prefix = clean.path_prefix;
  pc.model = clean.model;
  pc.api_key = api_key;
  pc.temperature = clean.temperature;
  pc.has_top_p = clean.has_top_p;
  pc.top_p = clean.top_p;
  pc.has_repeat_penalty = clean.has_repeat_penalty;
  pc.repeat_penalty = clean.repeat_penalty;
  pc.max_tokens = clean.max_tokens;
  pc.stream = true;
  pc.connect_timeout_ms = clean.connect_timeout_ms;
  pc.write_timeout_ms = clean.write_timeout_ms;
  pc.header_timeout_ms = clean.header_timeout_ms;
  pc.stream_idle_timeout_ms = clean.stream_idle_timeout_ms;
  pc.read_timeout_ms = clean.stream_idle_timeout_ms;
  pc.max_retries = 1;  // Stage 3 only retries ConnectTimeout/NetworkError before bytes arrive.
  pc.retry_backoff_ms = 250;
  pc.auto_fallback_offline = false;  // Never silently fall back to LocalPs5 or offline recall.
  pc.send_enable_thinking_false = true;
  pc.remote_cancel_verified = false;
  return pc;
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

std::string resolve_remote_api_key_from_env(const RemoteHostConfig& remote) {
  if (remote.api_key_env.empty()) return {};
  const char* env_key = std::getenv(remote.api_key_env.c_str());
  if (!env_key || env_key[0] == '\0') return {};
  std::string key(env_key);
  if (contains_crlf_or_nul(key) || key.size() > 1024) return {};
  return key;
}

bool save_secret_token_file(const std::string& path,
                            const std::string& token,
                            std::string& error_out) {
  error_out.clear();
  if (path.empty() || path.find('\0') != std::string::npos) {
    error_out = "Invalid token file path";
    return false;
  }
  if (token.empty()) {
    error_out = "API key cannot be empty";
    return false;
  }
  if (token.size() > 1024) {
    error_out = "API key exceeds maximum supported length (1024 bytes)";
    return false;
  }
  if (contains_crlf_or_nul(token)) {
    error_out = "API key contains invalid control characters";
    return false;
  }

  struct stat st {};
  if (lstat(path.c_str(), &st) == 0 && !S_ISREG(st.st_mode)) {
    error_out = "Refusing to overwrite symlink or non-regular token file";
    return false;
  }
  const std::string tmp = path + ".tmp";
  struct stat tst {};
  if (lstat(tmp.c_str(), &tst) == 0 && !S_ISREG(tst.st_mode)) {
    error_out = "Refusing to write temp token file over symlink or non-regular file";
    return false;
  }

  TempTokenFileGuard tg{tmp, true};
  int flags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = open(tmp.c_str(), flags, 0600);
  if (fd < 0) {
    error_out = "Unable to open temporary token file for writing";
    return false;
  }
  const std::string data = token + "\n";
  std::size_t off = 0;
  while (off < data.size()) {
    const ssize_t n = write(fd, data.data() + off, data.size() - off);
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      error_out = "Failed writing token file";
      return false;
    }
    off += static_cast<std::size_t>(n);
  }
  (void)chmod(tmp.c_str(), 0600);
  if (close(fd) != 0) {
    error_out = "Failed closing temporary token file";
    return false;
  }
  if (std::rename(tmp.c_str(), path.c_str()) != 0) {
    error_out = "Failed finalizing token file";
    return false;
  }
  tg.dismiss();
  return true;
}

bool load_secret_token_file(const std::string& path,
                            std::string& token_out,
                            std::string& error_out) {
  token_out.clear();
  error_out.clear();
  if (path.empty() || path.find('\0') != std::string::npos) {
    error_out = "Invalid token file path";
    return false;
  }
  struct stat st {};
  if (lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
    error_out = "Token file missing or not a regular file";
    return false;
  }
  if (st.st_size <= 0 || st.st_size > 1025) {
    error_out = "Token file has invalid size";
    return false;
  }
  int flags = O_RDONLY;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = open(path.c_str(), flags);
  if (fd < 0) {
    error_out = "Unable to open token file";
    return false;
  }
  std::string buf;
  buf.reserve(static_cast<std::size_t>(st.st_size));
  char tmp[256];
  while (true) {
    const ssize_t n = read(fd, tmp, sizeof(tmp));
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      error_out = "Failed reading token file";
      return false;
    }
    if (n == 0) break;
    if (buf.size() + static_cast<std::size_t>(n) > 1025) {
      close(fd);
      error_out = "Token file exceeds maximum supported size";
      return false;
    }
    buf.append(tmp, static_cast<std::size_t>(n));
  }
  close(fd);
  while (!buf.empty() && (buf.back() == '\n' || buf.back() == '\r')) {
    buf.pop_back();
  }
  if (buf.empty()) {
    error_out = "Token file is empty";
    return false;
  }
  if (buf.size() > 1024 || contains_crlf_or_nul(buf)) {
    error_out = "Token file contains invalid characters";
    return false;
  }
  token_out = std::move(buf);
  return true;
}

bool clear_secret_token_file(const std::string& path, std::string& error_out) {
  error_out.clear();
  if (path.empty() || path.find('\0') != std::string::npos) {
    error_out = "Invalid token file path";
    return false;
  }
  struct stat st {};
  if (lstat(path.c_str(), &st) != 0) {
    if (errno == ENOENT) return true;
    error_out = "Unable to inspect token file";
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    error_out = "Refusing to remove symlink or non-regular token file";
    return false;
  }
  if (std::remove(path.c_str()) != 0) {
    error_out = "Failed removing token file";
    return false;
  }
  return true;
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
  if (const std::string mode_s = lower_copy(root.get_string("active_provider")); !mode_s.empty()) {
    ProviderTargetMode parsed_mode = cfg.active_target_mode;
    if (parse_provider_target_mode(mode_s, parsed_mode)) {
      cfg.active_target_mode = parsed_mode;
    }
  }

  if (const auto* rem = root.get("remote_host"); rem && rem->is_object()) {
    cfg.remote_host.enabled = get_bool_or(*rem, "enabled", cfg.remote_host.enabled);
    if (rem->get("host") && rem->get("host")->is_string()) {
      cfg.remote_host.host = rem->get_string("host");
    }
    cfg.remote_host.port = static_cast<std::uint16_t>(
        get_int_or(*rem, "port", static_cast<int>(cfg.remote_host.port), 1, 65535));
    if (rem->get("path_prefix") && rem->get("path_prefix")->is_string()) {
      cfg.remote_host.path_prefix = rem->get_string("path_prefix");
    }
    if (rem->get("model") && rem->get("model")->is_string()) {
      cfg.remote_host.model = rem->get_string("model");
    }
    if (const std::string key_env = rem->get_string("api_key_env"); !key_env.empty()) {
      cfg.remote_host.api_key_env = key_env;
    }
    cfg.remote_host.connect_timeout_ms =
        get_int_or(*rem, "connect_timeout_ms", cfg.remote_host.connect_timeout_ms, 500, 60000);
    cfg.remote_host.write_timeout_ms =
        get_int_or(*rem, "write_timeout_ms", cfg.remote_host.write_timeout_ms, 500, 60000);
    cfg.remote_host.header_timeout_ms =
        get_int_or(*rem, "header_timeout_ms", cfg.remote_host.header_timeout_ms, 500, 300000);
    cfg.remote_host.stream_idle_timeout_ms =
        get_int_or(*rem, "stream_idle_timeout_ms", cfg.remote_host.stream_idle_timeout_ms, 500, 300000);
    cfg.remote_host.temperature =
        std::clamp(get_number_or(*rem, "temperature", cfg.remote_host.temperature), 0.0, 2.0);
    cfg.remote_host.has_top_p = get_bool_or(*rem, "has_top_p", cfg.remote_host.has_top_p);
    cfg.remote_host.top_p =
        std::clamp(get_number_or(*rem, "top_p", cfg.remote_host.top_p), 0.0, 1.0);
    cfg.remote_host.has_repeat_penalty =
        get_bool_or(*rem, "has_repeat_penalty", cfg.remote_host.has_repeat_penalty);
    cfg.remote_host.repeat_penalty =
        std::clamp(get_number_or(*rem, "repeat_penalty", cfg.remote_host.repeat_penalty), 0.5, 2.0);
    cfg.remote_host.max_tokens =
        get_int_or(*rem, "max_tokens", cfg.remote_host.max_tokens, 1, 4096);
    sanitize_remote_host_config(cfg.remote_host);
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

  RemoteHostConfig clean_remote = cfg.remote_host;
  sanitize_remote_host_config(clean_remote);
  // Explicitly omit any api_key fields so secrets are never written to disk.
  auto rem = json::Value::make_object({
      {"enabled", json::Value::make_bool(clean_remote.enabled)},
      {"host", json::Value::make_string(clean_remote.host)},
      {"port", json::Value::make_number(static_cast<double>(clean_remote.port))},
      {"path_prefix", json::Value::make_string(clean_remote.path_prefix)},
      {"model", json::Value::make_string(clean_remote.model)},
      {"api_key_env", json::Value::make_string(clean_remote.api_key_env)},
      {"connect_timeout_ms",
       json::Value::make_number(static_cast<double>(clean_remote.connect_timeout_ms))},
      {"write_timeout_ms",
       json::Value::make_number(static_cast<double>(clean_remote.write_timeout_ms))},
      {"header_timeout_ms",
       json::Value::make_number(static_cast<double>(clean_remote.header_timeout_ms))},
      {"stream_idle_timeout_ms",
       json::Value::make_number(static_cast<double>(clean_remote.stream_idle_timeout_ms))},
      {"temperature", json::Value::make_number(clean_remote.temperature)},
      {"has_top_p", json::Value::make_bool(clean_remote.has_top_p)},
      {"top_p", json::Value::make_number(clean_remote.top_p)},
      {"has_repeat_penalty", json::Value::make_bool(clean_remote.has_repeat_penalty)},
      {"repeat_penalty", json::Value::make_number(clean_remote.repeat_penalty)},
      {"max_tokens", json::Value::make_number(static_cast<double>(clean_remote.max_tokens))},
  });

  auto root = json::Value::make_object({
      {"model_preset", json::Value::make_string(cfg.model_preset)},
      {"memory_path", json::Value::make_string(cfg.memory_path)},
      {"games_path", json::Value::make_string(cfg.games_path)},
      {"conversation_id", json::Value::make_string(cfg.conversation_id)},
      {"api_key_env", json::Value::make_string(cfg.api_key_env)},
      {"knowledge_max_spoiler", json::Value::make_string(cfg.knowledge_max_spoiler)},
      {"active_provider", json::Value::make_string(to_string(cfg.active_target_mode))},
      {"remote_host", std::move(rem)},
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
