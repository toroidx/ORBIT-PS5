// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/memory_store_v2.hpp"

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
#include <sstream>
#include <unordered_set>

#include "core/json_min.hpp"

namespace orbit {

namespace {

std::atomic<std::uint64_t> g_mem_tmp_seq{1};

std::int64_t now_epoch_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string join_path(const std::string& base, const std::string& leaf) {
  if (base.empty()) return leaf;
  if (base.back() == '/') return base + leaf;
  return base + "/" + leaf;
}

std::string basename_of(const std::string& path) {
  const std::size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string normalize_root_path(std::string path) {
  while (path.size() > 1 && path.back() == '/') {
    path.pop_back();
  }
  return path;
}

bool ends_with(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool starts_with(const std::string& s, const std::string& prefix) {
  return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool has_path_traversal_segment(const std::string& path) {
  std::size_t i = 0;
  while (i < path.size()) {
    while (i < path.size() && path[i] == '/') ++i;
    const std::size_t start = i;
    while (i < path.size() && path[i] != '/') ++i;
    const std::size_t len = i - start;
    if (len == 2 && path[start] == '.' && path[start + 1] == '.') {
      return true;
    }
  }
  return false;
}

bool is_safe_slug(const std::string& s, std::size_t max_len) {
  if (s.empty() || s.size() > max_len) return false;
  if (s.front() == '.' || s.front() == '-' || s.front() == '_') return false;
  for (unsigned char c : s) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

std::string make_stable_legacy_id(const char* prefix,
                                  const std::string& seed,
                                  std::size_t occurrence) {
  const std::string digest = compute_sha256_hex(seed + "#" + std::to_string(occurrence));
  return std::string(prefix) + "-" + digest.substr(0, 24);
}

std::string sanitize_legacy_category(const std::string& raw) {
  std::string out;
  out.reserve(std::min<std::size_t>(raw.size(), kMaxMemoryCategoryLength));
  for (unsigned char c : raw) {
    if (out.size() >= kMaxMemoryCategoryLength) break;
    if (c >= 'A' && c <= 'Z') {
      out.push_back(static_cast<char>(std::tolower(c)));
    } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ' || c == '.') {
      if (!out.empty() && out.back() != '_') out.push_back('_');
    }
  }
  while (!out.empty() && (out.front() == '_' || out.front() == '-')) out.erase(out.begin());
  while (!out.empty() && (out.back() == '_' || out.back() == '-')) out.pop_back();
  if (out.empty()) return "general";
  return out;
}

// ---------------------------------------------------------------------------
// PS5-safe POSIX filesystem helpers (O_NOFOLLOW + fstat; avoids lstat EPERM).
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

struct ScopedTempFile {
  std::string path;
  bool active = false;
  explicit ScopedTempFile(std::string p) : path(std::move(p)), active(true) {}
  ~ScopedTempFile() {
    if (active && !path.empty()) std::remove(path.c_str());
  }
  void dismiss() { active = false; }
};

void fsync_parent_dir_best_effort(const std::string& path) {
  const std::size_t slash = path.find_last_of('/');
  const std::string dir =
      (slash == std::string::npos) ? "." : (slash == 0 ? "/" : path.substr(0, slash));
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  ScopedFd dfd(::open(dir.c_str(), flags));
  if (dfd.fd >= 0) {
    (void)::fsync(dfd.fd);
  }
}

std::string make_temp_path(const std::string& target) {
  const std::uint64_t seq = g_mem_tmp_seq.fetch_add(1, std::memory_order_relaxed);
  return target + "." + std::to_string(static_cast<unsigned long>(::getpid())) +
         "." + std::to_string(seq) + ".tmp";
}

MemoryResult write_all_fd(int fd, const char* data, std::size_t size) {
  std::size_t written = 0;
  while (written < size) {
    const ssize_t n = ::write(fd, data + written, size - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return MemoryResult::failure(MemoryStoreStatus::IoError,
                                   std::string("write failed: ") + std::strerror(errno));
    }
    if (n == 0) {
      return MemoryResult::failure(MemoryStoreStatus::IoError, "write returned 0 bytes");
    }
    written += static_cast<std::size_t>(n);
  }
  return MemoryResult::success();
}

MemoryResult read_exact_fd(int fd, std::uint64_t offset, std::size_t len, std::string& out) {
  out.clear();
  out.resize(len);
  std::size_t total = 0;
  while (total < len) {
    const ssize_t n = ::pread(fd, &out[total], len - total, static_cast<off_t>(offset + total));
    if (n < 0) {
      if (errno == EINTR) continue;
      out.clear();
      return MemoryResult::failure(MemoryStoreStatus::IoError,
                                   std::string("pread failed: ") + std::strerror(errno));
    }
    if (n == 0) {
      out.clear();
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Truncated read before expected end of file");
    }
    total += static_cast<std::size_t>(n);
  }
  return MemoryResult::success();
}

MemoryResult open_regular_readonly(const std::string& path,
                                   ScopedFd& fd_out,
                                   std::uint64_t* file_size_out = nullptr) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) {
    if (errno == ENOENT) {
      return MemoryResult::failure(MemoryStoreStatus::NotFound, "File not found: " + path);
    }
    if (errno == ELOOP) {
      return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                   "Refusing to open symlink: " + path);
    }
    return MemoryResult::failure(MemoryStoreStatus::IoError,
                                 "Cannot open " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "Path is not a regular file: " + path);
  }
  if (st.st_size < 0) {
    ::close(fd);
    return MemoryResult::failure(MemoryStoreStatus::IoError,
                                 "Invalid negative file size: " + path);
  }
  fd_out.fd = fd;
  if (file_size_out) *file_size_out = static_cast<std::uint64_t>(st.st_size);
  return MemoryResult::success();
}

MemoryResult read_bounded_file(const std::string& path,
                               std::size_t max_bytes,
                               std::string& out,
                               std::uint64_t* file_size_out = nullptr) {
  out.clear();
  ScopedFd fd;
  std::uint64_t fsize = 0;
  auto res = open_regular_readonly(path, fd, &fsize);
  if (!res.ok) return res;
  if (fsize > max_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "File exceeds bounded size limit: " + path);
  }
  if (file_size_out) *file_size_out = fsize;
  if (fsize == 0) return MemoryResult::success();
  return read_exact_fd(fd.fd, 0, static_cast<std::size_t>(fsize), out);
}

MemoryResult verify_real_dir(const std::string& path) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) {
    if (errno == ENOENT) {
      return MemoryResult::failure(MemoryStoreStatus::NotFound, "Directory not found: " + path);
    }
    if (errno == ELOOP || errno == ENOTDIR) {
      return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                   "Refusing symlink or non-directory path: " + path);
    }
    return MemoryResult::failure(MemoryStoreStatus::IoError,
                                 "Cannot open directory " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  const bool ok = (::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode));
  ::close(fd);
  if (!ok) {
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "Path is not a real directory: " + path);
  }
  return MemoryResult::success();
}

MemoryResult ensure_dir_safe(const std::string& path) {
  if (path.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Empty directory path");
  }
  if (has_path_traversal_segment(path)) {
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "Directory path contains traversal segment: " + path);
  }
  const std::string norm = normalize_root_path(path);
  std::string cur;
  cur.reserve(norm.size());
  std::size_t i = 0;
  if (norm[0] == '/') {
    cur = "/";
    i = 1;
  }
  while (i < norm.size()) {
    const std::size_t slash = norm.find('/', i);
    const std::string seg =
        (slash == std::string::npos) ? norm.substr(i) : norm.substr(i, slash - i);
    i = (slash == std::string::npos) ? norm.size() : slash + 1;
    if (seg.empty()) continue;
    cur = (cur == "/" || cur.empty()) ? (cur + seg) : (cur + "/" + seg);
    if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
      return MemoryResult::failure(MemoryStoreStatus::IoError,
                                   "mkdir failed for " + cur + ": " + std::strerror(errno));
    }
    auto v = verify_real_dir(cur);
    if (!v.ok) return v;
  }
  return verify_real_dir(norm);
}

MemoryResult write_temp_file_synced(const std::string& target_path,
                                    const std::string& payload,
                                    std::string& tmp_path_out) {
  tmp_path_out.clear();
  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::string candidate = make_temp_path(target_path);
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(candidate.c_str(), flags, 0600);
    if (fd < 0) {
      if (errno == EEXIST) continue;
      if (errno == ELOOP) {
        return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                     "Refusing to create temp file over symlink: " + candidate);
      }
      return MemoryResult::failure(
          MemoryStoreStatus::IoError,
          "Cannot create temp file " + candidate + ": " + std::strerror(errno));
    }
    ScopedFd sfd(fd);
    auto wr = write_all_fd(sfd.fd, payload.data(), payload.size());
    if (!wr.ok) {
      ::close(sfd.release());
      std::remove(candidate.c_str());
      return wr;
    }
    if (::fsync(sfd.fd) != 0) {
      const int e = errno;
      ::close(sfd.release());
      std::remove(candidate.c_str());
      return MemoryResult::failure(MemoryStoreStatus::IoError,
                                   "fsync failed for " + candidate + ": " + std::strerror(e));
    }
    if (::close(sfd.release()) != 0) {
      const int e = errno;
      std::remove(candidate.c_str());
      return MemoryResult::failure(MemoryStoreStatus::IoError,
                                   "close failed for " + candidate + ": " + std::strerror(e));
    }
    tmp_path_out = candidate;
    return MemoryResult::success();
  }
  return MemoryResult::failure(MemoryStoreStatus::IoError,
                               "Unable to allocate unique temp file for " + target_path);
}

MemoryResult reject_symlink_or_non_regular(const std::string& path, bool& exists_out) {
  exists_out = false;
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int probe = ::open(path.c_str(), flags);
  if (probe >= 0) {
    struct stat st = {};
    const bool is_reg = (::fstat(probe, &st) == 0 && S_ISREG(st.st_mode));
    ::close(probe);
    if (!is_reg) {
      return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                   "Target path is not a regular file: " + path);
    }
    exists_out = true;
    return MemoryResult::success();
  }
  if (errno == ELOOP) {
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "Refusing symlink path: " + path);
  }
  if (errno == ENOENT) {
    return MemoryResult::success();
  }
  return MemoryResult::failure(MemoryStoreStatus::IoError,
                               "Cannot inspect " + path + ": " + std::strerror(errno));
}

// Writes target atomically via exclusive temp file + fsync + optional .bak + rename + dir fsync.
MemoryResult atomic_write_file_with_backup(const std::string& target_path,
                                           const std::string& payload,
                                           std::size_t max_bytes) {
  if (payload.size() > max_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Payload exceeds max file size limit for " + target_path);
  }
  bool exists = false;
  auto chk = reject_symlink_or_non_regular(target_path, exists);
  if (!chk.ok) return chk;

  // Prepare backup copy of the existing regular file (best-effort safety check refuses symlinks).
  if (exists) {
    const std::string bak_path = target_path + ".bak";
    bool bak_exists = false;
    auto bak_chk = reject_symlink_or_non_regular(bak_path, bak_exists);
    if (!bak_chk.ok) return bak_chk;

    std::string old_bytes;
    auto rd = read_bounded_file(target_path, max_bytes, old_bytes);
    if (rd.ok) {
      std::string bak_tmp;
      auto bwr = write_temp_file_synced(bak_path, old_bytes, bak_tmp);
      if (bwr.ok) {
        ScopedTempFile bguard(bak_tmp);
        if (std::rename(bak_tmp.c_str(), bak_path.c_str()) == 0) {
          bguard.dismiss();
          fsync_parent_dir_best_effort(bak_path);
        }
      }
    }
  }

  std::string tmp_path;
  auto wr = write_temp_file_synced(target_path, payload, tmp_path);
  if (!wr.ok) return wr;
  ScopedTempFile guard(tmp_path);

  if (std::rename(tmp_path.c_str(), target_path.c_str()) != 0) {
    return MemoryResult::failure(
        MemoryStoreStatus::IoError,
        "Atomic rename failed for " + target_path + ": " + std::strerror(errno));
  }
  guard.dismiss();
  fsync_parent_dir_best_effort(target_path);
  return MemoryResult::success();
}

MemoryResult probe_dir_writable(const std::string& dir_path) {
  const std::string probe_target = join_path(dir_path, ".orbit_write_probe");
  std::string tmp_path;
  auto wr = write_temp_file_synced(probe_target, "ok\n", tmp_path);
  if (!wr.ok) return wr;
  if (::unlink(tmp_path.c_str()) != 0) {
    return MemoryResult::failure(MemoryStoreStatus::IoError,
                                 "Cannot unlink write probe " + tmp_path + ": " +
                                     std::strerror(errno));
  }
  fsync_parent_dir_best_effort(dir_path);
  return MemoryResult::success();
}

std::uint32_t count_temp_files_in_dir(const std::string& dir_path) {
  if (!verify_real_dir(dir_path).ok) return 0;
  DIR* d = ::opendir(dir_path.c_str());
  if (!d) return 0;
  std::uint32_t count = 0;
  while (dirent* ent = ::readdir(d)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    if (ends_with(name, ".tmp")) ++count;
  }
  ::closedir(d);
  return count;
}

std::uint64_t sum_regular_files_bytes_in_dir(const std::string& dir_path,
                                               std::uint32_t* file_count_out = nullptr,
                                               const std::string& required_suffix = {}) {
  if (!verify_real_dir(dir_path).ok) return 0;
  DIR* d = ::opendir(dir_path.c_str());
  if (!d) return 0;
  std::uint64_t bytes = 0;
  std::uint32_t count = 0;
  while (dirent* ent = ::readdir(d)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    if (!required_suffix.empty() && !ends_with(name, required_suffix)) continue;
    ScopedFd fd;
    std::uint64_t sz = 0;
    if (open_regular_readonly(join_path(dir_path, name), fd, &sz).ok) {
      bytes += sz;
      ++count;
    }
  }
  ::closedir(d);
  if (file_count_out) *file_count_out = count;
  return bytes;
}

