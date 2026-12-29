// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/knowledge_importer.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_set>

#include "core/json_min.hpp"

namespace orbit {

const char* to_string(KnowledgeImportFormat format) {
  switch (format) {
    case KnowledgeImportFormat::Auto: return "auto";
    case KnowledgeImportFormat::JsonPack: return "json";
    case KnowledgeImportFormat::Jsonl: return "jsonl";
    case KnowledgeImportFormat::Markdown: return "markdown";
    case KnowledgeImportFormat::PlainText: return "text";
  }
  return "auto";
}

const char* to_string(KnowledgeImportStage stage) {
  switch (stage) {
    case KnowledgeImportStage::Idle: return "idle";
    case KnowledgeImportStage::ValidatingFile: return "validating_file";
    case KnowledgeImportStage::ValidatingManifest: return "validating_manifest";
    case KnowledgeImportStage::ParsingEntries: return "parsing_entries";
    case KnowledgeImportStage::Staging: return "staging";
    case KnowledgeImportStage::CheckingDuplicatesAndHashes: return "checking_duplicates_and_hashes";
    case KnowledgeImportStage::Committing: return "committing";
    case KnowledgeImportStage::InvalidatingIndex: return "invalidating_index";
    case KnowledgeImportStage::Completed: return "completed";
    case KnowledgeImportStage::Cancelled: return "cancelled";
    case KnowledgeImportStage::Failed: return "failed";
  }
  return "idle";
}

const char* to_string(KnowledgeImportErrorCode code) {
  switch (code) {
    case KnowledgeImportErrorCode::None: return "none";
    case KnowledgeImportErrorCode::InvalidRequest: return "invalid_request";
    case KnowledgeImportErrorCode::PathUnsafe: return "path_unsafe";
    case KnowledgeImportErrorCode::FileNotFound: return "file_not_found";
    case KnowledgeImportErrorCode::UnsupportedFormat: return "unsupported_format";
    case KnowledgeImportErrorCode::FileTooLarge: return "file_too_large";
    case KnowledgeImportErrorCode::LineTooLong: return "line_too_long";
    case KnowledgeImportErrorCode::InvalidUtf8: return "invalid_utf8";
    case KnowledgeImportErrorCode::MalformedJson: return "malformed_json";
    case KnowledgeImportErrorCode::MissingField: return "missing_field";
    case KnowledgeImportErrorCode::InvalidGameId: return "invalid_game_id";
    case KnowledgeImportErrorCode::InvalidEntryId: return "invalid_entry_id";
    case KnowledgeImportErrorCode::InvalidCategory: return "invalid_category";
    case KnowledgeImportErrorCode::InvalidSpoilerLevel: return "invalid_spoiler_level";
    case KnowledgeImportErrorCode::DuplicateGame: return "duplicate_game";
    case KnowledgeImportErrorCode::DuplicateEntryId: return "duplicate_entry_id";
    case KnowledgeImportErrorCode::EntryTooLarge: return "entry_too_large";
    case KnowledgeImportErrorCode::TooManyEntries: return "too_many_entries";
    case KnowledgeImportErrorCode::HashMismatch: return "hash_mismatch";
    case KnowledgeImportErrorCode::ManifestIncompatible: return "manifest_incompatible";
    case KnowledgeImportErrorCode::ChunkSizeInvalid: return "chunk_size_invalid";
    case KnowledgeImportErrorCode::MemoryPressure: return "memory_pressure";
    case KnowledgeImportErrorCode::Cancelled: return "cancelled";
    case KnowledgeImportErrorCode::StorageError: return "storage_error";
    case KnowledgeImportErrorCode::IoError: return "io_error";
  }
  return "none";
}

namespace {

std::atomic<std::uint64_t> g_import_seq{1};

std::int64_t now_epoch_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string join_path(const std::string& base, const std::string& leaf) {
  if (base.empty()) return leaf;
  if (base.back() == '/') return base + leaf;
  return base + "/" + leaf;
}

std::string normalize_path_trim_slash(std::string p) {
  while (p.size() > 1 && p.back() == '/') p.pop_back();
  return p;
}

std::string ascii_lower(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(static_cast<char>(c));
    }
  }
  return out;
}

std::string path_basename(const std::string& p) {
  const std::size_t pos = p.find_last_of('/');
  return (pos == std::string::npos) ? p : p.substr(pos + 1);
}

std::string strip_extension(const std::string& filename) {
  const std::size_t dot = filename.find_last_of('.');
  if (dot == std::string::npos || dot == 0) return filename;
  return filename.substr(0, dot);
}

std::string file_extension_lower(const std::string& path) {
  const std::string base = path_basename(path);
  const std::size_t dot = base.find_last_of('.');
  if (dot == std::string::npos || dot + 1 >= base.size()) return {};
  return ascii_lower(base.substr(dot));
}

bool has_path_traversal_segment(const std::string& path) {
  if (path.find('\0') != std::string::npos || path.find('\\') != std::string::npos) {
    return true;
  }
  std::size_t i = 0;
  while (i < path.size()) {
    while (i < path.size() && path[i] == '/') ++i;
    const std::size_t start = i;
    while (i < path.size() && path[i] != '/') ++i;
    const std::size_t len = i - start;
    if (len == 2 && path[start] == '.' && path[start + 1] == '.') return true;
  }
  return false;
}

std::string trim_ascii_ws(const std::string& s) {
  std::size_t b = 0;
  while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  std::size_t e = s.size();
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

std::string truncate_utf8_safe(const std::string& s, std::size_t max_bytes) {
  if (s.size() <= max_bytes) return s;
  std::size_t cut = max_bytes;
  // Walk back past UTF-8 continuation bytes (10xxxxxx).
  while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u) {
    --cut;
  }
  return s.substr(0, cut);
}

// ---------------------------------------------------------------------------
// Streaming FIPS 180-4 SHA-256 (identical digest to compute_sha256_hex()).
// ---------------------------------------------------------------------------
class StreamingSha256 {
 public:
  StreamingSha256() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
  }

  void update(const std::uint8_t* data, std::size_t len) {
    for (std::size_t i = 0; i < len; ++i) {
      buf_[buf_len_++] = data[i];
      if (buf_len_ == 64) {
        transform(buf_);
        bit_len_ += 512;
        buf_len_ = 0;
      }
    }
  }

  void update(const std::string& s) {
    update(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
  }

  std::string final_hex() {
    std::uint8_t hash[32];
    finalize(hash);
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (std::uint8_t b : hash) {
      out.push_back(kHex[(b >> 4) & 0x0Fu]);
      out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
  }

 private:
  static inline std::uint32_t rotr(std::uint32_t x, std::uint32_t n) {
    return (x >> n) | (x << (32u - n));
  }

  void transform(const std::uint8_t block[64]) {
    static constexpr std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    std::uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
             (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
             (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
             static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
    for (int i = 0; i < 64; ++i) {
      const std::uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const std::uint32_t ch = (e & f) ^ ((~e) & g);
      const std::uint32_t t1 = h + S1 + ch + k[i] + w[i];
      const std::uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t t2 = S0 + maj;
      h = g; g = f; f = e; e = d + t1;
      d = c; c = b; b = a; a = t1 + t2;
    }
    state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
    state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
  }

  void finalize(std::uint8_t out[32]) {
    bit_len_ += static_cast<std::uint64_t>(buf_len_) * 8u;
    buf_[buf_len_++] = 0x80u;
    if (buf_len_ > 56) {
      while (buf_len_ < 64) buf_[buf_len_++] = 0;
      transform(buf_);
      buf_len_ = 0;
    }
    while (buf_len_ < 56) buf_[buf_len_++] = 0;
    for (int i = 7; i >= 0; --i) {
      buf_[buf_len_++] = static_cast<std::uint8_t>((bit_len_ >> (i * 8)) & 0xFFu);
    }
    transform(buf_);
    for (int i = 0; i < 8; ++i) {
      out[i * 4] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xFFu);
      out[i * 4 + 1] = static_cast<std::uint8_t>((state_[i] >> 16) & 0xFFu);
      out[i * 4 + 2] = static_cast<std::uint8_t>((state_[i] >> 8) & 0xFFu);
      out[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xFFu);
    }
  }

  std::uint32_t state_[8] = {};
  std::uint8_t buf_[64] = {};
  std::size_t buf_len_ = 0;
  std::uint64_t bit_len_ = 0;
};

// ---------------------------------------------------------------------------
// PS5-safe file & RAII helpers (O_NOFOLLOW | O_NONBLOCK + fstat; no lstat).
// ---------------------------------------------------------------------------
struct ScopedFd {
  int fd = -1;
  explicit ScopedFd(int f = -1) : fd(f) {}
  ~ScopedFd() {
    if (fd >= 0) ::close(fd);
  }
  ScopedFd(const ScopedFd&) = delete;
  ScopedFd& operator=(const ScopedFd&) = delete;
  int release() {
    const int f = fd;
    fd = -1;
    return f;
  }
};

void remove_tree_best_effort(const std::string& path) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int dfd = ::open(path.c_str(), flags);
  if (dfd < 0) {
    ::unlink(path.c_str());
    return;
  }
  DIR* dir = ::fdopendir(dfd);
  if (!dir) {
    ::close(dfd);
    ::rmdir(path.c_str());
    return;
  }
  while (struct dirent* ent = ::readdir(dir)) {
    if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
    const std::string child = join_path(path, ent->d_name);
    if (::unlink(child.c_str()) != 0) {
      if (errno == EISDIR || errno == EPERM) {
        remove_tree_best_effort(child);
      }
    }
  }
  ::closedir(dir);
  ::rmdir(path.c_str());
}

struct ScopedTempDir {
  std::string path;
  bool active = false;
  void set(std::string p) {
    path = std::move(p);
    active = true;
  }
  ~ScopedTempDir() {
    if (active && !path.empty()) {
      remove_tree_best_effort(path);
    }
  }
  void cleanup_now() {
    if (active && !path.empty()) {
      remove_tree_best_effort(path);
      active = false;
      path.clear();
    }
  }
};

bool write_all_fd(int fd, const char* data, std::size_t len) {
  std::size_t written = 0;
  while (written < len) {
    const ssize_t n = ::write(fd, data + written, len - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    written += static_cast<std::size_t>(n);
  }
  return true;
}

bool verify_real_dir_safe(const std::string& path) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  ScopedFd dfd(::open(path.c_str(), flags));
  if (dfd.fd < 0) return false;
  struct stat st = {};
  return ::fstat(dfd.fd, &st) == 0 && S_ISDIR(st.st_mode);
}

// Walks each directory prefix safely without following symlinks.
bool verify_no_symlink_components(const std::string& path, bool is_final_dir) {
  if (path.empty() || has_path_traversal_segment(path)) return false;
  const bool abs = (path[0] == '/');
  std::string cur = abs ? "/" : "";
  std::size_t i = abs ? 1 : 0;
  while (i < path.size()) {
    while (i < path.size() && path[i] == '/') ++i;
    if (i >= path.size()) break;
    const std::size_t start = i;
    while (i < path.size() && path[i] != '/') ++i;
    const std::string seg = path.substr(start, i - start);
    if (seg == ".") continue;
    const bool is_last = (i >= path.size());
    cur = (cur == "/") ? ("/" + seg) : (cur.empty() ? seg : (cur + "/" + seg));
    if (!is_last || is_final_dir) {
      if (!verify_real_dir_safe(cur)) return false;
    }
  }
  return true;
}

bool ensure_dir_safe(const std::string& path) {
  if (path.empty() || has_path_traversal_segment(path)) return false;
  const std::string norm = normalize_path_trim_slash(path);
  const bool abs = (norm[0] == '/');
  std::string cur = abs ? "/" : "";
  std::size_t i = abs ? 1 : 0;
  while (i < norm.size()) {
    while (i < norm.size() && norm[i] == '/') ++i;
    if (i >= norm.size()) break;
    const std::size_t start = i;
    while (i < norm.size() && norm[i] != '/') ++i;
    const std::string seg = norm.substr(start, i - start);
    if (seg == ".") continue;
    cur = (cur == "/") ? ("/" + seg) : (cur.empty() ? seg : (cur + "/" + seg));
    if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) return false;
    if (!verify_real_dir_safe(cur)) return false;
  }
  return verify_real_dir_safe(norm);
}

void add_error(KnowledgeImportResult& res,
               const KnowledgeImportLimits& limits,
               KnowledgeImportErrorCode code,
               std::size_t line_or_chunk,
               const std::string& field,
               const std::string& message) {
  if (res.primary_error == KnowledgeImportErrorCode::None) {
    res.primary_error = code;
  }
  if (res.errors.size() < limits.max_errors_recorded) {
    res.errors.push_back(KnowledgeImportError{code, line_or_chunk, field, message});
  }
}

void emit_progress(const KnowledgeImportRequest& req,
                   KnowledgeImportStage stage,
                   std::uint64_t bytes_done,
                   std::uint64_t total_bytes,
                   std::uint64_t entries_done,
                   std::uint64_t total_entries,
                   bool finished = false) {
  if (!req.on_progress) return;
  KnowledgeImportProgress p;
  p.stage = stage;
  p.bytes_processed = bytes_done;
  p.total_bytes = total_bytes;
  p.entries_processed = entries_done;
  p.total_entries_estimate = total_entries;
  p.finished = finished;
  req.on_progress(p);
}

bool is_cancelled(const KnowledgeImportRequest& req, const std::atomic<bool>& internal_cancel) {
  if (internal_cancel.load(std::memory_order_acquire)) return true;
  if (req.cancel_flag && req.cancel_flag->load(std::memory_order_acquire)) return true;
  return false;
}

bool check_abort(const KnowledgeImportRequest& req,
                 const std::atomic<bool>& internal_cancel,
                 ResourceManager* rm,
                 const KnowledgeImportLimits& limits,
                 KnowledgeImportResult& res,
                 std::uint64_t total_bytes,
                 std::uint64_t entries_done) {
  if (is_cancelled(req, internal_cancel)) {
    res.cancelled = true;
    res.final_stage = KnowledgeImportStage::Cancelled;
    add_error(res, limits, KnowledgeImportErrorCode::Cancelled, 0, {}, "Import cancelled");
    res.summary = "Import cancelled safely; temporary files cleaned up.";
    emit_progress(req, KnowledgeImportStage::Cancelled, res.bytes_read, total_bytes,
                  entries_done, 0, true);
    return true;
  }
  if (rm && rm->pressure_level() == PressureLevel::Critical) {
    res.aborted_memory_pressure = true;
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits, KnowledgeImportErrorCode::MemoryPressure, 0, {},
              "Import aborted due to critical memory pressure");
    res.summary = "Import aborted safely under critical memory pressure.";
    emit_progress(req, KnowledgeImportStage::Failed, res.bytes_read, total_bytes,
                  entries_done, 0, true);
    return true;
  }
  return false;
}

bool is_hex_sha256(const std::string& s) {
  if (s.size() != 64) return false;
  for (unsigned char c : s) {
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
      return false;
    }
  }
  return true;
}

KnowledgeImportFormat detect_format(const KnowledgeImportRequest& req, const std::string& resolved) {
  if (req.format != KnowledgeImportFormat::Auto) return req.format;
  const std::string ext = file_extension_lower(resolved);
  if (ext == ".json") return KnowledgeImportFormat::JsonPack;
  if (ext == ".jsonl" || ext == ".ndjson") return KnowledgeImportFormat::Jsonl;
  if (ext == ".md" || ext == ".markdown") return KnowledgeImportFormat::Markdown;
  if (ext == ".txt" || ext == ".text") return KnowledgeImportFormat::PlainText;
  return KnowledgeImportFormat::Auto;
}

// Strict integer reader matching knowledge_store.cpp semantics.
bool read_strict_int(const json::Value& v, int& out) {
  if (!v.is_number() || !std::isfinite(v.num_val)) return false;
  if (std::floor(v.num_val) != v.num_val) return false;
  if (v.num_val < static_cast<double>(std::numeric_limits<int>::min()) ||
      v.num_val > static_cast<double>(std::numeric_limits<int>::max())) {
    return false;
  }
  out = static_cast<int>(v.num_val);
  return true;
}

bool read_strict_u32(const json::Value& v, std::uint32_t& out) {
  if (!v.is_number() || !std::isfinite(v.num_val) || v.num_val < 0.0) return false;
  if (std::floor(v.num_val) != v.num_val ||
      v.num_val > static_cast<double>(std::numeric_limits<std::uint32_t>::max())) {
    return false;
  }
  out = static_cast<std::uint32_t>(v.num_val);
  return true;
}