std::uint64_t regular_file_size_or_zero(const std::string& path) {
  ScopedFd fd;
  std::uint64_t sz = 0;
  return open_regular_readonly(path, fd, &sz).ok ? sz : 0;
}

// ---------------------------------------------------------------------------
// JSON field helpers (strict type validation).
// ---------------------------------------------------------------------------
bool read_uint64_field(const json::Value& obj, const char* key, std::uint64_t& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_number() || !std::isfinite(v->num_val) || v->num_val < 0.0 ||
      std::floor(v->num_val) != v->num_val) {
    return false;
  }
  if (v->num_val > static_cast<double>(std::numeric_limits<std::uint64_t>::max())) {
    return false;
  }
  out = static_cast<std::uint64_t>(v->num_val);
  return true;
}

bool read_uint32_field(const json::Value& obj, const char* key, std::uint32_t& out) {
  std::uint64_t tmp = 0;
  if (!read_uint64_field(obj, key, tmp) || tmp > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  out = static_cast<std::uint32_t>(tmp);
  return true;
}

bool read_int64_field(const json::Value& obj, const char* key, std::int64_t& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_number() || !std::isfinite(v->num_val) ||
      std::floor(v->num_val) != v->num_val) {
    return false;
  }
  out = static_cast<std::int64_t>(v->num_val);
  return true;
}

bool read_bool_field(const json::Value& obj, const char* key, bool& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_bool()) return false;
  out = v->bool_val;
  return true;
}

bool read_float_unit_field(const json::Value& obj, const char* key, float& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_number() || !std::isfinite(v->num_val) || v->num_val < 0.0 || v->num_val > 1.0) {
    return false;
  }
  out = static_cast<float>(v->num_val);
  return true;
}

bool read_required_string(const json::Value& obj, const char* key, std::string& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_string()) return false;
  out = v->str_val;
  return true;
}

std::string serialize_record_line(const MemoryRecord& r) {
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(kPersistentMemorySchemaVersion))},
      {"id", json::Value::make_string(r.id)},
      {"scope", json::Value::make_string(to_string(r.scope))},
      {"game_id", json::Value::make_string(r.game_id)},
      {"conversation_id", json::Value::make_string(r.conversation_id)},
      {"category", json::Value::make_string(r.category)},
      {"text", json::Value::make_string(r.text)},
      {"created_at_ms", json::Value::make_number(static_cast<double>(r.created_at_ms))},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(r.updated_at_ms))},
      {"last_accessed_ms", json::Value::make_number(static_cast<double>(r.last_accessed_ms))},
      {"importance", json::Value::make_number(static_cast<double>(r.importance))},
      {"access_count", json::Value::make_number(static_cast<double>(r.access_count))},
      {"pinned", json::Value::make_bool(r.pinned)},
      {"content_hash", json::Value::make_string(r.content_hash)},
      {"source", json::Value::make_string(to_string(r.source))},
      {"provenance", json::Value::make_string(r.provenance)},
  });
  return json::stringify(obj);
}

MemoryResult deserialize_record_line(const std::string& line,
                                     MemoryScope expected_scope,
                                     const std::string& expected_game_id,
                                     const MemoryPolicy& policy,
                                     MemoryRecord& out) {
  if (line.size() > policy.max_jsonl_line_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "JSONL record line exceeds max length");
  }
  const auto parsed = json::parse(line);
  if (!parsed.ok || !parsed.value.is_object()) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Malformed JSONL memory record: " + parsed.error);
  }
  const auto& obj = parsed.value;
  std::uint32_t ver = 0;
  if (!read_uint32_field(obj, "schema_version", ver) || ver != kPersistentMemorySchemaVersion) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Unsupported or missing memory record schema_version");
  }

  MemoryRecord r;
  std::string scope_s;
  std::string source_s;
  if (!read_required_string(obj, "id", r.id) ||
      !read_required_string(obj, "scope", scope_s) ||
      !read_required_string(obj, "game_id", r.game_id) ||
      !read_required_string(obj, "conversation_id", r.conversation_id) ||
      !read_required_string(obj, "category", r.category) ||
      !read_required_string(obj, "text", r.text) ||
      !read_int64_field(obj, "created_at_ms", r.created_at_ms) ||
      !read_int64_field(obj, "updated_at_ms", r.updated_at_ms) ||
      !read_int64_field(obj, "last_accessed_ms", r.last_accessed_ms) ||
      !read_float_unit_field(obj, "importance", r.importance) ||
      !read_uint32_field(obj, "access_count", r.access_count) ||
      !read_bool_field(obj, "pinned", r.pinned) ||
      !read_required_string(obj, "content_hash", r.content_hash) ||
      !read_required_string(obj, "source", source_s) ||
      !read_required_string(obj, "provenance", r.provenance)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Memory record missing required field or invalid type");
  }
  if (!parse_memory_scope(scope_s, r.scope) || !parse_memory_source(source_s, r.source)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Invalid scope or source enum in memory record");
  }
  if (r.scope != expected_scope) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Memory record scope does not match owning file");
  }
  if (r.game_id != expected_game_id) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Memory record game_id does not match owning file");
  }
  auto vr = validate_memory_record(r, policy, /*require_content_hash=*/true);
  if (!vr.ok) return vr;
  out = std::move(r);
  return MemoryResult::success();
}

std::string serialize_summary_line(const EpisodicSummary& s) {
  json::Value src_ids = json::Value::make_array();
  src_ids.arr_val.reserve(s.source_message_ids.size());
  for (const auto& mid : s.source_message_ids) {
    src_ids.arr_val.push_back(json::Value::make_string(mid));
  }
  json::Value src_ts = json::Value::make_array();
  src_ts.arr_val.reserve(s.source_timestamps_ms.size());
  for (std::int64_t ts : s.source_timestamps_ms) {
    src_ts.arr_val.push_back(json::Value::make_number(static_cast<double>(ts)));
  }
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(kPersistentMemorySchemaVersion))},
      {"id", json::Value::make_string(s.id)},
      {"conversation_id", json::Value::make_string(s.conversation_id)},
      {"game_id", json::Value::make_string(s.game_id)},
      {"text", json::Value::make_string(s.text)},
      {"turn_range_start", json::Value::make_number(static_cast<double>(s.turn_range_start))},
      {"turn_range_end", json::Value::make_number(static_cast<double>(s.turn_range_end))},
      {"message_count", json::Value::make_number(static_cast<double>(s.message_count))},
      {"created_at_ms", json::Value::make_number(static_cast<double>(s.created_at_ms))},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(s.updated_at_ms))},
      {"last_accessed_ms", json::Value::make_number(static_cast<double>(s.last_accessed_ms))},
      {"importance", json::Value::make_number(static_cast<double>(s.importance))},
      {"access_count", json::Value::make_number(static_cast<double>(s.access_count))},
      {"pinned", json::Value::make_bool(s.pinned)},
      {"content_hash", json::Value::make_string(s.content_hash)},
      {"source", json::Value::make_string(to_string(s.source))},
      {"provenance", json::Value::make_string(s.provenance)},
      {"summary_category", json::Value::make_string(to_string(s.category))},
      {"source_message_ids", std::move(src_ids)},
      {"source_timestamps_ms", std::move(src_ts)},
      {"consolidation_version", json::Value::make_number(static_cast<double>(s.consolidation_version))},
      {"supersedes_id", json::Value::make_string(s.supersedes_id)},
  });
  return json::stringify(obj);
}

MemoryResult deserialize_summary_line(const std::string& line,
                                      const MemoryPolicy& policy,
                                      EpisodicSummary& out) {
  if (line.size() > policy.max_jsonl_line_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic summary line exceeds max length");
  }
  const auto parsed = json::parse(line);
  if (!parsed.ok || !parsed.value.is_object()) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Malformed JSONL episodic summary: " + parsed.error);
  }
  const auto& obj = parsed.value;
  std::uint32_t ver = 0;
  if (!read_uint32_field(obj, "schema_version", ver) || ver != kPersistentMemorySchemaVersion) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Unsupported or missing episodic summary schema_version");
  }
  EpisodicSummary s;
  std::string source_s;
  if (!read_required_string(obj, "id", s.id) ||
      !read_required_string(obj, "conversation_id", s.conversation_id) ||
      !read_required_string(obj, "game_id", s.game_id) ||
      !read_required_string(obj, "text", s.text) ||
      !read_uint64_field(obj, "turn_range_start", s.turn_range_start) ||
      !read_uint64_field(obj, "turn_range_end", s.turn_range_end) ||
      !read_uint32_field(obj, "message_count", s.message_count) ||
      !read_int64_field(obj, "created_at_ms", s.created_at_ms) ||
      !read_int64_field(obj, "updated_at_ms", s.updated_at_ms) ||
      !read_int64_field(obj, "last_accessed_ms", s.last_accessed_ms) ||
      !read_float_unit_field(obj, "importance", s.importance) ||
      !read_uint32_field(obj, "access_count", s.access_count) ||
      !read_bool_field(obj, "pinned", s.pinned) ||
      !read_required_string(obj, "content_hash", s.content_hash) ||
      !read_required_string(obj, "source", source_s) ||
      !read_required_string(obj, "provenance", s.provenance)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Episodic summary missing required field or invalid type");
  }
  if (!parse_memory_source(source_s, s.source)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Invalid source enum in episodic summary");
  }
  // Optional Phase 2.6D.3 fields (absent in pre-2.6D.3 summaries.jsonl rows).
  if (const auto* cat_v = obj.get("summary_category")) {
    if (!cat_v->is_string() || !parse_episodic_summary_category(cat_v->str_val, s.category)) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Invalid summary_category in episodic summary");
    }
  }
  if (const auto* ids_v = obj.get("source_message_ids")) {
    if (!ids_v->is_array() || ids_v->arr_val.size() > kMaxSummarySourceMessageIds) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Invalid source_message_ids array in episodic summary");
    }
    s.source_message_ids.reserve(ids_v->arr_val.size());
    for (const auto& elem : ids_v->arr_val) {
      if (!elem.is_string()) {
        return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                     "Non-string entry in source_message_ids");
      }
      s.source_message_ids.push_back(elem.str_val);
    }
  }
  if (const auto* ts_v = obj.get("source_timestamps_ms")) {
    if (!ts_v->is_array() || ts_v->arr_val.size() > kMaxSummarySourceMessageIds) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Invalid source_timestamps_ms array in episodic summary");
    }
    s.source_timestamps_ms.reserve(ts_v->arr_val.size());
    for (const auto& elem : ts_v->arr_val) {
      if (!elem.is_number() || !std::isfinite(elem.num_val) ||
          std::floor(elem.num_val) != elem.num_val) {
        return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                     "Invalid timestamp entry in source_timestamps_ms");
      }
      s.source_timestamps_ms.push_back(static_cast<std::int64_t>(elem.num_val));
    }
  }
  if (obj.get("consolidation_version") != nullptr) {
    if (!read_uint32_field(obj, "consolidation_version", s.consolidation_version)) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Invalid consolidation_version in episodic summary");
    }
  }
  if (const auto* sup_v = obj.get("supersedes_id")) {
    if (!sup_v->is_string()) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Invalid supersedes_id in episodic summary");
    }
    s.supersedes_id = sup_v->str_val;
  }
  auto vr = validate_episodic_summary(s, policy, /*require_content_hash=*/true);
  if (!vr.ok) return vr;
  out = std::move(s);
  return MemoryResult::success();
}

std::string serialize_message_line(const EpisodicMessageRecord& r) {
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(kPersistentMemorySchemaVersion))},
      {"conversation_id", json::Value::make_string(r.conversation_id)},
      {"game_id", json::Value::make_string(r.game_id)},
      {"id", json::Value::make_string(r.message.id)},
      {"role", json::Value::make_string(to_string(r.message.role))},
      {"content", json::Value::make_string(r.message.content)},
      {"timestamp_ms", json::Value::make_number(static_cast<double>(r.message.timestamp_ms))},
      {"provider_id", json::Value::make_string(r.message.provider_id)},
      {"model_id", json::Value::make_string(r.message.model_id)},
      {"is_fallback", json::Value::make_bool(r.message.is_fallback)},
      {"fallback_reason", json::Value::make_string(r.message.fallback_reason)},
      {"content_hash", json::Value::make_string(r.content_hash)},
      {"source", json::Value::make_string(to_string(r.source))},
      {"provenance", json::Value::make_string(r.provenance)},
  });
  return json::stringify(obj);
}

MemoryResult deserialize_message_line(const std::string& line,
                                      const std::string& expected_conv_id,
                                      const MemoryPolicy& policy,
                                      EpisodicMessageRecord& out) {
  if (line.size() > policy.max_jsonl_line_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic message line exceeds max length");
  }
  const auto parsed = json::parse(line);
  if (!parsed.ok || !parsed.value.is_object()) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Malformed JSONL episodic message: " + parsed.error);
  }
  const auto& obj = parsed.value;
  std::uint32_t ver = 0;
  if (!read_uint32_field(obj, "schema_version", ver) || ver != kPersistentMemorySchemaVersion) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Unsupported or missing episodic message schema_version");
  }
  EpisodicMessageRecord r;
  std::string role_s;
  std::string source_s;
  if (!read_required_string(obj, "conversation_id", r.conversation_id) ||
      !read_required_string(obj, "game_id", r.game_id) ||
      !read_required_string(obj, "id", r.message.id) ||
      !read_required_string(obj, "role", role_s) ||
      !read_required_string(obj, "content", r.message.content) ||
      !read_int64_field(obj, "timestamp_ms", r.message.timestamp_ms) ||
      !read_required_string(obj, "provider_id", r.message.provider_id) ||
      !read_required_string(obj, "model_id", r.message.model_id) ||
      !read_bool_field(obj, "is_fallback", r.message.is_fallback) ||
      !read_required_string(obj, "fallback_reason", r.message.fallback_reason) ||
      !read_required_string(obj, "content_hash", r.content_hash) ||
      !read_required_string(obj, "source", source_s) ||
      !read_required_string(obj, "provenance", r.provenance)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Episodic message missing required field or invalid type");
  }
  if (role_s == "system") {
    r.message.role = MessageRole::System;
  } else if (role_s == "user") {
    r.message.role = MessageRole::User;
  } else if (role_s == "assistant") {
    r.message.role = MessageRole::Assistant;
  } else {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Invalid role in episodic message");
  }
  if (!parse_memory_source(source_s, r.source)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Invalid source enum in episodic message");
  }
  if (r.conversation_id != expected_conv_id) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Episodic message conversation_id does not match owning file");
  }
  auto vr = validate_episodic_message_record(r, policy, /*require_content_hash=*/true);
  if (!vr.ok) return vr;
  out = std::move(r);
  return MemoryResult::success();
}

// Splits JSONL content into non-empty lines while rejecting truncated final lines
// lacking a terminating '\n'.
MemoryResult split_jsonl_lines_strict(const std::string& raw, std::vector<std::string>& lines_out) {
  lines_out.clear();
  if (raw.empty()) return MemoryResult::success();
  if (raw.back() != '\n') {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Truncated JSONL file (missing trailing newline)");
  }
  std::size_t pos = 0;
  while (pos < raw.size()) {
    const std::size_t nl = raw.find('\n', pos);
    if (nl == std::string::npos) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Truncated JSONL line detected");
    }
    const std::string line = raw.substr(pos, nl - pos);
    pos = nl + 1;
    if (line.empty()) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Unexpected blank line in strict JSONL file");
    }
    lines_out.push_back(line);
  }
  return MemoryResult::success();
}

std::string serialize_schema(const MemorySchemaMetadata& s) {
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(s.schema_version))},
      {"created_at_ms", json::Value::make_number(static_cast<double>(s.created_at_ms))},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(s.updated_at_ms))},
      {"migrated_from_v1", json::Value::make_bool(s.migrated_from_v1)},
      {"migration_verified", json::Value::make_bool(s.migration_verified)},
      {"legacy_file_sha256", json::Value::make_string(s.legacy_file_sha256)},
      {"migrated_memories_count", json::Value::make_number(static_cast<double>(s.migrated_memories_count))},
      {"migrated_messages_count", json::Value::make_number(static_cast<double>(s.migrated_messages_count))},
      {"last_compaction_ms", json::Value::make_number(static_cast<double>(s.last_compaction_ms))},
  });
  return json::stringify(obj) + "\n";
}

MemoryResult deserialize_schema(const std::string& raw, MemorySchemaMetadata& out) {
  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "Malformed schema.json: " + parsed.error);
  }
  const auto& obj = parsed.value;
  MemorySchemaMetadata s;
  if (!read_uint32_field(obj, "schema_version", s.schema_version) ||
      s.schema_version != kPersistentMemorySchemaVersion ||
      !read_int64_field(obj, "created_at_ms", s.created_at_ms) ||
      !read_int64_field(obj, "updated_at_ms", s.updated_at_ms) ||
      !read_bool_field(obj, "migrated_from_v1", s.migrated_from_v1) ||
      !read_bool_field(obj, "migration_verified", s.migration_verified) ||
      !read_required_string(obj, "legacy_file_sha256", s.legacy_file_sha256) ||
      !read_uint64_field(obj, "migrated_memories_count", s.migrated_memories_count) ||
      !read_uint64_field(obj, "migrated_messages_count", s.migrated_messages_count) ||
      !read_int64_field(obj, "last_compaction_ms", s.last_compaction_ms)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "schema.json missing required fields or unsupported version");
  }
  if (!s.legacy_file_sha256.empty() && !is_valid_sha256_hex(s.legacy_file_sha256)) {
    return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                 "schema.json has invalid legacy_file_sha256");
  }
  out = std::move(s);
  return MemoryResult::success();
}

}  // namespace

// ---------------------------------------------------------------------------
// memory_types.hpp helpers
// ---------------------------------------------------------------------------
const char* to_string(MemoryScope scope) {
  switch (scope) {
    case MemoryScope::General: return "general";
    case MemoryScope::Game: return "game";
    case MemoryScope::Episodic: return "episodic";
  }
  return "general";
}

bool parse_memory_scope(const std::string& text, MemoryScope& out) {
  if (text == "general") { out = MemoryScope::General; return true; }
  if (text == "game") { out = MemoryScope::Game; return true; }
  if (text == "episodic") { out = MemoryScope::Episodic; return true; }
  return false;
}

const char* to_string(MemorySource source) {
  switch (source) {
    case MemorySource::UserExplicit: return "user_explicit";
    case MemorySource::SlashRemember: return "slash_remember";
    case MemorySource::MigratedLegacy: return "migrated_legacy";
    case MemorySource::EpisodicConsolidation: return "episodic_consolidation";
  }
  return "user_explicit";
}

bool parse_memory_source(const std::string& text, MemorySource& out) {
  if (text == "user_explicit") { out = MemorySource::UserExplicit; return true; }
  if (text == "slash_remember") { out = MemorySource::SlashRemember; return true; }
  if (text == "migrated_legacy") { out = MemorySource::MigratedLegacy; return true; }
  if (text == "episodic_consolidation") { out = MemorySource::EpisodicConsolidation; return true; }
  return false;
}

const char* to_string(EpisodicSummaryCategory category) {
  switch (category) {
    case EpisodicSummaryCategory::General: return "general";
    case EpisodicSummaryCategory::Event: return "event";
    case EpisodicSummaryCategory::Decision: return "decision";
    case EpisodicSummaryCategory::Preference: return "preference";
    case EpisodicSummaryCategory::Progress: return "progress";
    case EpisodicSummaryCategory::Entity: return "entity";
    case EpisodicSummaryCategory::PendingAction: return "pending_action";
    case EpisodicSummaryCategory::PlanChange: return "plan_change";
    case EpisodicSummaryCategory::Outcome: return "outcome";
  }
  return "general";
}

bool parse_episodic_summary_category(const std::string& text, EpisodicSummaryCategory& out) {
  if (text == "general") { out = EpisodicSummaryCategory::General; return true; }
  if (text == "event") { out = EpisodicSummaryCategory::Event; return true; }
  if (text == "decision") { out = EpisodicSummaryCategory::Decision; return true; }
  if (text == "preference") { out = EpisodicSummaryCategory::Preference; return true; }
  if (text == "progress") { out = EpisodicSummaryCategory::Progress; return true; }
  if (text == "entity") { out = EpisodicSummaryCategory::Entity; return true; }
  if (text == "pending_action") { out = EpisodicSummaryCategory::PendingAction; return true; }
  if (text == "plan_change") { out = EpisodicSummaryCategory::PlanChange; return true; }
  if (text == "outcome") { out = EpisodicSummaryCategory::Outcome; return true; }
  return false;
}

const char* to_string(MemoryStoreStatus status) {
  switch (status) {
    case MemoryStoreStatus::Ok: return "ok";
    case MemoryStoreStatus::NotInitialized: return "not_initialized";
    case MemoryStoreStatus::MemoryOnlyFallback: return "memory_only_fallback";
    case MemoryStoreStatus::NotFound: return "not_found";
    case MemoryStoreStatus::AlreadyExists: return "already_exists";
    case MemoryStoreStatus::DuplicateContent: return "duplicate_content";
    case MemoryStoreStatus::InvalidArgument: return "invalid_argument";
    case MemoryStoreStatus::InvalidGameId: return "invalid_game_id";
    case MemoryStoreStatus::InvalidUtf8: return "invalid_utf8";
    case MemoryStoreStatus::SizeLimitExceeded: return "size_limit_exceeded";
    case MemoryStoreStatus::CorruptData: return "corrupt_data";
    case MemoryStoreStatus::PathUnsafe: return "path_unsafe";
    case MemoryStoreStatus::IoError: return "io_error";
    case MemoryStoreStatus::MigrationFailed: return "migration_failed";
  }
  return "unknown";
}

bool is_valid_conversation_id(const std::string& conv_id, std::string* reason_out) {
  if (!is_safe_slug(conv_id, kMaxConversationIdLength)) {
    if (reason_out) {
      *reason_out = "conversation_id must be 1..64 ASCII [A-Za-z0-9_-] starting with alnum";
    }
    return false;
  }
  return true;
}

bool is_valid_memory_category(const std::string& category, std::string* reason_out) {
  if (!is_safe_slug(category, kMaxMemoryCategoryLength)) {
    if (reason_out) {
      *reason_out = "category must be 1..32 ASCII [A-Za-z0-9_-] starting with alnum";
    }
    return false;
  }
  return true;
}

bool is_valid_sha256_hex(const std::string& hex) {
  if (hex.size() != 64) return false;
  for (unsigned char c : hex) {
    const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    if (!is_hex) return false;
  }
  return true;
}

float default_importance_for_source(MemorySource source) {
  switch (source) {
    case MemorySource::UserExplicit: return 0.85f;
    case MemorySource::SlashRemember: return 0.75f;
    case MemorySource::MigratedLegacy: return 0.60f;
    case MemorySource::EpisodicConsolidation: return 0.45f;
  }
  return 0.50f;
}

MemoryResult validate_memory_record(const MemoryRecord& rec,
                                    const MemoryPolicy& policy,
                                    bool require_content_hash) {
  std::string reason;
  if (!is_valid_entry_id(rec.id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid record id: " + reason);
  }
  if (rec.scope == MemoryScope::General) {
    if (!rec.game_id.empty()) {
      return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                   "General memory record must not carry a game_id");
    }
  } else if (rec.scope == MemoryScope::Game) {
    if (!is_valid_game_id(rec.game_id, &reason)) {
      return MemoryResult::failure(MemoryStoreStatus::InvalidGameId,
                                   "Invalid game_id for Game record: " + reason);
    }
  } else {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Use EpisodicSummary/EpisodicMessageRecord for Episodic scope");
  }
  if (!rec.conversation_id.empty() && !is_valid_conversation_id(rec.conversation_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid conversation_id: " + reason);
  }
  if (!is_valid_memory_category(rec.category, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid category: " + reason);
  }
  if (rec.text.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Memory text cannot be empty");
  }
  if (rec.text.size() > policy.max_text_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Memory text exceeds max_text_bytes");
  }
  if (!is_valid_utf8(rec.text, true, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8, "Invalid UTF-8 in text: " + reason);
  }
  if (rec.provenance.size() > kMaxMemoryProvenanceLength) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Memory provenance exceeds max length");
  }
  if (!rec.provenance.empty() && !is_valid_utf8(rec.provenance, false, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in provenance: " + reason);
  }
  if (!std::isfinite(rec.importance) || rec.importance < 0.0f || rec.importance > 1.0f) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Importance must be finite and within [0.0, 1.0]");
  }
  if (require_content_hash) {
    if (!is_valid_sha256_hex(rec.content_hash)) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Missing or malformed SHA-256 content_hash");
    }
    if (compute_sha256_hex(rec.text) != rec.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Memory record content_hash mismatch");
    }
  } else if (!rec.content_hash.empty()) {
    if (!is_valid_sha256_hex(rec.content_hash) || compute_sha256_hex(rec.text) != rec.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Supplied content_hash does not match record text");
    }
  }
  return MemoryResult::success();
}

MemoryResult validate_episodic_summary(const EpisodicSummary& summary,
                                       const MemoryPolicy& policy,
                                       bool require_content_hash) {
  std::string reason;
  if (!is_valid_entry_id(summary.id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid summary id: " + reason);
  }
  if (!is_valid_conversation_id(summary.conversation_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid summary conversation_id: " + reason);
  }
  if (!summary.game_id.empty() && !is_valid_game_id(summary.game_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidGameId,
                                 "Invalid summary game_id: " + reason);
  }
  if (summary.text.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Summary text cannot be empty");
  }
  if (summary.text.size() > policy.max_summary_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Summary text exceeds max_summary_bytes");
  }
  if (!is_valid_utf8(summary.text, true, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in summary text: " + reason);
  }
  if (summary.turn_range_end < summary.turn_range_start) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "turn_range_end cannot precede turn_range_start");
  }
  if (summary.provenance.size() > kMaxMemoryProvenanceLength) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Summary provenance exceeds max length");
  }
  if (!summary.provenance.empty() && !is_valid_utf8(summary.provenance, false, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in summary provenance: " + reason);
  }
  if (!std::isfinite(summary.importance) || summary.importance < 0.0f || summary.importance > 1.0f) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Summary importance must be within [0.0, 1.0]");
  }
  if (summary.source_message_ids.size() > kMaxSummarySourceMessageIds) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Summary source_message_ids exceeds max bound");
  }
  for (const auto& mid : summary.source_message_ids) {
    if (!is_valid_entry_id(mid, &reason)) {
      return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                   "Invalid source_message_id in summary: " + reason);
    }
  }
  if (summary.source_timestamps_ms.size() > kMaxSummarySourceMessageIds) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Summary source_timestamps_ms exceeds max bound");
  }
  if (!summary.supersedes_id.empty() && !is_valid_entry_id(summary.supersedes_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid supersedes_id in summary: " + reason);
  }
  if (require_content_hash) {
    if (!is_valid_sha256_hex(summary.content_hash) ||
        compute_sha256_hex(summary.text) != summary.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Episodic summary content_hash mismatch");
    }
  } else if (!summary.content_hash.empty()) {
    if (!is_valid_sha256_hex(summary.content_hash) ||
        compute_sha256_hex(summary.text) != summary.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Supplied summary content_hash does not match text");
    }
  }
  return MemoryResult::success();
}