std::string serialize_entry_jsonl_line(const KnowledgeEntry& e) {
  std::vector<json::Value> tags;
  tags.reserve(e.tags.size());
  for (const auto& t : e.tags) tags.push_back(json::Value::make_string(t));
  const auto obj = json::Value::make_object({
      {"id", json::Value::make_string(e.id)},
      {"game_id", json::Value::make_string(e.game_id)},
      {"title", json::Value::make_string(e.title)},
      {"content", json::Value::make_string(e.content)},
      {"category", json::Value::make_string(to_string(e.category))},
      {"tags", json::Value::make_array(std::move(tags))},
      {"spoiler_level", json::Value::make_number(static_cast<double>(static_cast<int>(e.spoiler_level)))},
      {"source", json::Value::make_string(e.source)},
      {"content_hash", json::Value::make_string(e.content_hash)},
      {"chunk_index", json::Value::make_number(static_cast<double>(e.chunk_index))},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(e.updated_at_ms))},
  });
  return json::stringify(obj) + "\n";
}

bool parse_strict_category(const json::Value& v, KnowledgeCategory& out) {
  if (!v.is_string()) return false;
  return parse_knowledge_category(v.str_val, out);
}

bool parse_strict_spoiler(const json::Value& v, SpoilerLevel& out) {
  if (v.is_string()) {
    return parse_spoiler_level(v.str_val, out);
  }
  if (v.is_number()) {
    int n = 0;
    if (!read_strict_int(v, n)) return false;
    return parse_spoiler_level(n, out);
  }
  return false;
}

bool validate_tags_strict(const std::vector<std::string>& tags,
                          const KnowledgeImportLimits& limits,
                          KnowledgeImportResult& res,
                          std::size_t line_or_chunk,
                          const std::string& field) {
  if (tags.size() > kMaxTagCount) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidRequest, line_or_chunk, field,
              "Tag count exceeds kMaxTagCount (" + std::to_string(kMaxTagCount) + ")");
    return false;
  }
  for (const auto& t : tags) {
    std::string utf8_err;
    if (t.empty() || t.size() > kMaxTagLength || !is_valid_utf8(t, false, &utf8_err)) {
      add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, line_or_chunk, field,
                "Invalid tag value: " + (utf8_err.empty() ? "empty or oversized" : utf8_err));
      return false;
    }
  }
  return true;
}

bool validate_entry_object(const json::Value& obj,
                           const std::string& expected_game_id,
                           const KnowledgeImportRequest& req,
                           const KnowledgeImportLimits& limits,
                           std::size_t line_or_chunk,
                           std::int64_t ts_ms,
                           KnowledgeEntry& out,
                           KnowledgeImportResult& res) {
  if (!obj.is_object()) {
    add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, {},
              "Entry must be a JSON object");
    return false;
  }

  const auto* id_v = obj.get("id");
  if (!id_v || !id_v->is_string() || id_v->str_val.empty()) {
    add_error(res, limits, KnowledgeImportErrorCode::MissingField, line_or_chunk, "id",
              "Missing required string field: id");
    return false;
  }
  std::string err;
  if (!is_valid_entry_id(id_v->str_val, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidEntryId, line_or_chunk, "id", err);
    return false;
  }

  if (const auto* gid_v = obj.get("game_id")) {
    if (!gid_v->is_string() || gid_v->str_val != expected_game_id) {
      add_error(res, limits, KnowledgeImportErrorCode::ManifestIncompatible, line_or_chunk,
                "game_id", "Entry game_id does not match target game_id");
      return false;
    }
  }

  const auto* title_v = obj.get("title");
  if (!title_v || !title_v->is_string() || title_v->str_val.empty()) {
    add_error(res, limits, KnowledgeImportErrorCode::MissingField, line_or_chunk, "title",
              "Missing required string field: title");
    return false;
  }
  if (title_v->str_val.size() > kMaxTitleLength) {
    add_error(res, limits, KnowledgeImportErrorCode::EntryTooLarge, line_or_chunk, "title",
              "Entry title exceeds kMaxTitleLength");
    return false;
  }
  if (!is_valid_utf8(title_v->str_val, false, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, line_or_chunk, "title", err);
    return false;
  }

  const auto* content_v = obj.get("content");
  if (!content_v || !content_v->is_string() || content_v->str_val.empty()) {
    add_error(res, limits, KnowledgeImportErrorCode::MissingField, line_or_chunk, "content",
              "Missing required string field: content");
    return false;
  }
  if (content_v->str_val.size() > limits.max_entry_content_bytes ||
      content_v->str_val.size() > kMaxEntryContentBytes) {
    add_error(res, limits, KnowledgeImportErrorCode::EntryTooLarge, line_or_chunk, "content",
              "Entry content exceeds max_entry_content_bytes");
    return false;
  }
  if (!is_valid_utf8(content_v->str_val, true, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, line_or_chunk, "content", err);
    return false;
  }

  KnowledgeCategory cat = req.default_category;
  if (const auto* cat_v = obj.get("category")) {
    if (!parse_strict_category(*cat_v, cat)) {
      add_error(res, limits, KnowledgeImportErrorCode::InvalidCategory, line_or_chunk, "category",
                "Invalid knowledge category");
      return false;
    }
  }

  SpoilerLevel spoiler = req.default_spoiler_level;
  if (const auto* sp_v = obj.get("spoiler_level")) {
    if (!parse_strict_spoiler(*sp_v, spoiler)) {
      add_error(res, limits, KnowledgeImportErrorCode::InvalidSpoilerLevel, line_or_chunk,
                "spoiler_level", "Invalid spoiler_level (expected none/mid/late or 0/1/2)");
      return false;
    }
  }

  std::vector<std::string> tags;
  if (const auto* tags_v = obj.get("tags")) {
    if (!tags_v->is_array()) {
      add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, "tags",
                "tags must be an array of strings");
      return false;
    }
    for (const auto& t : tags_v->arr_val) {
      if (!t.is_string()) {
        add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, "tags",
                  "tag elements must be strings");
        return false;
      }
      tags.push_back(t.str_val);
    }
    if (!validate_tags_strict(tags, limits, res, line_or_chunk, "tags")) return false;
  }

  std::string source = req.source;
  if (const auto* src_v = obj.get("source")) {
    if (!src_v->is_string()) {
      add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, "source",
                "source must be a string");
      return false;
    }
    source = src_v->str_val;
  }
  if (source.size() > kMaxSourceLength || (!source.empty() && !is_valid_utf8(source, false, &err))) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, line_or_chunk, "source",
              "Invalid or oversized source field");
    return false;
  }

  std::uint32_t chunk_index = 0;
  if (const auto* ci_v = obj.get("chunk_index")) {
    if (!read_strict_u32(*ci_v, chunk_index)) {
      add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, "chunk_index",
                "chunk_index must be a non-negative integer");
      return false;
    }
  }

  const std::string computed_hash = compute_sha256_hex(content_v->str_val);
  if (const auto* hash_v = obj.get("content_hash")) {
    if (!hash_v->is_string()) {
      add_error(res, limits, KnowledgeImportErrorCode::MalformedJson, line_or_chunk, "content_hash",
                "content_hash must be a string");
      return false;
    }
    if (!hash_v->str_val.empty()) {
      if (ascii_lower(hash_v->str_val) != computed_hash) {
        add_error(res, limits, KnowledgeImportErrorCode::HashMismatch, line_or_chunk,
                  "content_hash", "Entry content_hash does not match content SHA-256");
        return false;
      }
    }
  }

  out = KnowledgeEntry{};
  out.id = id_v->str_val;
  out.game_id = expected_game_id;
  out.title = title_v->str_val;
  out.content = content_v->str_val;
  out.category = cat;
  out.tags = std::move(tags);
  out.spoiler_level = spoiler;
  out.source = std::move(source);
  out.content_hash = computed_hash;
  out.chunk_index = chunk_index;
  out.updated_at_ms = ts_ms;
  return true;
}