MemoryResult validate_episodic_message_record(const EpisodicMessageRecord& rec,
                                              const MemoryPolicy& policy,
                                              bool require_content_hash) {
  std::string reason;
  if (!is_valid_conversation_id(rec.conversation_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid episodic conversation_id: " + reason);
  }
  if (!rec.game_id.empty() && !is_valid_game_id(rec.game_id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidGameId,
                                 "Invalid episodic game_id: " + reason);
  }
  if (!is_valid_entry_id(rec.message.id, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Invalid message id: " + reason);
  }
  if (rec.message.content.size() > policy.max_message_bytes) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic message exceeds max_message_bytes");
  }
  if (!is_valid_utf8(rec.message.content, true, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in message content: " + reason);
  }
  if (!is_valid_utf8(rec.message.provider_id, false, &reason) ||
      !is_valid_utf8(rec.message.model_id, false, &reason) ||
      !is_valid_utf8(rec.message.fallback_reason, true, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in message metadata: " + reason);
  }
  if (rec.provenance.size() > kMaxMemoryProvenanceLength) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic message provenance exceeds max length");
  }
  if (!rec.provenance.empty() && !is_valid_utf8(rec.provenance, false, &reason)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidUtf8,
                                 "Invalid UTF-8 in episodic message provenance: " + reason);
  }
  if (require_content_hash) {
    if (!is_valid_sha256_hex(rec.content_hash) ||
        compute_sha256_hex(rec.message.content) != rec.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Episodic message content_hash mismatch");
    }
  } else if (!rec.content_hash.empty()) {
    if (!is_valid_sha256_hex(rec.content_hash) ||
        compute_sha256_hex(rec.message.content) != rec.content_hash) {
      return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                   "Supplied message content_hash does not match content");
    }
  }
  return MemoryResult::success();
}

// ---------------------------------------------------------------------------
// FilesystemPersistentMemoryStore
// ---------------------------------------------------------------------------
std::string FilesystemPersistentMemoryStore::schema_path_locked() const {
  return join_path(root_, "schema.json");
}

std::string FilesystemPersistentMemoryStore::general_path_locked() const {
  return join_path(root_, "general.jsonl");
}

std::string FilesystemPersistentMemoryStore::games_dir_locked() const {
  return join_path(root_, "games");
}

std::string FilesystemPersistentMemoryStore::game_path_locked(const std::string& game_id) const {
  return join_path(games_dir_locked(), game_id + ".jsonl");
}

std::string FilesystemPersistentMemoryStore::episodic_dir_locked() const {
  return join_path(root_, "episodic");
}

std::string format_archive_segment_name(const std::string& conv_id, std::uint32_t seg_idx) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%06u", seg_idx);
  return "archive_" + conv_id + "_" + buf + ".jsonl";
}

bool parse_archive_segment_name(const std::string& filename,
                                std::string& conv_id_out,
                                std::uint32_t& seg_index_out) {
  conv_id_out.clear();
  seg_index_out = 0;
  if (!starts_with(filename, "archive_") || !ends_with(filename, ".jsonl")) {
    return false;
  }
  if (filename.size() <= 8 + 6 + 7) {
    return false;
  }
  const std::string body = filename.substr(8, filename.size() - 8 - 6);
  const std::size_t sep = body.rfind('_');
  if (sep == std::string::npos || sep == 0) {
    return false;
  }
  const std::string conv_id = body.substr(0, sep);
  const std::string seq_str = body.substr(sep + 1);
  if (seq_str.size() != 6 || !is_valid_conversation_id(conv_id)) {
    return false;
  }
  std::uint32_t val = 0;
  for (char c : seq_str) {
    if (c < '0' || c > '9') return false;
    val = val * 10u + static_cast<std::uint32_t>(c - '0');
  }
  if (val == 0) return false;
  conv_id_out = conv_id;
  seg_index_out = val;
  return true;
}

std::string FilesystemPersistentMemoryStore::episodic_active_path_locked(
    const std::string& conv_id) const {
  return join_path(episodic_dir_locked(), "active_" + conv_id + ".jsonl");
}

std::string FilesystemPersistentMemoryStore::episodic_archive_path_locked(
    const std::string& conv_id,
    std::uint32_t segment_index) const {
  return join_path(episodic_dir_locked(), format_archive_segment_name(conv_id, segment_index));
}

std::string FilesystemPersistentMemoryStore::episodic_summaries_path_locked() const {
  return join_path(episodic_dir_locked(), "summaries.jsonl");
}

std::string FilesystemPersistentMemoryStore::quarantine_dir_locked() const {
  return join_path(root_, "quarantine");
}

void FilesystemPersistentMemoryStore::add_issue_locked(const std::string& msg) {
  if (health_.issues.size() < 64) {
    health_.issues.push_back(msg);
  }
}

MemoryResult FilesystemPersistentMemoryStore::quarantine_file_locked(const std::string& path,
                                                                     const std::string& reason) {
  ++health_.corrupt_files_detected;
  add_issue_locked("Quarantined " + basename_of(path) + ": " + reason);
  if (!writable_) {
    return MemoryResult::failure(MemoryStoreStatus::MemoryOnlyFallback,
                                 "Cannot quarantine file while storage is read-only");
  }
  const std::string qdir = quarantine_dir_locked();
  auto dir_res = ensure_dir_safe(qdir);
  if (!dir_res.ok) return dir_res;
  const std::uint64_t seq = g_mem_tmp_seq.fetch_add(1, std::memory_order_relaxed);
  const std::string dest = join_path(qdir, basename_of(path) + ".corrupt." +
                                               std::to_string(now_epoch_ms()) + "." +
                                               std::to_string(seq));
  if (std::rename(path.c_str(), dest.c_str()) != 0) {
    return MemoryResult::failure(
        MemoryStoreStatus::IoError,
        "Failed quarantining " + path + ": " + std::strerror(errno));
  }
  ++health_.quarantined_files;
  fsync_parent_dir_best_effort(path);
  fsync_parent_dir_best_effort(dest);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::load_schema_locked(bool& exists_out) {
  exists_out = false;
  const std::string path = schema_path_locked();
  std::string raw;
  auto rd = read_bounded_file(path, kMaxMemorySchemaFileBytes, raw);
  if (rd.status == MemoryStoreStatus::NotFound) {
    return MemoryResult::success();
  }
  if (rd.ok) {
    MemorySchemaMetadata parsed;
    auto dr = deserialize_schema(raw, parsed);
    if (dr.ok) {
      schema_ = std::move(parsed);
      exists_out = true;
      return MemoryResult::success();
    }
    rd = dr;
  }

  // Primary schema.json is corrupt or unsafe — try .bak recovery before quarantining.
  if (rd.status == MemoryStoreStatus::CorruptData || rd.status == MemoryStoreStatus::SizeLimitExceeded) {
    const std::string bak = path + ".bak";
    std::string bak_raw;
    auto brd = read_bounded_file(bak, kMaxMemorySchemaFileBytes, bak_raw);
    MemorySchemaMetadata recovered;
    if (brd.ok && deserialize_schema(bak_raw, recovered).ok) {
      (void)quarantine_file_locked(path, rd.error);
      schema_ = std::move(recovered);
      exists_out = true;
      health_.recovered_from_backup = true;
      add_issue_locked("Recovered schema.json from schema.json.bak");
      if (writable_) {
        (void)save_schema_locked();
      }
      return MemoryResult::success();
    }
    (void)quarantine_file_locked(path, rd.error);
    return rd;
  }

  // Symlink / non-regular file: refuse and record issue, never follow.
  ++health_.corrupt_files_detected;
  add_issue_locked("Unsafe schema.json path: " + rd.error);
  return rd;
}

MemoryResult FilesystemPersistentMemoryStore::save_schema_locked() {
  schema_.schema_version = kPersistentMemorySchemaVersion;
  if (schema_.created_at_ms == 0) schema_.created_at_ms = now_epoch_ms();
  schema_.updated_at_ms = now_epoch_ms();
  auto res = atomic_write_file_with_backup(
      schema_path_locked(), serialize_schema(schema_), kMaxMemorySchemaFileBytes);
  if (res.ok) schema_present_on_disk_ = true;
  return res;
}

MemoryResult FilesystemPersistentMemoryStore::load_records_file_locked(
    const std::string& path,
    MemoryScope expected_scope,
    const std::string& expected_game_id,
    std::vector<MemoryRecord>& out) {
  out.clear();

  auto parse_payload = [&](const std::string& raw, std::vector<MemoryRecord>& parsed_out) -> MemoryResult {
    parsed_out.clear();
    std::vector<std::string> lines;
    auto sp = split_jsonl_lines_strict(raw, lines);
    if (!sp.ok) return sp;
    std::unordered_set<std::string> seen_ids;
    for (const auto& line : lines) {
      MemoryRecord rec;
      auto dr = deserialize_record_line(line, expected_scope, expected_game_id, policy_, rec);
      if (!dr.ok) return dr;
      if (!seen_ids.insert(rec.id).second) {
        return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                     "Duplicate record id inside " + basename_of(path));
      }
      parsed_out.push_back(std::move(rec));
    }
    return MemoryResult::success();
  };

  std::string raw;
  auto rd = read_bounded_file(path, policy_.max_file_bytes, raw);
  if (rd.status == MemoryStoreStatus::NotFound) return MemoryResult::success();

  if (rd.status == MemoryStoreStatus::PathUnsafe) {
    ++health_.corrupt_files_detected;
    add_issue_locked("Refused unsafe memory file " + basename_of(path) + ": " + rd.error);
    return rd;
  }

  std::vector<MemoryRecord> parsed;
  if (rd.ok) {
    auto pr = parse_payload(raw, parsed);
    if (pr.ok) {
      out = std::move(parsed);
      return MemoryResult::success();
    }
    rd = pr;
  }

  // Primary corrupt or truncated — attempt .bak recovery.
  const std::string bak = path + ".bak";
  std::string bak_raw;
  std::vector<MemoryRecord> bak_parsed;
  if (read_bounded_file(bak, policy_.max_file_bytes, bak_raw).ok &&
      parse_payload(bak_raw, bak_parsed).ok) {
    (void)quarantine_file_locked(path, rd.error);
    out = std::move(bak_parsed);
    health_.recovered_from_backup = true;
    add_issue_locked("Recovered " + basename_of(path) + " from .bak");
    if (writable_) {
      (void)save_records_file_locked(path, out);
    }
    return MemoryResult::success();
  }

  (void)quarantine_file_locked(path, rd.error);
  return rd;
}

MemoryResult FilesystemPersistentMemoryStore::save_records_file_locked(
    const std::string& path,
    const std::vector<MemoryRecord>& records) {
  std::string payload;
  for (const auto& r : records) {
    const std::string line = serialize_record_line(r);
    if (line.size() > policy_.max_jsonl_line_bytes) {
      return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                   "Serialized memory record exceeds max_jsonl_line_bytes");
    }
    payload.append(line);
    payload.push_back('\n');
  }
  return atomic_write_file_with_backup(path, payload, policy_.max_file_bytes);
}

MemoryResult FilesystemPersistentMemoryStore::load_summaries_file_locked(
    const std::string& path,
    std::vector<EpisodicSummary>& out) {
  out.clear();

  auto parse_payload = [&](const std::string& raw,
                           std::vector<EpisodicSummary>& parsed_out) -> MemoryResult {
    parsed_out.clear();
    std::vector<std::string> lines;
    auto sp = split_jsonl_lines_strict(raw, lines);
    if (!sp.ok) return sp;
    std::unordered_set<std::string> seen_ids;
    for (const auto& line : lines) {
      EpisodicSummary s;
      auto dr = deserialize_summary_line(line, policy_, s);
      if (!dr.ok) return dr;
      if (!seen_ids.insert(s.id).second) {
        return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                     "Duplicate episodic summary id");
      }
      parsed_out.push_back(std::move(s));
    }
    return MemoryResult::success();
  };

  std::string raw;
  auto rd = read_bounded_file(path, policy_.max_file_bytes, raw);
  if (rd.status == MemoryStoreStatus::NotFound) return MemoryResult::success();
  if (rd.status == MemoryStoreStatus::PathUnsafe) {
    ++health_.corrupt_files_detected;
    add_issue_locked("Refused unsafe summaries file: " + rd.error);
    return rd;
  }

  std::vector<EpisodicSummary> parsed;
  if (rd.ok) {
    auto pr = parse_payload(raw, parsed);
    if (pr.ok) {
      out = std::move(parsed);
      return MemoryResult::success();
    }
    rd = pr;
  }

  std::string bak_raw;
  std::vector<EpisodicSummary> bak_parsed;
  if (read_bounded_file(path + ".bak", policy_.max_file_bytes, bak_raw).ok &&
      parse_payload(bak_raw, bak_parsed).ok) {
    (void)quarantine_file_locked(path, rd.error);
    out = std::move(bak_parsed);
    health_.recovered_from_backup = true;
    add_issue_locked("Recovered summaries.jsonl from .bak");
    if (writable_) (void)save_summaries_file_locked(path, out);
    return MemoryResult::success();
  }

  (void)quarantine_file_locked(path, rd.error);
  return rd;
}

MemoryResult FilesystemPersistentMemoryStore::save_summaries_file_locked(
    const std::string& path,
    const std::vector<EpisodicSummary>& summaries) {
  std::string payload;
  for (const auto& s : summaries) {
    const std::string line = serialize_summary_line(s);
    if (line.size() > policy_.max_jsonl_line_bytes) {
      return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                   "Serialized summary exceeds max_jsonl_line_bytes");
    }
    payload.append(line);
    payload.push_back('\n');
  }
  return atomic_write_file_with_backup(path, payload, policy_.max_file_bytes);
}