bool validate_manifest_fields(const GameKnowledgeManifest& m,
                              const KnowledgeImportLimits& limits,
                              KnowledgeImportResult& res) {
  std::string err;
  if (!is_valid_game_id(m.game_id, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidGameId, 0, "game_id", err);
    return false;
  }
  if (m.display_name.empty() || m.display_name.size() > kMaxDisplayNameLength ||
      !is_valid_utf8(m.display_name, false, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::MissingField, 0, "display_name",
              "Invalid or missing display_name");
    return false;
  }
  if (m.platform.size() > kMaxPlatformLength ||
      (!m.platform.empty() && !is_valid_utf8(m.platform, false, &err))) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, 0, "platform",
              "Invalid or oversized platform");
    return false;
  }
  if (m.content_version.empty() || m.content_version.size() > kMaxVersionLength ||
      !is_valid_utf8(m.content_version, false, &err)) {
    add_error(res, limits, KnowledgeImportErrorCode::MissingField, 0, "content_version",
              "Invalid or missing content_version");
    return false;
  }
  if (m.source.size() > kMaxSourceLength ||
      (!m.source.empty() && !is_valid_utf8(m.source, false, &err))) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, 0, "source",
              "Invalid or oversized source");
    return false;
  }
  if (m.license.size() > kMaxLicenseLength ||
      (!m.license.empty() && !is_valid_utf8(m.license, false, &err))) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidUtf8, 0, "license",
              "Invalid or oversized license");
    return false;
  }
  if (m.categories.size() > kMaxCategoriesPerGame) {
    add_error(res, limits, KnowledgeImportErrorCode::InvalidRequest, 0, "categories",
              "Category count exceeds kMaxCategoriesPerGame");
    return false;
  }
  return validate_tags_strict(m.tags, limits, res, 0, "tags");
}

// Tracks unique entry IDs, streams canonical JSONL lines to the staged file,
// computes entries SHA-256, and records byte offsets without buffering the whole pack.
struct StagingWriter {
  int fd = -1;
  std::uint64_t bytes_written = 0;
  std::uint64_t entry_count = 0;
  StreamingSha256 hasher;
  std::unordered_set<std::string> seen_ids;
  std::vector<KnowledgeEntryOffset> offsets;
  std::vector<KnowledgeCategory> observed_categories;

  ~StagingWriter() {
    if (fd >= 0) ::close(fd);
  }

  bool open_new(const std::string& path) {
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    fd = ::open(path.c_str(), flags, 0600);
    return fd >= 0;
  }

  bool append_entry(const KnowledgeEntry& e,
                    const KnowledgeImportLimits& limits,
                    std::size_t line_or_chunk,
                    KnowledgeImportResult& res) {
    if (entry_count >= limits.max_entries || entry_count >= kMaxEntriesPerGame) {
      add_error(res, limits, KnowledgeImportErrorCode::TooManyEntries, line_or_chunk, "entries",
                "Entry count exceeds maximum limit");
      return false;
    }
    if (!seen_ids.insert(e.id).second) {
      ++res.duplicate_count;
      add_error(res, limits, KnowledgeImportErrorCode::DuplicateEntryId, line_or_chunk, "id",
                "Duplicate entry id: " + e.id);
      return false;
    }
    const std::string line = serialize_entry_jsonl_line(e);
    if (line.size() - 1 > limits.max_jsonl_line_bytes || line.size() - 1 > kMaxJsonlLineBytes) {
      add_error(res, limits, KnowledgeImportErrorCode::LineTooLong, line_or_chunk, "entry",
                "Serialized entry exceeds max_jsonl_line_bytes: " + e.id);
      return false;
    }
    if (bytes_written + line.size() > limits.max_entries_output_bytes ||
        bytes_written + line.size() > kMaxEntriesFileBytes) {
      add_error(res, limits, KnowledgeImportErrorCode::FileTooLarge, line_or_chunk, "entries",
                "Staged entries.jsonl exceeds max_entries_output_bytes");
      return false;
    }
    if (!write_all_fd(fd, line.data(), line.size())) {
      add_error(res, limits, KnowledgeImportErrorCode::IoError, line_or_chunk, "staging",
                std::string("Failed writing staged entry: ") + std::strerror(errno));
      return false;
    }
    KnowledgeEntryOffset off;
    off.id = e.id;
    off.byte_offset = bytes_written;
    off.byte_length = static_cast<std::uint32_t>(line.size());
    off.content_hash = e.content_hash;
    offsets.push_back(std::move(off));

    if (observed_categories.size() < kMaxCategoriesPerGame &&
        std::find(observed_categories.begin(), observed_categories.end(), e.category) ==
            observed_categories.end()) {
      observed_categories.push_back(e.category);
    }

    hasher.update(line);
    bytes_written += line.size();
    ++entry_count;
    return true;
  }

  bool sync_and_close(const KnowledgeImportLimits& limits, KnowledgeImportResult& res) {
    if (fd < 0) return false;
    if (::fsync(fd) != 0) {
      add_error(res, limits, KnowledgeImportErrorCode::IoError, 0, "staging",
                std::string("fsync staged entries failed: ") + std::strerror(errno));
      return false;
    }
    const int rc = ::close(fd);
    fd = -1;
    if (rc != 0) {
      add_error(res, limits, KnowledgeImportErrorCode::IoError, 0, "staging",
                std::string("close staged entries failed: ") + std::strerror(errno));
      return false;
    }
    return true;
  }
};

// Detects Markdown ATX headings (# .. ######) and returns level (1..6) or 0.
int parse_md_heading(const std::string& line, std::string& title_out) {
  std::size_t hashes = 0;
  while (hashes < line.size() && hashes < 6 && line[hashes] == '#') ++hashes;
  if (hashes == 0 || hashes >= line.size() || (line[hashes] != ' ' && line[hashes] != '\t')) {
    return 0;
  }
  title_out = trim_ascii_ws(line.substr(hashes + 1));
  while (!title_out.empty() && title_out.back() == '#') {
    if (title_out.size() >= 2 && title_out[title_out.size() - 2] == ' ') {
      title_out.pop_back();
      title_out = trim_ascii_ws(title_out);
    } else {
      break;
    }
  }
  return title_out.empty() ? 0 : static_cast<int>(hashes);
}

bool is_fence_delimiter(const std::string& trimmed) {
  return trimmed.rfind("```", 0) == 0 || trimmed.rfind("~~~", 0) == 0;
}

// Finds a clean split position <= max_bytes preferring sentence/whitespace
// boundaries and never splitting a multi-byte UTF-8 sequence.
std::size_t find_utf8_chunk_split(const std::string& text, std::size_t max_bytes) {
  if (text.size() <= max_bytes) return text.size();

  // First ensure cut doesn't land in the middle of a UTF-8 code point.
  std::size_t safe = max_bytes;
  while (safe > 0 && (static_cast<unsigned char>(text[safe]) & 0xC0u) == 0x80u) {
    --safe;
  }
  if (safe == 0) {
    // Single code point larger than max_bytes — advance to full code point end.
    std::size_t end = 1;
    while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) {
      ++end;
    }
    return end;
  }

  const std::size_t min_pref = safe / 2;
  // Prefer newline boundary.
  for (std::size_t i = safe; i > min_pref; --i) {
    if (text[i - 1] == '\n') return i;
  }
  // Prefer sentence boundary ('. ', '! ', '? ').
  for (std::size_t i = safe; i > min_pref + 1; --i) {
    const char prev = text[i - 2];
    if ((prev == '.' || prev == '!' || prev == '?') &&
        (text[i - 1] == ' ' || text[i - 1] == '\t')) {
      return i - 1;
    }
  }
  // Prefer whitespace boundary.
  for (std::size_t i = safe; i > min_pref; --i) {
    if (text[i - 1] == ' ' || text[i - 1] == '\t') return i;
  }
  // Hard UTF-8-safe code-point split.
  return safe;
}

std::string build_section_path(const std::vector<std::string>& stack) {
  std::string out;
  for (const auto& s : stack) {
    if (s.empty()) continue;
    if (!out.empty()) out += " > ";
    out += s;
  }
  return out;
}

std::string sanitize_stem_for_id(const std::string& raw) {
  std::string out;
  out.reserve(24);
  for (unsigned char c : raw) {
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
      out.push_back(static_cast<char>(c));
    } else if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else if (out.empty() || out.back() != '-') {
      out.push_back('-');
    }
    if (out.size() >= 24) break;
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  while (!out.empty() && (out.front() == '-' || out.front() == '_')) out.erase(out.begin());
  return out.empty() ? "doc" : out;
}

}  // namespace