MemoryResult FilesystemPersistentMemoryStore::load_messages_file_locked(
    const std::string& path,
    const std::string& expected_conv_id,
    std::vector<EpisodicMessageRecord>& out) {
  out.clear();

  auto parse_payload = [&](const std::string& raw,
                           std::vector<EpisodicMessageRecord>& parsed_out) -> MemoryResult {
    parsed_out.clear();
    std::vector<std::string> lines;
    auto sp = split_jsonl_lines_strict(raw, lines);
    if (!sp.ok) return sp;
    std::unordered_set<std::string> seen_ids;
    for (const auto& line : lines) {
      EpisodicMessageRecord m;
      auto dr = deserialize_message_line(line, expected_conv_id, policy_, m);
      if (!dr.ok) return dr;
      if (!seen_ids.insert(m.message.id).second) {
        return MemoryResult::failure(MemoryStoreStatus::CorruptData,
                                     "Duplicate message id inside " + basename_of(path));
      }
      parsed_out.push_back(std::move(m));
    }
    return MemoryResult::success();
  };

  std::string raw;
  auto rd = read_bounded_file(path, policy_.max_file_bytes, raw);
  if (rd.status == MemoryStoreStatus::NotFound) return MemoryResult::success();
  if (rd.status == MemoryStoreStatus::PathUnsafe) {
    ++health_.corrupt_files_detected;
    add_issue_locked("Refused unsafe episodic file " + basename_of(path) + ": " + rd.error);
    return rd;
  }

  std::vector<EpisodicMessageRecord> parsed;
  if (rd.ok) {
    auto pr = parse_payload(raw, parsed);
    if (pr.ok) {
      out = std::move(parsed);
      return MemoryResult::success();
    }
    rd = pr;
  }

  std::string bak_raw;
  std::vector<EpisodicMessageRecord> bak_parsed;
  if (read_bounded_file(path + ".bak", policy_.max_file_bytes, bak_raw).ok &&
      parse_payload(bak_raw, bak_parsed).ok) {
    (void)quarantine_file_locked(path, rd.error);
    out = std::move(bak_parsed);
    health_.recovered_from_backup = true;
    add_issue_locked("Recovered " + basename_of(path) + " from .bak");
    if (writable_) (void)save_messages_file_locked(path, out);
    return MemoryResult::success();
  }

  (void)quarantine_file_locked(path, rd.error);
  return rd;
}

MemoryResult FilesystemPersistentMemoryStore::save_messages_file_locked(
    const std::string& path,
    const std::vector<EpisodicMessageRecord>& messages) {
  std::string payload;
  for (const auto& m : messages) {
    const std::string line = serialize_message_line(m);
    if (line.size() > policy_.max_jsonl_line_bytes) {
      return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                   "Serialized episodic message exceeds max_jsonl_line_bytes");
    }
    payload.append(line);
    payload.push_back('\n');
  }
  return atomic_write_file_with_backup(path, payload, policy_.max_file_bytes);
}

void FilesystemPersistentMemoryStore::refresh_counts_locked(MemoryHealthReport& report) const {
  report.general_records = static_cast<std::uint32_t>(general_records_.size());
  report.game_files = static_cast<std::uint32_t>(game_records_.size());
  std::uint32_t gtotal = 0;
  for (const auto& kv : game_records_) {
    gtotal += static_cast<std::uint32_t>(kv.second.size());
  }
  report.game_records = gtotal;
  report.episodic_files = static_cast<std::uint32_t>(episodic_messages_.size());
  std::uint32_t mtotal = 0;
  for (const auto& kv : episodic_messages_) {
    mtotal += static_cast<std::uint32_t>(kv.second.size());
  }
  report.episodic_messages = mtotal;
  std::uint32_t arch_files = 0;
  std::uint32_t arch_msgs = 0;
  for (const auto& kv : episodic_archives_) {
    arch_files += static_cast<std::uint32_t>(kv.second.size());
    for (const auto& seg : kv.second) {
      arch_msgs += static_cast<std::uint32_t>(seg.messages.size());
    }
  }
  report.episodic_archive_files = arch_files;
  report.episodic_archived_messages = arch_msgs;
  report.episodic_summaries = static_cast<std::uint32_t>(episodic_summaries_.size());
}