std::string make_deterministic_chunk_id(const std::string& source_stem,
                                        const std::string& section_path,
                                        const std::string& content,
                                        std::uint32_t chunk_number) {
  const std::string stem = sanitize_stem_for_id(source_stem);
  StreamingSha256 h;
  h.update(source_stem);
  h.update("\n");
  h.update(section_path);
  h.update("\n");
  h.update(content);
  const std::string digest8 = h.final_hex().substr(0, 8);
  char num_buf[16];
  std::snprintf(num_buf, sizeof(num_buf), "%04u", static_cast<unsigned>(chunk_number));
  std::string id = stem + "-" + num_buf + "-" + digest8;
  if (id.size() > kMaxEntryIdLength) {
    id = id.substr(0, kMaxEntryIdLength);
  }
  return id;
}

KnowledgeImporter::KnowledgeImporter(IKnowledgeStore& store,
                                     IKnowledgeRetriever* retriever,
                                     ResourceManager* resource_manager,
                                     KnowledgeImportLimits limits)
    : store_(store),
      retriever_(retriever),
      resource_manager_(resource_manager),
      limits_(limits) {}

void KnowledgeImporter::cancel_active_import() {
  internal_cancel_.store(true, std::memory_order_release);
}

bool KnowledgeImporter::is_import_active() const {
  return active_.load(std::memory_order_acquire);
}

KnowledgeImportResult KnowledgeImporter::import_pack(const KnowledgeImportRequest& request) {
  return run_import(request, request.validate_only);
}

KnowledgeImportResult KnowledgeImporter::validate_pack(const KnowledgeImportRequest& request) {
  return run_import(request, true);
}

KnowledgeImportResult KnowledgeImporter::run_import(const KnowledgeImportRequest& request,
                                                    bool force_validate_only) {
  std::lock_guard<std::mutex> run_lock(run_mutex_);
  internal_cancel_.store(false, std::memory_order_release);
  active_.store(true, std::memory_order_release);

  struct ActiveGuard {
    std::atomic<bool>& flag;
    ~ActiveGuard() { flag.store(false, std::memory_order_release); }
  } active_guard{active_};

  KnowledgeImportResult res;
  res.validated_only = force_validate_only;
  res.final_stage = KnowledgeImportStage::ValidatingFile;

  // 1. Validate request basics & optional root confinement.
  if (request.input_path.empty()) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::InvalidRequest, 0, "input_path",
              "input_path cannot be empty");
    res.summary = "Import failed: empty input path.";
    return res;
  }
  if (has_path_traversal_segment(request.input_path)) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "input_path",
              "input_path contains unsafe traversal or separator");
    res.summary = "Import rejected: unsafe path.";
    return res;
  }
  if (!request.expected_sha256.empty() && !is_hex_sha256(request.expected_sha256)) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::InvalidRequest, 0, "expected_sha256",
              "expected_sha256 must be a 64-character hex SHA-256 digest");
    res.summary = "Import rejected: invalid expected_sha256 format.";
    return res;
  }

  std::string resolved_input = request.input_path;
  if (!request.allowed_root_dir.empty()) {
    if (has_path_traversal_segment(request.allowed_root_dir)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "allowed_root_dir",
                "allowed_root_dir contains unsafe traversal segment");
      res.summary = "Import rejected: unsafe allowed_root_dir.";
      return res;
    }
    const std::string root_norm = normalize_path_trim_slash(request.allowed_root_dir);
    if (!verify_no_symlink_components(root_norm, true)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "allowed_root_dir",
                "allowed_root_dir missing or contains symlink");
      res.summary = "Import rejected: allowed_root_dir unsafe or inaccessible.";
      return res;
    }
    if (resolved_input[0] != '/') {
      resolved_input = join_path(root_norm, resolved_input);
    }
    const std::string prefix = (root_norm == "/") ? "/" : (root_norm + "/");
    if (resolved_input.rfind(prefix, 0) != 0) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "input_path",
                "input_path escapes allowed_root_dir");
      res.summary = "Import rejected: path escapes allowed root.";
      return res;
    }
  }

  if (!verify_no_symlink_components(resolved_input, false)) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "input_path",
              "Refusing path traversing symlink or missing parent directory");
    res.summary = "Import rejected: symlink or invalid parent directory.";
    return res;
  }

  // Open input safely (O_NOFOLLOW | O_NONBLOCK + fstat; avoids lstat EPERM).
  int open_flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  open_flags |= O_NOFOLLOW;