MemoryResult FilesystemPersistentMemoryStore::init(const std::string& memory_root,
                                                   const MemoryPolicy& policy) {
  std::lock_guard<std::mutex> lock(mutex_);
  initialized_ = false;
  writable_ = false;
  memory_only_mode_ = false;
  schema_present_on_disk_ = false;
  root_.clear();
  policy_ = policy;
  schema_ = MemorySchemaMetadata{};
  health_ = MemoryHealthReport{};
  general_records_.clear();
  game_records_.clear();
  episodic_messages_.clear();
  episodic_archives_.clear();
  episodic_summaries_.clear();

  if (memory_root.empty()) {
    health_.status = MemoryStoreStatus::InvalidArgument;
    add_issue_locked("memory_root cannot be empty");
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "memory_root cannot be empty");
  }
  if (has_path_traversal_segment(memory_root)) {
    health_.status = MemoryStoreStatus::PathUnsafe;
    memory_only_mode_ = true;
    initialized_ = true;
    add_issue_locked("Refused unsafe memory_root containing traversal segment");
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "memory_root contains traversal segment");
  }

  root_ = normalize_root_path(memory_root);

  // Create directory hierarchy safely; on failure fall back cleanly to memory-only mode.
  auto dir_res = ensure_dir_safe(root_);
  if (dir_res.ok) dir_res = ensure_dir_safe(games_dir_locked());
  if (dir_res.ok) dir_res = ensure_dir_safe(episodic_dir_locked());
  if (dir_res.ok) dir_res = ensure_dir_safe(quarantine_dir_locked());

  if (!dir_res.ok) {
    memory_only_mode_ = true;
    writable_ = false;
    initialized_ = true;
    health_.healthy = false;
    health_.writable = false;
    health_.memory_only_mode = true;
    health_.status = MemoryStoreStatus::MemoryOnlyFallback;
    add_issue_locked("Storage unavailable (" + dir_res.error + "); running in memory-only mode");
    return MemoryResult::failure(MemoryStoreStatus::MemoryOnlyFallback,
                                 "Storage unavailable: " + dir_res.error);
  }

  // Probe real writability (never assume /data/ORBIT or /download0/ORBIT is writable).
  auto probe = probe_dir_writable(root_);
  if (probe.ok) {
    writable_ = true;
    memory_only_mode_ = false;
    health_.writable = true;
  } else {
    writable_ = false;
    memory_only_mode_ = true;
    health_.writable = false;
    health_.memory_only_mode = true;
    health_.status = MemoryStoreStatus::MemoryOnlyFallback;
    add_issue_locked("Storage read-only or unwritable (" + probe.error +
                     "); running in memory-only mode");
  }

  // Count orphaned temp files (non-destructive diagnostic).
  health_.orphaned_temp_files =
      count_temp_files_in_dir(root_) +
      count_temp_files_in_dir(games_dir_locked()) +
      count_temp_files_in_dir(episodic_dir_locked());

  // Load schema.json if present (do not auto-create yet so migrate_from_legacy_json()
  // can detect first-launch migration cleanly).
  bool schema_exists = false;
  (void)load_schema_locked(schema_exists);
  schema_present_on_disk_ = schema_exists;
  health_.migration_completed = schema_exists && schema_.migrated_from_v1 && schema_.migration_verified;

  // Load general.jsonl (corrupt/truncated recovers from .bak or quarantines without blocking).
  (void)load_records_file_locked(general_path_locked(), MemoryScope::General, "", general_records_);

  // Load games/*.jsonl strictly validating canonical game IDs from filename.
  if (verify_real_dir(games_dir_locked()).ok) {
    DIR* gd = ::opendir(games_dir_locked().c_str());
    if (gd) {
      std::vector<std::string> files;
      while (dirent* ent = ::readdir(gd)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        if (ends_with(name, ".jsonl")) files.push_back(name);
      }
      ::closedir(gd);
      std::sort(files.begin(), files.end());
      for (const auto& name : files) {
        const std::string gid = name.substr(0, name.size() - 6);
        const std::string full = join_path(games_dir_locked(), name);
        if (!is_valid_game_id(gid)) {
          ++health_.corrupt_files_detected;
          add_issue_locked("Ignored game file with invalid game_id: " + name);
          continue;
        }
        std::vector<MemoryRecord> recs;
        auto lr = load_records_file_locked(full, MemoryScope::Game, gid, recs);
        if (lr.ok || !recs.empty()) {
          game_records_[gid] = std::move(recs);
        }
      }
    }
  }

  // Load episodic/active_*.jsonl, episodic/archive_*_<NNNNNN>.jsonl, and episodic/summaries.jsonl.
  if (verify_real_dir(episodic_dir_locked()).ok) {
    DIR* ed = ::opendir(episodic_dir_locked().c_str());
    if (ed) {
      std::vector<std::string> active_files;
      std::vector<std::string> archive_files;
      while (dirent* ent = ::readdir(ed)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") continue;
        if (starts_with(name, "active_") && ends_with(name, ".jsonl")) {
          active_files.push_back(name);
        } else if (starts_with(name, "archive_") && ends_with(name, ".jsonl")) {
          archive_files.push_back(name);
        }
      }
      ::closedir(ed);
      std::sort(active_files.begin(), active_files.end());
      std::sort(archive_files.begin(), archive_files.end());

      for (const auto& name : active_files) {
        const std::string conv_id = name.substr(7, name.size() - 7 - 6);
        const std::string full = join_path(episodic_dir_locked(), name);
        if (!is_valid_conversation_id(conv_id)) {
          ++health_.corrupt_files_detected;
          add_issue_locked("Ignored episodic file with invalid conversation_id: " + name);
          continue;
        }
        std::vector<EpisodicMessageRecord> msgs;
        auto lr = load_messages_file_locked(full, conv_id, msgs);
        if (lr.ok || !msgs.empty()) {
          episodic_messages_[conv_id] = std::move(msgs);
        }
      }

      for (const auto& name : archive_files) {
        std::string conv_id;
        std::uint32_t seg_idx = 0;
        if (!parse_archive_segment_name(name, conv_id, seg_idx)) {
          ++health_.corrupt_files_detected;
          add_issue_locked("Ignored episodic archive with invalid name: " + name);
          continue;
        }
        const std::string full = join_path(episodic_dir_locked(), name);
        std::vector<EpisodicMessageRecord> msgs;
        auto lr = load_messages_file_locked(full, conv_id, msgs);
        if (lr.ok || !msgs.empty()) {
          ArchiveSegment seg;
          seg.segment_index = seg_idx;
          seg.segment_file = name;
          seg.messages = std::move(msgs);
          episodic_archives_[conv_id].push_back(std::move(seg));
        }
      }

      for (auto& kv : episodic_archives_) {
        std::sort(kv.second.begin(), kv.second.end(),
                  [](const ArchiveSegment& a, const ArchiveSegment& b) {
                    return a.segment_index < b.segment_index;
                  });
      }
    }
  }
  (void)load_summaries_file_locked(episodic_summaries_path_locked(), episodic_summaries_);

  initialized_ = true;

  // Crash-recovery: if an interrupted prior rollover left already-archived
  // records at the head of active_<conv_id>.jsonl (or an active file exceeds
  // the configured limit), reconcile deterministically when writable.
  if (!memory_only_mode_ && writable_) {
    std::vector<std::string> conv_ids;
    conv_ids.reserve(episodic_messages_.size());
    for (const auto& kv : episodic_messages_) conv_ids.push_back(kv.first);
    std::sort(conv_ids.begin(), conv_ids.end());
    for (const auto& cid : conv_ids) {
      const auto& active = episodic_messages_[cid];
      const bool over_limit = active.size() > policy_.max_active_episodic_messages;
      bool has_overlap = false;
      const auto ait = episodic_archives_.find(cid);
      if (ait != episodic_archives_.end() && !ait->second.empty() && !active.empty()) {
        std::unordered_set<std::string> archived_ids;
        for (const auto& seg : ait->second) {
          for (const auto& m : seg.messages) archived_ids.insert(m.message.id);
        }
        for (const auto& m : active) {
          if (archived_ids.count(m.message.id) != 0) {
            has_overlap = true;
            break;
          }
        }
      }
      if (over_limit || has_overlap) {
        auto rr = compact_episodic_locked(cid, /*make_room_for_one=*/false);
        if (!rr.result.ok) {
          add_issue_locked("Episodic rollover recovery deferred (" + cid + "): " +
                           rr.result.error);
        }
      }
    }
  }
  refresh_counts_locked(health_);
  if (memory_only_mode_) {
    health_.healthy = false;
    health_.status = MemoryStoreStatus::MemoryOnlyFallback;
    return MemoryResult::failure(MemoryStoreStatus::MemoryOnlyFallback,
                                 "Initialized in memory-only fallback mode");
  }
  if (health_.corrupt_files_detected > 0) {
    health_.healthy = false;
    health_.status = MemoryStoreStatus::CorruptData;
  } else {
    health_.healthy = true;
    health_.status = MemoryStoreStatus::Ok;
  }
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::migrate_from_legacy_json(
    const std::string& legacy_json_path) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized,
                                 "Store must be initialized before migration");
  }
  if (schema_present_on_disk_) {
    // Idempotent no-op once schema.json exists.
    return MemoryResult::success();
  }
  if (legacy_json_path.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "legacy_json_path cannot be empty");
  }
  if (has_path_traversal_segment(legacy_json_path)) {
    return MemoryResult::failure(MemoryStoreStatus::PathUnsafe,
                                 "legacy_json_path contains traversal segment");
  }
  if (memory_only_mode_) {
    return MemoryResult::failure(MemoryStoreStatus::MemoryOnlyFallback,
                                 "Cannot migrate legacy memory while storage is read-only");
  }

  std::string raw;
  auto rd = read_bounded_file(legacy_json_path, policy_.max_legacy_file_bytes, raw);
  if (rd.status == MemoryStoreStatus::NotFound) {
    // No legacy file exists: commit fresh schema.json atomically.
    schema_ = MemorySchemaMetadata{};
    schema_.created_at_ms = now_epoch_ms();
    schema_.migrated_from_v1 = false;
    schema_.migration_verified = true;
    auto sr = save_schema_locked();
    if (!sr.ok) return sr;
    return MemoryResult::success();
  }
  if (!rd.ok) {
    add_issue_locked("Legacy migration could not read " + legacy_json_path + ": " + rd.error);
    return MemoryResult::failure(rd.status == MemoryStoreStatus::PathUnsafe
                                     ? MemoryStoreStatus::PathUnsafe
                                     : MemoryStoreStatus::MigrationFailed,
                                 "Legacy migration read failed: " + rd.error);
  }

  if (raw.empty()) {
    schema_ = MemorySchemaMetadata{};
    schema_.created_at_ms = now_epoch_ms();
    schema_.migrated_from_v1 = true;
    schema_.migration_verified = true;
    schema_.legacy_file_sha256 = compute_sha256_hex(raw);
    auto sr = save_schema_locked();
    if (!sr.ok) return sr;
    health_.migration_completed = true;
    return MemoryResult::success();
  }

  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    add_issue_locked("Legacy orbit_memory.json is corrupt: " + parsed.error);
    return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                 "Malformed legacy JSON: " + parsed.error);
  }

  const std::string legacy_sha = compute_sha256_hex(raw);

  // Stage migrated records without modifying existing general/episodic state until verified.
  std::vector<MemoryRecord> staged_general = general_records_;
  std::unordered_set<std::string> existing_general_ids;
  for (const auto& r : staged_general) existing_general_ids.insert(r.id);

  std::uint64_t migrated_mem_count = 0;
  std::unordered_map<std::string, std::size_t> mem_seed_counts;
  if (const auto* mem_arr = parsed.value.get("memories"); mem_arr && mem_arr->is_array()) {
    for (const auto& item : mem_arr->arr_val) {
      if (!item.is_object()) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Legacy memories array contains non-object entry");
      }
      const std::string orig_id = item.get_string("id");
      const std::string orig_cat = item.get_string("category", "general");
      const std::string text = item.get_string("text");
      if (text.empty()) continue;

      std::int64_t created_ms = 0;
      if (const auto* ts = item.get("created_at_ms"); ts && ts->is_number() && std::isfinite(ts->num_val)) {
        created_ms = static_cast<std::int64_t>(ts->num_val);
      }
      bool pinned = false;
      if (const auto* pin = item.get("pinned"); pin && pin->is_bool()) {
        pinned = pin->bool_val;
      }

      // Deterministic ID ensures interrupted/retried migrations never duplicate records.
      const std::string seed = orig_id + "|" + orig_cat + "|" + std::to_string(created_ms) + "|" + text;
      const std::size_t occ = mem_seed_counts[seed]++;
      std::string stable_id = (is_valid_entry_id(orig_id) && occ == 0)
                                  ? orig_id
                                  : make_stable_legacy_id("leg", seed, occ);

      if (existing_general_ids.count(stable_id) != 0) {
        continue;  // Already present from an interrupted previous migration attempt.
      }

      MemoryRecord rec;
      rec.id = stable_id;
      rec.scope = MemoryScope::General;  // Never invent a game_id from legacy v1 data.
      rec.game_id.clear();
      rec.category = sanitize_legacy_category(orig_cat);
      rec.text = text;
      rec.created_at_ms = created_ms;
      rec.updated_at_ms = created_ms;
      rec.last_accessed_ms = created_ms;
      rec.importance = default_importance_for_source(MemorySource::MigratedLegacy);
      rec.access_count = 0;
      rec.pinned = pinned;
      rec.content_hash = compute_sha256_hex(rec.text);
      rec.source = MemorySource::MigratedLegacy;
      rec.provenance = "legacy_v1:category=" + sanitize_legacy_category(orig_cat);

      auto vr = validate_memory_record(rec, policy_, /*require_content_hash=*/true);
      if (!vr.ok) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Legacy memory validation failed (" + rec.id + "): " + vr.error);
      }
      existing_general_ids.insert(rec.id);
      staged_general.push_back(std::move(rec));
      ++migrated_mem_count;
    }
  }

  std::unordered_map<std::string, std::vector<EpisodicMessageRecord>> staged_msgs = episodic_messages_;
  std::unordered_map<std::string, std::unordered_set<std::string>> existing_msg_ids;
  for (const auto& kv : staged_msgs) {
    for (const auto& m : kv.second) existing_msg_ids[kv.first].insert(m.message.id);
  }

  std::uint64_t migrated_msg_count = 0;
  std::unordered_map<std::string, std::size_t> msg_seed_counts;
  std::unordered_set<std::string> touched_convs;
  if (const auto* msg_arr = parsed.value.get("messages"); msg_arr && msg_arr->is_array()) {
    for (const auto& item : msg_arr->arr_val) {
      if (!item.is_object()) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Legacy messages array contains non-object entry");
      }
      const std::string raw_conv = item.get_string("conversation_id");
      const std::string conv_id = is_valid_conversation_id(raw_conv) ? raw_conv : "legacy-default";
      const std::string orig_id = item.get_string("id");
      const std::string role_s = item.get_string("role", "user");
      const std::string content = item.get_string("content");
      std::int64_t ts_ms = 0;
      if (const auto* ts = item.get("timestamp_ms"); ts && ts->is_number() && std::isfinite(ts->num_val)) {
        ts_ms = static_cast<std::int64_t>(ts->num_val);
      }
      bool is_fb = false;
      if (const auto* fb = item.get("is_fallback"); fb && fb->is_bool()) is_fb = fb->bool_val;

      const std::string seed = conv_id + "|" + orig_id + "|" + role_s + "|" +
                               std::to_string(ts_ms) + "|" + content;
      const std::size_t occ = msg_seed_counts[seed]++;
      std::string stable_id = (is_valid_entry_id(orig_id) && occ == 0)
                                  ? orig_id
                                  : make_stable_legacy_id("msg", seed, occ);
      if (existing_msg_ids[conv_id].count(stable_id) != 0) {
        touched_convs.insert(conv_id);
        continue;
      }

      EpisodicMessageRecord mr;
      mr.conversation_id = conv_id;
      mr.game_id.clear();
      mr.message.id = stable_id;
      if (role_s == "system") mr.message.role = MessageRole::System;
      else if (role_s == "assistant") mr.message.role = MessageRole::Assistant;
      else mr.message.role = MessageRole::User;
      mr.message.content = content;
      mr.message.timestamp_ms = ts_ms;
      mr.message.provider_id = item.get_string("provider_id");
      mr.message.model_id = item.get_string("model_id");
      mr.message.is_fallback = is_fb;
      mr.message.fallback_reason = item.get_string("fallback_reason");
      mr.content_hash = compute_sha256_hex(mr.message.content);
      mr.source = MemorySource::MigratedLegacy;
      mr.provenance = "legacy_v1:conv=" + conv_id;

      auto vr = validate_episodic_message_record(mr, policy_, /*require_content_hash=*/true);
      if (!vr.ok) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Legacy message validation failed (" + mr.message.id + "): " + vr.error);
      }
      existing_msg_ids[conv_id].insert(stable_id);
      staged_msgs[conv_id].push_back(std::move(mr));
      touched_convs.insert(conv_id);
      ++migrated_msg_count;
    }
  }

  // Write destination files BEFORE committing schema.json.
  if (!staged_general.empty() || migrated_mem_count > 0) {
    auto sw = save_records_file_locked(general_path_locked(), staged_general);
    if (!sw.ok) {
      return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                   "Failed writing migrated general.jsonl: " + sw.error);
    }
  }

  for (const auto& conv_id : touched_convs) {
    auto cw = save_messages_file_locked(episodic_active_path_locked(conv_id), staged_msgs[conv_id]);
    if (!cw.ok) {
      return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                   "Failed writing migrated episodic file (" + conv_id + "): " + cw.error);
    }
  }

  // Strictly re-read and verify every destination file (exact counts, IDs, and
  // content hashes) before committing schema.json.
  std::vector<MemoryRecord> verify_general;
  if (!staged_general.empty()) {
    auto vl = load_records_file_locked(general_path_locked(), MemoryScope::General, "", verify_general);
    if (!vl.ok || verify_general.size() != staged_general.size()) {
      return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                   "Verification failed for migrated general.jsonl");
    }
    std::unordered_map<std::string, std::string> verify_gen_hashes;
    verify_gen_hashes.reserve(verify_general.size());
    for (const auto& r : verify_general) {
      verify_gen_hashes[r.id] = r.content_hash;
    }
    for (const auto& r : staged_general) {
      const auto it = verify_gen_hashes.find(r.id);
      if (it == verify_gen_hashes.end() || it->second != r.content_hash) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Verification hash/id mismatch in general.jsonl: " + r.id);
      }
    }
  }
  for (const auto& conv_id : touched_convs) {
    std::vector<EpisodicMessageRecord> verify_msgs;
    auto vl = load_messages_file_locked(episodic_active_path_locked(conv_id), conv_id, verify_msgs);
    if (!vl.ok || verify_msgs.size() != staged_msgs[conv_id].size()) {
      return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                   "Verification failed for migrated episodic file: " + conv_id);
    }
    std::unordered_map<std::string, std::string> verify_msg_hashes;
    verify_msg_hashes.reserve(verify_msgs.size());
    for (const auto& m : verify_msgs) {
      verify_msg_hashes[m.message.id] = m.content_hash;
    }
    for (const auto& m : staged_msgs[conv_id]) {
      const auto it = verify_msg_hashes.find(m.message.id);
      if (it == verify_msg_hashes.end() || it->second != m.content_hash) {
        return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                     "Verification hash/id mismatch in episodic file (" +
                                         conv_id + "): " + m.message.id);
      }
    }
  }

  // Commit schema.json strictly LAST.
  MemorySchemaMetadata committed;
  committed.schema_version = kPersistentMemorySchemaVersion;
  committed.created_at_ms = now_epoch_ms();
  committed.updated_at_ms = committed.created_at_ms;
  committed.migrated_from_v1 = true;
  committed.migration_verified = true;
  committed.legacy_file_sha256 = legacy_sha;
  committed.migrated_memories_count = staged_general.size();
  std::uint64_t total_msgs = 0;
  for (const auto& kv : staged_msgs) total_msgs += kv.second.size();
  committed.migrated_messages_count = total_msgs;

  schema_ = committed;
  auto sr = save_schema_locked();
  if (!sr.ok) {
    return MemoryResult::failure(MemoryStoreStatus::MigrationFailed,
                                 "Failed committing schema.json: " + sr.error);
  }

  general_records_ = std::move(staged_general);
  episodic_messages_ = std::move(staged_msgs);
  health_.migration_completed = true;

  // Phase 2.6D.2: after schema.json is safely committed and all migrated records
  // are verified, deterministically roll over any conversation whose active
  // transcript exceeds policy_.max_active_episodic_messages into durable
  // archive segments. Never discards messages and never resets migration flags.
  std::vector<std::string> sorted_touched(touched_convs.begin(), touched_convs.end());
  std::sort(sorted_touched.begin(), sorted_touched.end());
  for (const auto& conv_id : sorted_touched) {
    const auto it = episodic_messages_.find(conv_id);
    if (it != episodic_messages_.end() &&
        it->second.size() > policy_.max_active_episodic_messages) {
      auto rr = compact_episodic_locked(conv_id, /*make_room_for_one=*/false);
      if (!rr.result.ok) {
        add_issue_locked("Post-migration episodic rollover deferred (" + conv_id + "): " +
                         rr.result.error);
      }
    }
  }

  refresh_counts_locked(health_);
  if (health_.corrupt_files_detected == 0 && !memory_only_mode_) {
    health_.healthy = true;
    health_.status = MemoryStoreStatus::Ok;
  }
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::put_record_locked(const MemoryRecord& input,
                                                                bool require_existing) {
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  MemoryRecord rec = input;
  if (rec.content_hash.empty()) {
    rec.content_hash = compute_sha256_hex(rec.text);
  }
  if (rec.created_at_ms == 0) rec.created_at_ms = now_epoch_ms();
  if (rec.updated_at_ms == 0) rec.updated_at_ms = rec.created_at_ms;

  auto vr = validate_memory_record(rec, policy_, /*require_content_hash=*/true);
  if (!vr.ok) return vr;

  const MemoryScope target_scope = rec.scope;
  const std::string target_game_id = rec.game_id;
  const std::string target_id = rec.id;

  const std::vector<MemoryRecord>* existing_bucket = nullptr;
  if (target_scope == MemoryScope::General) {
    existing_bucket = &general_records_;
  } else {
    auto git = game_records_.find(target_game_id);
    if (git != game_records_.end()) existing_bucket = &git->second;
  }

  const std::string target_path =
      (target_scope == MemoryScope::General) ? general_path_locked() : game_path_locked(target_game_id);
  const std::uint32_t max_entries =
      (target_scope == MemoryScope::General) ? policy_.max_general_records : policy_.max_per_game_records;

  std::size_t found_idx = static_cast<std::size_t>(-1);
  if (existing_bucket != nullptr) {
    for (std::size_t i = 0; i < existing_bucket->size(); ++i) {
      if ((*existing_bucket)[i].id == target_id) {
        found_idx = i;
        break;
      }
    }
  }
  const bool exists = (found_idx != static_cast<std::size_t>(-1));
  if (require_existing && !exists) {
    return MemoryResult::failure(MemoryStoreStatus::NotFound,
                                 "Memory record not found: " + target_id);
  }
  if (policy_.reject_duplicate_content && existing_bucket != nullptr) {
    for (const auto& existing : *existing_bucket) {
      if (existing.id != target_id && existing.content_hash == rec.content_hash) {
        return MemoryResult::failure(MemoryStoreStatus::DuplicateContent,
                                     "Duplicate memory content already stored: " + existing.id);
      }
    }
  }
  const std::size_t current_size = existing_bucket ? existing_bucket->size() : 0;
  if (!exists && current_size >= max_entries) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Record count limit reached for scope");
  }

  // Copy-on-write vector so failed disk writes never corrupt in-memory state.
  std::vector<MemoryRecord> next = existing_bucket ? *existing_bucket : std::vector<MemoryRecord>{};
  if (exists) {
    next[found_idx] = std::move(rec);
  } else {
    next.push_back(std::move(rec));
  }

  if (!memory_only_mode_) {
    auto sw = save_records_file_locked(target_path, next);
    if (!sw.ok) {
      return sw;
    }
  }

  if (target_scope == MemoryScope::General) {
    general_records_ = std::move(next);
  } else {
    game_records_[target_game_id] = std::move(next);
  }
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::upsert_record(const MemoryRecord& record) {
  std::lock_guard<std::mutex> lock(mutex_);
  return put_record_locked(record, /*require_existing=*/false);
}

MemoryResult FilesystemPersistentMemoryStore::update_record(const MemoryRecord& record) {
  std::lock_guard<std::mutex> lock(mutex_);
  return put_record_locked(record, /*require_existing=*/true);
}

MemoryResult FilesystemPersistentMemoryStore::get_record(MemoryScope scope,
                                                         const std::string& game_id,
                                                         const std::string& id,
                                                         MemoryRecord& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (scope == MemoryScope::General && !game_id.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "General scope must use empty game_id");
  }
  if (scope == MemoryScope::Game && !is_valid_game_id(game_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidGameId, "Invalid game_id");
  }
  if (scope == MemoryScope::Episodic) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Use episodic getters for Episodic scope");
  }

  const std::vector<MemoryRecord>* bucket = nullptr;
  if (scope == MemoryScope::General) {
    bucket = &general_records_;
  } else {
    auto git = game_records_.find(game_id);
    if (git == game_records_.end()) {
      return MemoryResult::failure(MemoryStoreStatus::NotFound, "Game memory not found");
    }
    bucket = &git->second;
  }
  auto it = std::find_if(bucket->begin(), bucket->end(),
                         [&](const MemoryRecord& r) { return r.id == id; });
  if (it == bucket->end()) {
    return MemoryResult::failure(MemoryStoreStatus::NotFound, "Memory record not found: " + id);
  }
  out = *it;
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::remove_record(MemoryScope scope,
                                                            const std::string& game_id,
                                                            const std::string& id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (scope == MemoryScope::General && !game_id.empty()) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "General scope must use empty game_id");
  }
  if (scope == MemoryScope::Game && !is_valid_game_id(game_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidGameId, "Invalid game_id");
  }
  if (scope == MemoryScope::Episodic) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                 "Use remove_episodic_summary for Episodic scope");
  }

  std::vector<MemoryRecord>* bucket = nullptr;
  std::string target_path;
  if (scope == MemoryScope::General) {
    bucket = &general_records_;
    target_path = general_path_locked();
  } else {
    auto git = game_records_.find(game_id);
    if (git == game_records_.end()) {
      return MemoryResult::failure(MemoryStoreStatus::NotFound, "Memory record not found: " + id);
    }
    bucket = &git->second;
    target_path = game_path_locked(game_id);
  }

  std::vector<MemoryRecord> next;
  next.reserve(bucket->size());
  bool removed = false;
  for (const auto& r : *bucket) {
    if (r.id == id) {
      removed = true;
    } else {
      next.push_back(r);
    }
  }
  if (!removed) {
    return MemoryResult::failure(MemoryStoreStatus::NotFound, "Memory record not found: " + id);
  }

  if (!memory_only_mode_) {
    auto sw = save_records_file_locked(target_path, next);
    if (!sw.ok) return sw;
  }

  if (scope == MemoryScope::Game && next.empty()) {
    game_records_.erase(game_id);
  } else {
    *bucket = std::move(next);
  }
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_records(MemoryScope scope,
                                                           const std::string& game_id,
                                                           std::vector<MemoryRecord>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (scope == MemoryScope::General) {
    if (!game_id.empty()) {
      return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                                   "General scope must use empty game_id");
    }
    out = general_records_;
    return MemoryResult::success();
  }
  if (scope == MemoryScope::Game) {
    if (!is_valid_game_id(game_id)) {
      return MemoryResult::failure(MemoryStoreStatus::InvalidGameId, "Invalid game_id");
    }
    auto git = game_records_.find(game_id);
    if (git != game_records_.end()) out = git->second;
    return MemoryResult::success();
  }
  return MemoryResult::failure(MemoryStoreStatus::InvalidArgument,
                               "Use episodic list helpers for Episodic scope");
}

MemoryResult FilesystemPersistentMemoryStore::list_game_ids(std::vector<std::string>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  out.reserve(game_records_.size());
  for (const auto& kv : game_records_) out.push_back(kv.first);
  std::sort(out.begin(), out.end());
  return MemoryResult::success();
}

EpisodicRolloverResult FilesystemPersistentMemoryStore::compact_episodic_locked(
    const std::string& conv_id,
    bool make_room_for_one) {
  EpisodicRolloverResult out;
  out.conversation_id = conv_id;
  if (!initialized_) {
    out.result = MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
    return out;
  }
  if (!is_valid_conversation_id(conv_id)) {
    out.result = MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
    return out;
  }

  auto ait = episodic_messages_.find(conv_id);
  if (ait == episodic_messages_.end() || ait->second.empty()) {
    out.active_remaining = 0;
    return out;
  }
  const std::vector<EpisodicMessageRecord>& active = ait->second;
  const std::size_t limit = policy_.max_active_episodic_messages;

  // Build map of already-archived message ID -> (content_hash, segment_file) for
  // crash recovery and strict deduplication.
  std::unordered_map<std::string, std::pair<std::string, std::string>> archived_map;
  std::uint32_t max_seg_idx = 0;
  auto arch_it = episodic_archives_.find(conv_id);
  if (arch_it != episodic_archives_.end()) {
    for (const auto& seg : arch_it->second) {
      if (seg.segment_index > max_seg_idx) max_seg_idx = seg.segment_index;
      for (const auto& m : seg.messages) {
        archived_map[m.message.id] = {m.content_hash, seg.segment_file};
      }
    }
  }

  // First separate any active records that were ALREADY verified in an archive
  // segment during an interrupted previous rollover.
  std::vector<EpisodicMessageRecord> non_overlapping;
  non_overlapping.reserve(active.size());
  std::vector<std::string> verified_dup_files;
  std::uint32_t dedup_count = 0;
  for (const auto& m : active) {
    const auto found = archived_map.find(m.message.id);
    if (found != archived_map.end()) {
      if (found->second.first != m.content_hash) {
        out.result = MemoryResult::failure(
            MemoryStoreStatus::CorruptData,
            "Archive hash conflict for episodic message id=" + m.message.id);
        return out;
      }
      verified_dup_files.push_back(found->second.second);
      ++dedup_count;
    } else {
      non_overlapping.push_back(m);
    }
  }

  // Determine how many oldest remaining records must move to new archive segments.
  std::size_t move_count = 0;
  if (make_room_for_one) {
    if (limit == 0) {
      out.result = MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                         "max_active_episodic_messages is 0");
      return out;
    }
    if (non_overlapping.size() >= limit) {
      const std::size_t max_batch = std::max<std::size_t>(
          1, std::min<std::size_t>(policy_.archive_rollover_batch_size,
                                   limit > 1 ? (limit / 2) : 1));
      const std::size_t target_keep =
          (limit > max_batch) ? (limit - max_batch) : (limit - 1);
      if (non_overlapping.size() > target_keep) {
        move_count = non_overlapping.size() - target_keep;
      }
    }
  } else {
    if (non_overlapping.size() > limit) {
      move_count = non_overlapping.size() - limit;
    }
  }

  if (dedup_count == 0 && move_count == 0) {
    out.active_remaining = static_cast<std::uint32_t>(active.size());
    out.performed = false;
    return out;
  }

  // In non-memory-only mode, verify on-disk presence & SHA-256 hash of every
  // already-archived duplicate before retiring it from active storage.
  if (!memory_only_mode_ && !verified_dup_files.empty()) {
    std::unordered_set<std::string> unique_files(verified_dup_files.begin(),
                                                 verified_dup_files.end());
    std::unordered_map<std::string, std::string> disk_hashes;
    for (const auto& seg_file : unique_files) {
      std::vector<EpisodicMessageRecord> verify_msgs;
      const std::string seg_path = join_path(episodic_dir_locked(), seg_file);
      auto vl = load_messages_file_locked(seg_path, conv_id, verify_msgs);
      if (!vl.ok) {
        out.result = MemoryResult::failure(
            vl.status, "Archive verification failed for " + seg_file + ": " + vl.error);
        return out;
      }
      for (const auto& vm : verify_msgs) {
        disk_hashes[vm.message.id] = vm.content_hash;
      }
    }
    for (const auto& m : active) {
      if (archived_map.count(m.message.id) != 0) {
        const auto dit = disk_hashes.find(m.message.id);
        if (dit == disk_hashes.end() || dit->second != m.content_hash) {
          out.result = MemoryResult::failure(
              MemoryStoreStatus::CorruptData,
              "On-disk archive verification mismatch for message id=" + m.message.id);
          return out;
        }
      }
    }
  }

  // Stage new immutable archive segments (bounded by max_archive_segment_messages).
  const std::size_t seg_cap = std::max<std::size_t>(
      1, policy_.max_archive_segment_messages > 0
             ? policy_.max_archive_segment_messages
             : kDefaultMaxArchiveSegmentMessages);
  std::vector<ArchiveSegment> new_segments;
  std::uint32_t next_seg_idx = max_seg_idx + 1;
  std::size_t offset = 0;
  while (offset < move_count) {
    const std::size_t take = std::min(seg_cap, move_count - offset);
    ArchiveSegment seg;
    seg.segment_index = next_seg_idx++;
    seg.segment_file = format_archive_segment_name(conv_id, seg.segment_index);
    seg.messages.assign(non_overlapping.begin() + static_cast<std::ptrdiff_t>(offset),
                        non_overlapping.begin() + static_cast<std::ptrdiff_t>(offset + take));
    new_segments.push_back(std::move(seg));
    offset += take;
  }

  // Remaining active records retain exact original order.
  std::vector<EpisodicMessageRecord> remaining_active(
      non_overlapping.begin() + static_cast<std::ptrdiff_t>(move_count),
      non_overlapping.end());

  // Step 1: Write AND read-back verify every new archive segment BEFORE touching active.
  if (!memory_only_mode_) {
    for (const auto& seg : new_segments) {
      const std::string seg_path = join_path(episodic_dir_locked(), seg.segment_file);
      bool seg_exists = false;
      auto chk = reject_symlink_or_non_regular(seg_path, seg_exists);
      if (!chk.ok) {
        out.result = chk;
        return out;
      }
      if (seg_exists) {
        out.result = MemoryResult::failure(MemoryStoreStatus::AlreadyExists,
                                           "Archive segment already exists: " + seg.segment_file);
        return out;
      }
      auto sw = save_messages_file_locked(seg_path, seg.messages);
      if (!sw.ok) {
        out.result = sw;
        return out;
      }
      std::vector<EpisodicMessageRecord> verify_msgs;
      auto vl = load_messages_file_locked(seg_path, conv_id, verify_msgs);
      if (!vl.ok || verify_msgs.size() != seg.messages.size()) {
        out.result = MemoryResult::failure(
            MemoryStoreStatus::CorruptData,
            "Archive segment read-back verification failed: " + seg.segment_file);
        return out;
      }
      for (std::size_t i = 0; i < seg.messages.size(); ++i) {
        if (verify_msgs[i].message.id != seg.messages[i].message.id ||
            verify_msgs[i].content_hash != seg.messages[i].content_hash) {
          out.result = MemoryResult::failure(
              MemoryStoreStatus::CorruptData,
              "Archive segment ID/hash mismatch in " + seg.segment_file);
          return out;
        }
      }
    }

    // Step 2: Rewrite active_<conv_id>.jsonl strictly LAST.
    auto aw = save_messages_file_locked(episodic_active_path_locked(conv_id), remaining_active);
    if (!aw.ok) {
      // Do NOT drop active messages in memory; newly written verified segments
      // will be safely deduplicated on the next recovery/compaction pass.
      out.result = aw;
      return out;
    }

    // Step 3: Record last_compaction_ms in schema.json WITHOUT altering migration flags.
    if (schema_present_on_disk_) {
      MemorySchemaMetadata updated_schema = schema_;
      updated_schema.last_compaction_ms = now_epoch_ms();
      updated_schema.updated_at_ms = updated_schema.last_compaction_ms;
      const MemorySchemaMetadata prev = schema_;
      schema_ = updated_schema;
      auto sr = save_schema_locked();
      if (!sr.ok) {
        schema_ = prev;
        add_issue_locked("Failed updating schema.json last_compaction_ms: " + sr.error);
      }
    }
  }

  // Step 4: Commit updated in-memory state ONLY after disk verification succeeded.
  if (!new_segments.empty()) {
    auto& dest_segs = episodic_archives_[conv_id];
    for (auto& seg : new_segments) {
      dest_segs.push_back(std::move(seg));
    }
    std::sort(dest_segs.begin(), dest_segs.end(),
              [](const ArchiveSegment& a, const ArchiveSegment& b) {
                return a.segment_index < b.segment_index;
              });
  }
  episodic_messages_[conv_id] = std::move(remaining_active);
  refresh_counts_locked(health_);

  out.archived_count = static_cast<std::uint32_t>(move_count);
  out.deduplicated_count = dedup_count;
  out.active_remaining = static_cast<std::uint32_t>(episodic_messages_[conv_id].size());
  out.segments_written = static_cast<std::uint32_t>(new_segments.size());
  out.performed = (move_count > 0 || dedup_count > 0);
  out.result = MemoryResult::success();
  return out;
}