#endif
  ScopedFd in_fd(::open(resolved_input.c_str(), open_flags));
  if (in_fd.fd < 0) {
    res.final_stage = KnowledgeImportStage::Failed;
    if (errno == ENOENT) {
      add_error(res, limits_, KnowledgeImportErrorCode::FileNotFound, 0, "input_path",
                "Input file not found: " + resolved_input);
    } else if (errno == ELOOP) {
      add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "input_path",
                "Refusing to follow symlink input file: " + resolved_input);
    } else {
      add_error(res, limits_, KnowledgeImportErrorCode::IoError, 0, "input_path",
                std::string("Cannot open input file: ") + std::strerror(errno));
    }
    res.summary = "Import failed: cannot open input file.";
    return res;
  }

  struct stat st = {};
  if (::fstat(in_fd.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "input_path",
              "Input path is not a regular file");
    res.summary = "Import rejected: non-regular input file.";
    return res;
  }

  const std::uint64_t file_size = static_cast<std::uint64_t>(st.st_size);
  if (file_size == 0) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, 0, "input_path",
              "Input file is empty");
    res.summary = "Import rejected: empty input file.";
    return res;
  }

  const KnowledgeImportFormat format = detect_format(request, resolved_input);
  if (format == KnowledgeImportFormat::Auto) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::UnsupportedFormat, 0, "format",
              "Unsupported input file extension (supported: .json, .jsonl, .md, .txt)");
    res.summary = "Import rejected: unsupported format.";
    return res;
  }

  const std::size_t size_cap = (format == KnowledgeImportFormat::JsonPack)
                                   ? std::min(limits_.max_pack_file_bytes, limits_.max_json_pack_bytes)
                                   : limits_.max_pack_file_bytes;
  if (file_size > size_cap) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::FileTooLarge, 0, "input_path",
              "Input file exceeds size cap (" + std::to_string(size_cap) + " bytes)");
    res.summary = "Import rejected: file exceeds size limit.";
    return res;
  }

  if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size, 0)) {
    return res;
  }

  // Enforce chunk size bounds for text/markdown formats and Elevated pressure limits.
  std::size_t effective_chunk_bytes =
      request.max_chunk_bytes > 0 ? request.max_chunk_bytes : limits_.default_chunk_bytes;
  if (format == KnowledgeImportFormat::Markdown || format == KnowledgeImportFormat::PlainText) {
    if (effective_chunk_bytes < limits_.min_chunk_bytes ||
        effective_chunk_bytes > limits_.max_entry_content_bytes ||
        effective_chunk_bytes > kMaxEntryContentBytes) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::ChunkSizeInvalid, 0, "max_chunk_bytes",
                "max_chunk_bytes out of valid range");
      res.summary = "Import rejected: invalid chunk size.";
      return res;
    }
  }
  if (resource_manager_ && resource_manager_->pressure_level() == PressureLevel::Elevated) {
    effective_chunk_bytes = std::min<std::size_t>(effective_chunk_bytes, 512);
    if (format == KnowledgeImportFormat::JsonPack &&
        file_size > (kDefaultKnowledgeSearchBufferBudgetBytes / 2)) {
      res.aborted_memory_pressure = true;
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::MemoryPressure, 0, "input_path",
                "Large monolithic JSON pack deferred under elevated memory pressure; use streaming JSONL");
      res.summary = "Import deferred under elevated memory pressure.";
      return res;
    }
  }

  emit_progress(request, KnowledgeImportStage::ValidatingFile, 0, file_size, 0, 0, false);

  // Prepare staging directory under <knowledge_root>/inbox/.staging_<seq> (or /tmp fallback for mock stores).
  const std::string kroot = store_.knowledge_root();
  const std::uint64_t seq = g_import_seq.fetch_add(1, std::memory_order_relaxed);
  std::string staging_dir;
  if (!kroot.empty()) {
    const std::string inbox_dir = join_path(kroot, "inbox");
    if (!ensure_dir_safe(inbox_dir)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::PathUnsafe, 0, "staging",
                "Cannot create or verify safe staging inbox directory");
      res.summary = "Import failed: staging directory unavailable.";
      return res;
    }
    staging_dir = join_path(inbox_dir, ".staging_" + std::to_string(::getpid()) + "_" +
                                           std::to_string(seq));
  } else {
    staging_dir = "/tmp/orbit_kb_stage_" + std::to_string(::getpid()) + "_" + std::to_string(seq);
  }
  if (::mkdir(staging_dir.c_str(), 0700) != 0 || !verify_real_dir_safe(staging_dir)) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::IoError, 0, "staging",
              "Failed creating staging directory");
    res.summary = "Import failed: could not create staging directory.";
    return res;
  }
  ScopedTempDir staging_guard;
  staging_guard.set(staging_dir);
  const std::string staged_entries_path = join_path(staging_dir, "entries.jsonl");

  StagingWriter writer;
  if (!writer.open_new(staged_entries_path)) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::IoError, 0, "staging",
              "Failed creating staged entries.jsonl");
    res.summary = "Import failed: could not open staging file.";
    return res;
  }

  const std::int64_t ts_ms = now_epoch_ms();
  const std::string input_basename = path_basename(resolved_input);
  const std::string input_stem = strip_extension(input_basename);
  const std::size_t read_buf_cap = std::max<std::size_t>(4096, limits_.max_parse_buffer_bytes);

  GameKnowledgeManifest manifest;
  manifest.schema_version = kKnowledgeSchemaVersion;
  manifest.game_id = request.game_id;
  manifest.display_name = request.display_name;
  manifest.platform = request.platform;
  manifest.content_version = request.content_version.empty() ? "0.1.0" : request.content_version;
  manifest.source = request.source;
  manifest.license = request.license;
  manifest.tags = request.default_tags;
  std::string expected_entries_sha;
  StreamingSha256 input_hasher;

  // 2. Parse & stage according to format.
  if (format == KnowledgeImportFormat::JsonPack) {
    res.final_stage = KnowledgeImportStage::ValidatingManifest;
    emit_progress(request, KnowledgeImportStage::ValidatingManifest, 0, file_size, 0, 0, false);

    // Bounded read (<= max_json_pack_bytes, default 4 MiB).
    std::string raw;
    raw.reserve(static_cast<std::size_t>(file_size));
    std::string buf(read_buf_cap, '\0');
    while (true) {
      if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size, 0)) {
        return res;
      }
      const ssize_t n = ::read(in_fd.fd, &buf[0], read_buf_cap);
      if (n < 0) {
        if (errno == EINTR) continue;
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::IoError, 0, "input_path",
                  std::string("read failed: ") + std::strerror(errno));
        res.summary = "Import failed while reading JSON pack.";
        return res;
      }
      if (n == 0) break;
      const std::size_t got = static_cast<std::size_t>(n);
      if (raw.size() + got > size_cap) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::FileTooLarge, 0, "input_path",
                  "JSON pack grew beyond size cap while reading");
        res.summary = "Import rejected: file exceeded size cap.";
        return res;
      }
      input_hasher.update(reinterpret_cast<const std::uint8_t*>(buf.data()), got);
      raw.append(buf.data(), got);
      res.bytes_read += got;
    }

    res.input_sha256 = input_hasher.final_hex();
    if (!request.expected_sha256.empty() && res.input_sha256 != ascii_lower(request.expected_sha256)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::HashMismatch, 0, "expected_sha256",
                "Input pack SHA-256 does not match expected_sha256");
      res.summary = "Import rejected: input SHA-256 mismatch.";
      return res;
    }

    std::string utf8_err;
    if (!is_valid_utf8(raw, true, &utf8_err)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::InvalidUtf8, 0, "input_path", utf8_err);
      res.summary = "Import rejected: invalid UTF-8 in JSON pack.";
      return res;
    }

    const auto parsed = json::parse(raw);
    raw.clear();
    raw.shrink_to_fit();
    if (!parsed.ok || !parsed.value.is_object()) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, 0, "json",
                parsed.ok ? "Top-level JSON pack must be an object" : parsed.error);
      res.summary = "Import rejected: malformed JSON pack.";
      return res;
    }

    const auto& root = parsed.value;
    if (const auto* sv = root.get("schema_version")) {
      std::uint32_t ver = 0;
      if (!read_strict_u32(*sv, ver) || ver != kKnowledgeSchemaVersion) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::ManifestIncompatible, 0,
                  "schema_version", "Unsupported pack schema_version");
        res.summary = "Import rejected: incompatible schema_version.";
        return res;
      }
    }

    const std::string pack_gid = root.get_string("game_id");
    if (pack_gid.empty()) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::MissingField, 0, "game_id",
                "JSON pack missing required field: game_id");
      res.summary = "Import rejected: missing game_id.";
      return res;
    }
    if (!request.game_id.empty() && request.game_id != pack_gid) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::ManifestIncompatible, 0, "game_id",
                "Request game_id does not match JSON pack game_id");
      res.summary = "Import rejected: game_id mismatch.";
      return res;
    }
    manifest.game_id = pack_gid;
    manifest.display_name = root.get_string("display_name", request.display_name);
    manifest.platform = root.get_string("platform", request.platform);
    manifest.content_version = root.get_string("content_version", manifest.content_version);
    manifest.source = root.get_string("source", request.source);
    manifest.license = root.get_string("license", request.license);

    if (const auto* desc_v = root.get("description")) {
      if (!desc_v->is_string() || desc_v->str_val.size() > limits_.max_description_bytes ||
          !is_valid_utf8(desc_v->str_val, true, &utf8_err)) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::InvalidUtf8, 0, "description",
                  "Invalid or oversized description field");
        res.summary = "Import rejected: invalid pack description.";
        return res;
      }
      res.description = desc_v->str_val;
    }
    if (const auto* cats_v = root.get("categories")) {
      if (!cats_v->is_array()) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, 0, "categories",
                  "categories must be an array");
        res.summary = "Import rejected: invalid categories field.";
        return res;
      }
      for (const auto& ce : cats_v->arr_val) {
        KnowledgeCategory c = KnowledgeCategory::General;
        if (!parse_strict_category(ce, c)) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::InvalidCategory, 0, "categories",
                    "Invalid category in JSON pack manifest");
          res.summary = "Import rejected: invalid category.";
          return res;
        }
        if (std::find(manifest.categories.begin(), manifest.categories.end(), c) ==
            manifest.categories.end()) {
          manifest.categories.push_back(c);
        }
      }
    }
    if (const auto* tags_v = root.get("tags")) {
      if (!tags_v->is_array()) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, 0, "tags",
                  "tags must be an array");
        res.summary = "Import rejected: invalid tags field.";
        return res;
      }
      manifest.tags.clear();
      for (const auto& te : tags_v->arr_val) {
        if (!te.is_string()) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, 0, "tags",
                    "tag elements must be strings");
          res.summary = "Import rejected: invalid tags element.";
          return res;
        }
        manifest.tags.push_back(te.str_val);
      }
    }
    if (const auto* ehash_v = root.get("expected_entries_sha256")) {
      if (!ehash_v->is_string() || (!ehash_v->str_val.empty() && !is_hex_sha256(ehash_v->str_val))) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::HashMismatch, 0,
                  "expected_entries_sha256", "Invalid expected_entries_sha256 format");
        res.summary = "Import rejected: invalid expected_entries_sha256.";
        return res;
      }
      expected_entries_sha = ascii_lower(ehash_v->str_val);
    }

    if (!validate_manifest_fields(manifest, limits_, res)) {
      res.final_stage = KnowledgeImportStage::Failed;
      res.summary = "Import rejected: manifest validation failed.";
      return res;
    }

    const auto* entries_v = root.get("entries");
    if (!entries_v || !entries_v->is_array()) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::MissingField, 0, "entries",
                "JSON pack missing required array field: entries");
      res.summary = "Import rejected: missing entries array.";
      return res;
    }
    if (entries_v->arr_val.size() > limits_.max_entries) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::TooManyEntries, 0, "entries",
                "JSON pack entry count exceeds max_entries");
      res.summary = "Import rejected: too many entries.";
      return res;
    }

    res.final_stage = KnowledgeImportStage::ParsingEntries;
    const std::uint64_t total_est = entries_v->arr_val.size();
    for (std::size_t i = 0; i < entries_v->arr_val.size(); ++i) {
      if ((i & 31u) == 0 &&
          check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size, i)) {
        return res;
      }
      KnowledgeEntry entry;
      if (!validate_entry_object(entries_v->arr_val[i], manifest.game_id, request, limits_,
                                 i + 1, ts_ms, entry, res)) {
        res.final_stage = KnowledgeImportStage::Failed;
        res.summary = "Import rejected: entry validation failed at index " + std::to_string(i + 1) + ".";
        return res;
      }
      if (!writer.append_entry(entry, limits_, i + 1, res)) {
        res.final_stage = KnowledgeImportStage::Failed;
        res.summary = "Import rejected while staging entry " + entry.id + ".";
        return res;
      }
      if ((i & 63u) == 0 || i + 1 == entries_v->arr_val.size()) {
        emit_progress(request, KnowledgeImportStage::Staging, res.bytes_read, file_size,
                      writer.entry_count, total_est, false);
      }
    }
  } else if (format == KnowledgeImportFormat::Jsonl) {
    res.final_stage = KnowledgeImportStage::ValidatingManifest;
    if (manifest.display_name.empty()) manifest.display_name = manifest.game_id;
    if (!validate_manifest_fields(manifest, limits_, res)) {
      res.final_stage = KnowledgeImportStage::Failed;
      res.summary = "Import rejected: invalid manifest metadata for JSONL import.";
      return res;
    }

    res.final_stage = KnowledgeImportStage::ParsingEntries;
    std::string buf(read_buf_cap, '\0');
    std::string pending;
    std::size_t line_no = 0;
    bool eof = false;

    auto process_line = [&](std::string line, std::size_t ln) -> bool {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty()) return true;  // Ignore empty trailing/blank lines.
      std::string utf8_err;
      if (!is_valid_utf8(line, false, &utf8_err)) {
        add_error(res, limits_, KnowledgeImportErrorCode::InvalidUtf8, ln, "line", utf8_err);
        return false;
      }
      const auto parsed = json::parse(line);
      if (!parsed.ok || !parsed.value.is_object()) {
        add_error(res, limits_, KnowledgeImportErrorCode::MalformedJson, ln, "line",
                  parsed.ok ? "JSONL line must be an object" : parsed.error);
        return false;
      }
      KnowledgeEntry entry;
      if (!validate_entry_object(parsed.value, manifest.game_id, request, limits_, ln, ts_ms,
                                 entry, res)) {
        return false;
      }
      return writer.append_entry(entry, limits_, ln, res);
    };

    while (!eof) {
      if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size,
                      writer.entry_count)) {
        return res;
      }
      const ssize_t n = ::read(in_fd.fd, &buf[0], read_buf_cap);
      if (n < 0) {
        if (errno == EINTR) continue;
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::IoError, line_no, "input_path",
                  std::string("read failed: ") + std::strerror(errno));
        res.summary = "Import failed while reading JSONL stream.";
        return res;
      }
      if (n == 0) {
        eof = true;
      } else {
        const std::size_t got = static_cast<std::size_t>(n);
        if (res.bytes_read + got > limits_.max_pack_file_bytes) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::FileTooLarge, line_no, "input_path",
                    "JSONL file grew beyond max_pack_file_bytes");
          res.summary = "Import rejected: file exceeded size cap.";
          return res;
        }
        input_hasher.update(reinterpret_cast<const std::uint8_t*>(buf.data()), got);
        res.bytes_read += got;
        pending.append(buf.data(), got);
      }

      std::size_t nl = std::string::npos;
      while ((nl = pending.find('\n')) != std::string::npos) {
        ++line_no;
        if (nl > limits_.max_jsonl_line_bytes || nl > kMaxJsonlLineBytes) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::LineTooLong, line_no, "line",
                    "JSONL line exceeds max_jsonl_line_bytes");
          res.summary = "Import rejected: line too long at line " + std::to_string(line_no) + ".";
          return res;
        }
        std::string line = pending.substr(0, nl);
        pending.erase(0, nl + 1);
        if (!process_line(std::move(line), line_no)) {
          res.final_stage = KnowledgeImportStage::Failed;
          res.summary = "Import rejected at JSONL line " + std::to_string(line_no) + ".";
          return res;
        }
        if ((writer.entry_count & 63u) == 0) {
          emit_progress(request, KnowledgeImportStage::Staging, res.bytes_read, file_size,
                        writer.entry_count, 0, false);
        }
      }
      if (!eof && pending.size() > limits_.max_jsonl_line_bytes) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::LineTooLong, line_no + 1, "line",
                  "JSONL line exceeds max_jsonl_line_bytes");
        res.summary = "Import rejected: oversized JSONL line.";
        return res;
      }
    }

    if (!pending.empty()) {
      ++line_no;
      if (pending.size() > limits_.max_jsonl_line_bytes || pending.size() > kMaxJsonlLineBytes) {
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::LineTooLong, line_no, "line",
                  "Final JSONL line exceeds max_jsonl_line_bytes");
        res.summary = "Import rejected: final line too long.";
        return res;
      }
      if (!process_line(std::move(pending), line_no)) {
        res.final_stage = KnowledgeImportStage::Failed;
        res.summary = "Import rejected at final JSONL line " + std::to_string(line_no) + ".";
        return res;
      }
    }

    res.input_sha256 = input_hasher.final_hex();
    if (!request.expected_sha256.empty() && res.input_sha256 != ascii_lower(request.expected_sha256)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::HashMismatch, 0, "expected_sha256",
                "JSONL SHA-256 does not match expected_sha256");
      res.summary = "Import rejected: input SHA-256 mismatch.";
      return res;
    }
  } else {
    // Markdown or PlainText streaming deterministic chunker.
    const bool is_md = (format == KnowledgeImportFormat::Markdown);
    res.final_stage = KnowledgeImportStage::ValidatingManifest;
    if (manifest.display_name.empty()) manifest.display_name = manifest.game_id;
    if (manifest.source.empty()) manifest.source = input_basename;
    if (!validate_manifest_fields(manifest, limits_, res)) {
      res.final_stage = KnowledgeImportStage::Failed;
      res.summary = "Import rejected: invalid manifest metadata for text import.";
      return res;
    }

    res.final_stage = KnowledgeImportStage::ParsingEntries;
    std::vector<std::string> heading_stack;
    std::string paragraph;
    std::uint32_t chunk_num = 0;
    bool in_fence = false;
    std::size_t line_no = 0;
    std::string pending;
    std::string buf(read_buf_cap, '\0');
    bool eof = false;

    auto flush_paragraph = [&]() -> bool {
      std::string text = trim_ascii_ws(paragraph);
      paragraph.clear();
      if (text.empty()) return true;

      const std::string section = build_section_path(heading_stack);
      const std::string base_title =
          !section.empty() ? truncate_utf8_safe(section, kMaxTitleLength)
                           : truncate_utf8_safe(input_stem.empty() ? "Notes" : input_stem, kMaxTitleLength);
      const std::string base_source =
          !section.empty() ? truncate_utf8_safe(input_basename + " — " + section, kMaxSourceLength)
                           : truncate_utf8_safe(manifest.source, kMaxSourceLength);

      std::size_t offset = 0;
      while (offset < text.size()) {
        if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size,
                        writer.entry_count)) {
          return false;
        }
        const std::string rem = text.substr(offset);
        std::size_t take = find_utf8_chunk_split(rem, effective_chunk_bytes);
        if (take == 0) take = rem.size();
        const std::string piece = trim_ascii_ws(rem.substr(0, take));
        offset += take;
        if (piece.empty()) continue;

        ++chunk_num;
        KnowledgeEntry entry;
        entry.id = make_deterministic_chunk_id(input_stem, section, piece, chunk_num);
        entry.game_id = manifest.game_id;
        entry.title = base_title;
        entry.content = piece;
        entry.category = request.default_category;
        entry.tags = request.default_tags;
        entry.spoiler_level = request.default_spoiler_level;
        entry.source = base_source;
        entry.content_hash = compute_sha256_hex(piece);
        entry.chunk_index = chunk_num - 1;
        entry.updated_at_ms = ts_ms;

        if (!writer.append_entry(entry, limits_, chunk_num, res)) return false;
        ++res.chunks_created;
      }
      return true;
    };

    auto process_text_line = [&](std::string line, std::size_t ln) -> bool {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::string utf8_err;
      if (!is_valid_utf8(line, true, &utf8_err)) {
        add_error(res, limits_, KnowledgeImportErrorCode::InvalidUtf8, ln, "line", utf8_err);
        return false;
      }
      const std::string trimmed = trim_ascii_ws(line);

      if (is_md && is_fence_delimiter(trimmed)) {
        in_fence = !in_fence;
        if (!paragraph.empty()) paragraph.push_back('\n');
        paragraph.append(line);
        return true;
      }

      if (is_md && !in_fence) {
        std::string htitle;
        const int hlevel = parse_md_heading(line, htitle);
        if (hlevel > 0) {
          if (!flush_paragraph()) return false;
          if (static_cast<std::size_t>(hlevel) <= heading_stack.size()) {
            heading_stack.resize(static_cast<std::size_t>(hlevel) - 1);
          }
          heading_stack.push_back(std::move(htitle));
          return true;
        }
      }

      if (trimmed.empty() && !in_fence) {
        return flush_paragraph();
      }

      // Guard paragraph buffer growth while preserving all content across splits.
      if (!paragraph.empty() && paragraph.size() + line.size() + 1 > effective_chunk_bytes * 2 &&
          !in_fence) {
        if (!flush_paragraph()) return false;
      }
      if (!paragraph.empty()) paragraph.push_back('\n');
      paragraph.append(line);
      return true;
    };

    while (!eof) {
      if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size,
                      writer.entry_count)) {
        return res;
      }
      const ssize_t n = ::read(in_fd.fd, &buf[0], read_buf_cap);
      if (n < 0) {
        if (errno == EINTR) continue;
        res.final_stage = KnowledgeImportStage::Failed;
        add_error(res, limits_, KnowledgeImportErrorCode::IoError, line_no, "input_path",
                  std::string("read failed: ") + std::strerror(errno));
        res.summary = "Import failed while reading text file.";
        return res;
      }
      if (n == 0) {
        eof = true;
      } else {
        const std::size_t got = static_cast<std::size_t>(n);
        if (res.bytes_read + got > limits_.max_pack_file_bytes) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::FileTooLarge, line_no, "input_path",
                    "Text file grew beyond max_pack_file_bytes");
          res.summary = "Import rejected: file exceeded size cap.";
          return res;
        }
        input_hasher.update(reinterpret_cast<const std::uint8_t*>(buf.data()), got);
        res.bytes_read += got;
        pending.append(buf.data(), got);
      }

      std::size_t nl = std::string::npos;
      while ((nl = pending.find('\n')) != std::string::npos) {
        ++line_no;
        if (nl > limits_.max_jsonl_line_bytes * 2) {
          res.final_stage = KnowledgeImportStage::Failed;
          add_error(res, limits_, KnowledgeImportErrorCode::LineTooLong, line_no, "line",
                    "Text line exceeds bounded line cap");
          res.summary = "Import rejected: line too long.";
          return res;
        }
        std::string line = pending.substr(0, nl);
        pending.erase(0, nl + 1);
        if (!process_text_line(std::move(line), line_no)) {
          if (!res.cancelled && !res.aborted_memory_pressure) {
            res.final_stage = KnowledgeImportStage::Failed;
            res.summary = "Import rejected while chunking text line " + std::to_string(line_no) + ".";
          }
          return res;
        }
      }
    }

    if (!pending.empty()) {
      ++line_no;
      if (!process_text_line(std::move(pending), line_no)) {
        if (!res.cancelled && !res.aborted_memory_pressure) {
          res.final_stage = KnowledgeImportStage::Failed;
          res.summary = "Import rejected while chunking final line.";
        }
        return res;
      }
    }
    if (!flush_paragraph()) {
      if (!res.cancelled && !res.aborted_memory_pressure) {
        res.final_stage = KnowledgeImportStage::Failed;
        res.summary = "Import rejected while flushing final chunk.";
      }
      return res;
    }

    res.input_sha256 = input_hasher.final_hex();
    if (!request.expected_sha256.empty() && res.input_sha256 != ascii_lower(request.expected_sha256)) {
      res.final_stage = KnowledgeImportStage::Failed;
      add_error(res, limits_, KnowledgeImportErrorCode::HashMismatch, 0, "expected_sha256",
                "Text file SHA-256 does not match expected_sha256");
      res.summary = "Import rejected: input SHA-256 mismatch.";
      return res;
    }
  }

  // 3. Finalize staging & verify duplicate/hash checks.
  res.final_stage = KnowledgeImportStage::CheckingDuplicatesAndHashes;
  emit_progress(request, KnowledgeImportStage::CheckingDuplicatesAndHashes, res.bytes_read,
                file_size, writer.entry_count, writer.entry_count, false);

  if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size,
                  writer.entry_count)) {
    return res;
  }

  if (writer.entry_count == 0) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::MissingField, 0, "entries",
              "Pack contains zero valid entries");
    res.summary = "Import rejected: no valid knowledge entries found.";
    return res;
  }

  if (!writer.sync_and_close(limits_, res)) {
    res.final_stage = KnowledgeImportStage::Failed;
    res.summary = "Import failed finalizing staging file.";
    return res;
  }

  const std::string entries_sha256 = writer.hasher.final_hex();
  res.entries_sha256 = entries_sha256;
  res.staged_bytes = writer.bytes_written;
  res.game_id = manifest.game_id;
  res.content_version = manifest.content_version;
  res.entries_imported = writer.entry_count;

  if (!expected_entries_sha.empty() && entries_sha256 != expected_entries_sha) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::HashMismatch, 0, "expected_entries_sha256",
              "Computed entries.jsonl SHA-256 does not match expected_entries_sha256");
    res.summary = "Import rejected: entries SHA-256 mismatch.";
    return res;
  }

  if (manifest.categories.empty()) {
    manifest.categories = writer.observed_categories;
  }

  // Check duplicate game registration policy before committing.
  GameKnowledgeManifest existing_manifest;
  const bool game_exists = store_.get_manifest(manifest.game_id, existing_manifest).ok;
  if (game_exists && !request.allow_update) {
    res.final_stage = KnowledgeImportStage::Failed;
    add_error(res, limits_, KnowledgeImportErrorCode::DuplicateGame, 0, "game_id",
              "Game already exists and allow_update is false: " + manifest.game_id);
    res.summary = "Import rejected: duplicate game_id (allow_update=false).";
    return res;
  }

  if (force_validate_only) {
    staging_guard.cleanup_now();
    res.ok = true;
    res.updated_existing = game_exists;
    res.final_stage = KnowledgeImportStage::Completed;
    res.summary = "Validation passed (" + std::to_string(res.entries_imported) + " entries).";
    emit_progress(request, KnowledgeImportStage::Completed, res.bytes_read, file_size,
                  res.entries_imported, res.entries_imported, true);
    return res;
  }

  // 4. Atomic staged commit into IKnowledgeStore.
  if (check_abort(request, internal_cancel_, resource_manager_, limits_, res, file_size,
                  res.entries_imported)) {
    return res;
  }

  res.final_stage = KnowledgeImportStage::Committing;
  emit_progress(request, KnowledgeImportStage::Committing, res.bytes_read, file_size,
                res.entries_imported, res.entries_imported, false);

  bool replaced = false;
  manifest.input_sha256 = res.input_sha256;
  auto cr = store_.commit_staged_pack(manifest, staged_entries_path, entries_sha256,
                                      writer.entry_count, writer.offsets, request.allow_update,
                                      &replaced);
  if (!cr.ok) {
    res.final_stage = KnowledgeImportStage::Failed;
    const auto err_code = (cr.status == KnowledgeStoreStatus::AlreadyExists)
                              ? KnowledgeImportErrorCode::DuplicateGame
                              : (cr.status == KnowledgeStoreStatus::PathUnsafe)
                                    ? KnowledgeImportErrorCode::PathUnsafe
                                    : KnowledgeImportErrorCode::StorageError;
    add_error(res, limits_, err_code, 0, "storage", cr.error);
    res.summary = "Import failed during atomic commit; existing knowledge preserved.";
    return res;
  }
  res.updated_existing = replaced;
  staging_guard.cleanup_now();

  // 5. Mark affected game's retrieval index stale ONLY after commit succeeded.
  if (retriever_) {
    res.final_stage = KnowledgeImportStage::InvalidatingIndex;
    emit_progress(request, KnowledgeImportStage::InvalidatingIndex, res.bytes_read, file_size,
                  res.entries_imported, res.entries_imported, false);
    retriever_->mark_index_stale(manifest.game_id);
    res.index_invalidated = true;
  }

  res.ok = true;
  res.final_stage = KnowledgeImportStage::Completed;
  res.summary = (replaced ? "Updated " : "Imported ") + manifest.game_id + " (" +
                std::to_string(res.entries_imported) + " entries, v" +
                manifest.content_version + ").";
  emit_progress(request, KnowledgeImportStage::Completed, res.bytes_read, file_size,
                res.entries_imported, res.entries_imported, true);
  return res;
}

}  // namespace orbit