MemoryResult FilesystemPersistentMemoryStore::append_episodic_message(
    const EpisodicMessageRecord& input) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  EpisodicMessageRecord rec = input;
  if (rec.content_hash.empty()) {
    rec.content_hash = compute_sha256_hex(rec.message.content);
  }
  if (rec.message.timestamp_ms == 0) {
    rec.message.timestamp_ms = now_epoch_ms();
  }
  auto vr = validate_episodic_message_record(rec, policy_, /*require_content_hash=*/true);
  if (!vr.ok) return vr;

  const std::string conv_id = rec.conversation_id;
  auto bit = episodic_messages_.find(conv_id);
  const std::vector<EpisodicMessageRecord>* existing_bucket =
      (bit != episodic_messages_.end()) ? &bit->second : nullptr;
  if (existing_bucket != nullptr) {
    for (const auto& existing : *existing_bucket) {
      if (existing.message.id == rec.message.id) {
        return MemoryResult::failure(MemoryStoreStatus::AlreadyExists,
                                     "Duplicate episodic message id: " + rec.message.id);
      }
    }
  }
  auto arch_it = episodic_archives_.find(conv_id);
  if (arch_it != episodic_archives_.end()) {
    for (const auto& seg : arch_it->second) {
      for (const auto& existing : seg.messages) {
        if (existing.message.id == rec.message.id) {
          return MemoryResult::failure(MemoryStoreStatus::AlreadyExists,
                                       "Duplicate archived episodic message id: " + rec.message.id);
        }
      }
    }
  }

  const std::size_t current_size = existing_bucket ? existing_bucket->size() : 0;
  if (current_size >= policy_.max_active_episodic_messages) {
    auto rr = compact_episodic_locked(conv_id, /*make_room_for_one=*/true);
    if (!rr.result.ok) {
      return rr.result;
    }
    bit = episodic_messages_.find(conv_id);
    existing_bucket = (bit != episodic_messages_.end()) ? &bit->second : nullptr;
    if (existing_bucket != nullptr &&
        existing_bucket->size() >= policy_.max_active_episodic_messages) {
      return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                   "Active episodic message limit reached");
    }
  }

  std::vector<EpisodicMessageRecord> next =
      existing_bucket ? *existing_bucket : std::vector<EpisodicMessageRecord>{};
  next.push_back(std::move(rec));
  if (!memory_only_mode_) {
    auto sw = save_messages_file_locked(episodic_active_path_locked(conv_id), next);
    if (!sw.ok) return sw;
  }
  episodic_messages_[conv_id] = std::move(next);
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_episodic_messages(
    const std::string& conversation_id,
    std::vector<EpisodicMessageRecord>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }
  auto it = episodic_messages_.find(conversation_id);
  if (it != episodic_messages_.end()) out = it->second;
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_archived_episodic_messages(
    const std::string& conversation_id,
    std::vector<EpisodicMessageRecord>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }
  auto it = episodic_archives_.find(conversation_id);
  if (it != episodic_archives_.end()) {
    std::size_t total = 0;
    for (const auto& seg : it->second) total += seg.messages.size();
    out.reserve(total);
    for (const auto& seg : it->second) {
      for (const auto& m : seg.messages) out.push_back(m);
    }
  }
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_episodic_archive_segments(
    const std::string& conversation_id,
    std::vector<EpisodicArchiveSegmentInfo>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }
  auto it = episodic_archives_.find(conversation_id);
  if (it != episodic_archives_.end()) {
    out.reserve(it->second.size());
    for (const auto& seg : it->second) {
      EpisodicArchiveSegmentInfo info;
      info.conversation_id = conversation_id;
      info.segment_index = seg.segment_index;
      info.segment_file = seg.segment_file;
      info.message_count = static_cast<std::uint32_t>(seg.messages.size());
      if (!seg.messages.empty()) {
        info.first_timestamp_ms = seg.messages.front().message.timestamp_ms;
        info.last_timestamp_ms = seg.messages.back().message.timestamp_ms;
      }
      out.push_back(std::move(info));
    }
  }
  return MemoryResult::success();
}

EpisodicRolloverResult FilesystemPersistentMemoryStore::compact_episodic_messages(
    const std::string& conversation_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  return compact_episodic_locked(conversation_id, /*make_room_for_one=*/false);
}

MemoryResult FilesystemPersistentMemoryStore::list_conversation_ids(
    std::vector<std::string>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  std::unordered_set<std::string> ids;
  for (const auto& kv : episodic_messages_) ids.insert(kv.first);
  for (const auto& kv : episodic_archives_) ids.insert(kv.first);
  out.assign(ids.begin(), ids.end());
  std::sort(out.begin(), out.end());
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::upsert_episodic_summary(
    const EpisodicSummary& input) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  EpisodicSummary s = input;
  if (s.content_hash.empty()) {
    s.content_hash = compute_sha256_hex(s.text);
  }
  if (s.created_at_ms == 0) s.created_at_ms = now_epoch_ms();
  if (s.updated_at_ms == 0) s.updated_at_ms = s.created_at_ms;
  auto vr = validate_episodic_summary(s, policy_, /*require_content_hash=*/true);
  if (!vr.ok) return vr;

  auto it = std::find_if(episodic_summaries_.begin(), episodic_summaries_.end(),
                         [&](const EpisodicSummary& e) { return e.id == s.id; });
  if (it == episodic_summaries_.end() &&
      episodic_summaries_.size() >= policy_.max_episodic_summaries) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic summary limit reached");
  }

  std::vector<EpisodicSummary> next = episodic_summaries_;
  if (it != episodic_summaries_.end()) {
    const std::size_t idx = static_cast<std::size_t>(std::distance(episodic_summaries_.begin(), it));
    next[idx] = std::move(s);
  } else {
    next.push_back(std::move(s));
  }

  if (!memory_only_mode_) {
    auto sw = save_summaries_file_locked(episodic_summaries_path_locked(), next);
    if (!sw.ok) return sw;
  }
  episodic_summaries_ = std::move(next);
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::remove_episodic_summary(const std::string& id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  std::vector<EpisodicSummary> next;
  next.reserve(episodic_summaries_.size());
  bool removed = false;
  for (const auto& s : episodic_summaries_) {
    if (s.id == id) removed = true;
    else next.push_back(s);
  }
  if (!removed) {
    return MemoryResult::failure(MemoryStoreStatus::NotFound,
                                 "Episodic summary not found: " + id);
  }
  if (!memory_only_mode_) {
    auto sw = save_summaries_file_locked(episodic_summaries_path_locked(), next);
    if (!sw.ok) return sw;
  }
  episodic_summaries_ = std::move(next);
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_episodic_summaries(
    std::vector<EpisodicSummary>& out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  out = episodic_summaries_;
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::list_episodic_messages_range(
    const std::string& conversation_id,
    std::size_t offset,
    std::size_t limit,
    bool include_archived,
    std::vector<EpisodicMessageRecord>& out,
    std::size_t* total_count_out) const {
  std::lock_guard<std::mutex> lock(mutex_);
  out.clear();
  if (total_count_out) *total_count_out = 0;
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }

  std::size_t total = 0;
  std::size_t cursor = 0;
  if (limit > 0) {
    out.reserve(limit);
  }
  auto visit_vec = [&](const std::vector<EpisodicMessageRecord>& vec) {
    total += vec.size();
    if (limit == 0 || out.size() >= limit) {
      cursor += vec.size();
      return;
    }
    if (cursor + vec.size() <= offset) {
      cursor += vec.size();
      return;
    }
    const std::size_t start_i = (offset > cursor) ? (offset - cursor) : 0;
    for (std::size_t i = start_i; i < vec.size() && out.size() < limit; ++i) {
      out.push_back(vec[i]);
    }
    cursor += vec.size();
  };

  if (include_archived) {
    auto arch_it = episodic_archives_.find(conversation_id);
    if (arch_it != episodic_archives_.end()) {
      for (const auto& seg : arch_it->second) {
        visit_vec(seg.messages);
      }
    }
  }
  auto act_it = episodic_messages_.find(conversation_id);
  if (act_it != episodic_messages_.end()) {
    visit_vec(act_it->second);
  }
  if (total_count_out) *total_count_out = total;
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::remove_episodic_message(
    const std::string& conversation_id,
    const std::string& message_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }
  if (!is_valid_entry_id(message_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid message_id");
  }

  bool removed_any = false;
  auto act_it = episodic_messages_.find(conversation_id);
  if (act_it != episodic_messages_.end()) {
    std::vector<EpisodicMessageRecord> next_active;
    next_active.reserve(act_it->second.size());
    bool found_active = false;
    for (const auto& m : act_it->second) {
      if (m.message.id == message_id) {
        found_active = true;
      } else {
        next_active.push_back(m);
      }
    }
    if (found_active) {
      if (!memory_only_mode_) {
        auto sw = save_messages_file_locked(episodic_active_path_locked(conversation_id), next_active);
        if (!sw.ok) return sw;
      }
      act_it->second = std::move(next_active);
      removed_any = true;
    }
  }

  auto arch_it = episodic_archives_.find(conversation_id);
  if (arch_it != episodic_archives_.end()) {
    for (auto& seg : arch_it->second) {
      std::vector<EpisodicMessageRecord> next_seg;
      next_seg.reserve(seg.messages.size());
      bool found_seg = false;
      for (const auto& m : seg.messages) {
        if (m.message.id == message_id) {
          found_seg = true;
        } else {
          next_seg.push_back(m);
        }
      }
      if (found_seg) {
        if (!memory_only_mode_) {
          const std::string seg_path = join_path(episodic_dir_locked(), seg.segment_file);
          auto sw = save_messages_file_locked(seg_path, next_seg);
          if (!sw.ok) return sw;
        }
        seg.messages = std::move(next_seg);
        removed_any = true;
      }
    }
  }

  if (!removed_any) {
    return MemoryResult::failure(MemoryStoreStatus::NotFound,
                                 "Episodic message not found: " + message_id);
  }
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryResult FilesystemPersistentMemoryStore::replace_conversation_summaries(
    const std::string& conversation_id,
    const std::vector<EpisodicSummary>& summaries) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return MemoryResult::failure(MemoryStoreStatus::NotInitialized, "Store not initialized");
  }
  if (!is_valid_conversation_id(conversation_id)) {
    return MemoryResult::failure(MemoryStoreStatus::InvalidArgument, "Invalid conversation_id");
  }

  std::vector<EpisodicSummary> next;
  next.reserve(episodic_summaries_.size() + summaries.size());
  std::unordered_set<std::string> seen_ids;

  // Preserve all summaries belonging to other conversations untouched.
  for (const auto& existing : episodic_summaries_) {
    if (existing.conversation_id != conversation_id) {
      next.push_back(existing);
      seen_ids.insert(existing.id);
    }
  }

  for (const auto& input : summaries) {
    EpisodicSummary s = input;
    if (s.conversation_id != conversation_id) {
      return MemoryResult::failure(
          MemoryStoreStatus::InvalidArgument,
          "Summary conversation_id does not match replacement target");
    }
    if (s.content_hash.empty()) {
      s.content_hash = compute_sha256_hex(s.text);
    }
    if (s.created_at_ms == 0) s.created_at_ms = now_epoch_ms();
    if (s.updated_at_ms == 0) s.updated_at_ms = s.created_at_ms;
    auto vr = validate_episodic_summary(s, policy_, /*require_content_hash=*/true);
    if (!vr.ok) return vr;
    if (!seen_ids.insert(s.id).second) {
      return MemoryResult::failure(MemoryStoreStatus::AlreadyExists,
                                   "Duplicate summary id during replacement: " + s.id);
    }
    next.push_back(std::move(s));
  }

  if (next.size() > policy_.max_episodic_summaries) {
    return MemoryResult::failure(MemoryStoreStatus::SizeLimitExceeded,
                                 "Episodic summary limit reached");
  }

  if (!memory_only_mode_) {
    auto sw = save_summaries_file_locked(episodic_summaries_path_locked(), next);
    if (!sw.ok) return sw;
  }
  episodic_summaries_ = std::move(next);
  refresh_counts_locked(health_);
  return MemoryResult::success();
}

MemoryHealthReport FilesystemPersistentMemoryStore::health_report() const {
  std::lock_guard<std::mutex> lock(mutex_);
  MemoryHealthReport r = health_;
  refresh_counts_locked(r);
  return r;
}

MemoryStorageUsage FilesystemPersistentMemoryStore::storage_usage() const {
  std::lock_guard<std::mutex> lock(mutex_);
  MemoryStorageUsage u;
  u.general_records = general_records_.size();
  u.game_files = game_records_.size();
  for (const auto& kv : game_records_) u.game_records += kv.second.size();
  for (const auto& kv : episodic_messages_) u.episodic_messages += kv.second.size();
  for (const auto& kv : episodic_archives_) {
    u.episodic_archive_files += kv.second.size();
    for (const auto& seg : kv.second) {
      u.episodic_archived_messages += seg.messages.size();
    }
  }
  u.episodic_summaries = episodic_summaries_.size();
  if (!root_.empty() && verify_real_dir(root_).ok) {
    u.schema_bytes = regular_file_size_or_zero(schema_path_locked());
    u.general_bytes = regular_file_size_or_zero(general_path_locked());
    u.games_bytes = sum_regular_files_bytes_in_dir(games_dir_locked(), nullptr, ".jsonl");
    u.episodic_bytes = sum_regular_files_bytes_in_dir(episodic_dir_locked(), nullptr, ".jsonl");
    u.quarantine_bytes = sum_regular_files_bytes_in_dir(quarantine_dir_locked());
    u.total_bytes = u.schema_bytes + u.general_bytes + u.games_bytes +
                    u.episodic_bytes + u.quarantine_bytes;
  }
  return u;
}

MemorySchemaMetadata FilesystemPersistentMemoryStore::schema_metadata() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return schema_;
}

std::string FilesystemPersistentMemoryStore::memory_root() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return root_;
}

bool FilesystemPersistentMemoryStore::is_memory_only_mode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return memory_only_mode_;
}

}  // namespace orbit
