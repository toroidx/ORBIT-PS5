// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/knowledge_store.hpp"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <unordered_set>

#include "core/json_min.hpp"

namespace orbit {

namespace {

std::atomic<std::uint64_t> g_tmp_seq{1};

std::int64_t now_epoch_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string join_path(const std::string& base, const std::string& leaf) {
  if (base.empty()) return leaf;
  if (base.back() == '/') return base + leaf;
  return base + "/" + leaf;
}

bool ends_with(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string normalize_root_path(std::string path) {
  while (path.size() > 1 && path.back() == '/') {
    path.pop_back();
  }
  return path;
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

// ---------------------------------------------------------------------------
// Pure C++17 SHA-256 (FIPS 180-4) — zero external dependencies.
// ---------------------------------------------------------------------------
class Sha256 {
 public:
  Sha256() {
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

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
      const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const std::uint32_t ch = (e & f) ^ ((~e) & g);
      const std::uint32_t temp1 = h + s1 + ch + k[i] + w[i];
      const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const std::uint32_t temp2 = s0 + maj;

      h = g;
      g = f;
      f = e;
      e = d + temp1;
      d = c;
      c = b;
      b = a;
      a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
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

  std::uint32_t state_[8]{};
  std::uint8_t buf_[64]{};
  std::size_t buf_len_ = 0;
  std::uint64_t bit_len_ = 0;
};

// ---------------------------------------------------------------------------
// PS5-safe POSIX filesystem helpers (O_NOFOLLOW + fstat; avoids lstat EPERM).
// ---------------------------------------------------------------------------
struct ScopedFd {
  int fd = -1;
  explicit ScopedFd(int f = -1) : fd(f) {}
  ~ScopedFd() {
    if (fd >= 0) {
      ::close(fd);
    }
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
    if (active && !path.empty()) {
      std::remove(path.c_str());
    }
  }
  void dismiss() { active = false; }
};

void fsync_parent_dir_best_effort(const std::string& path) {
  const std::size_t slash = path.find_last_of('/');
  const std::string dir = (slash == std::string::npos) ? "." : (slash == 0 ? "/" : path.substr(0, slash));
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
  const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
  return target + "." + std::to_string(static_cast<unsigned long>(::getpid())) +
         "." + std::to_string(seq) + ".tmp";
}

KnowledgeResult write_all_fd(int fd, const char* data, std::size_t size) {
  std::size_t written = 0;
  while (written < size) {
    const ssize_t n = ::write(fd, data + written, size - written);
    if (n < 0) {
      if (errno == EINTR) continue;
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("write failed: ") + std::strerror(errno));
    }
    if (n == 0) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError, "write returned 0 bytes");
    }
    written += static_cast<std::size_t>(n);
  }
  return KnowledgeResult::success();
}

KnowledgeResult read_exact_fd(int fd, std::uint64_t offset, std::size_t len, std::string& out) {
  out.clear();
  out.resize(len);
  std::size_t total = 0;
  while (total < len) {
    const ssize_t n = ::pread(fd, &out[total], len - total, static_cast<off_t>(offset + total));
    if (n < 0) {
      if (errno == EINTR) continue;
      out.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("pread failed: ") + std::strerror(errno));
    }
    if (n == 0) {
      out.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Truncated read before expected end of record");
    }
    total += static_cast<std::size_t>(n);
  }
  return KnowledgeResult::success();
}

// Opens an existing regular file safely (no symlinks, no FIFOs).
KnowledgeResult open_regular_readonly(const std::string& path,
                                      ScopedFd& fd_out,
                                      std::uint64_t* file_size_out = nullptr) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  const int fd = ::open(path.c_str(), flags);
  if (fd < 0) {
    if (errno == ENOENT) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound, "File not found: " + path);
    }
    if (errno == ELOOP) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                      "Refusing to open symlink: " + path);
    }
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Cannot open " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "Path is not a regular file: " + path);
  }
  if (st.st_size < 0) {
    ::close(fd);
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError, "Invalid negative file size: " + path);
  }
  fd_out.fd = fd;
  if (file_size_out) {
    *file_size_out = static_cast<std::uint64_t>(st.st_size);
  }
  return KnowledgeResult::success();
}

KnowledgeResult read_bounded_file(const std::string& path,
                                  std::size_t max_bytes,
                                  std::string& out,
                                  std::uint64_t* file_size_out = nullptr) {
  out.clear();
  ScopedFd fd;
  std::uint64_t fsize = 0;
  auto res = open_regular_readonly(path, fd, &fsize);
  if (!res.ok) return res;
  if (fsize > max_bytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "File exceeds bounded size limit: " + path);
  }
  if (file_size_out) *file_size_out = fsize;
  if (fsize == 0) return KnowledgeResult::success();
  return read_exact_fd(fd.fd, 0, static_cast<std::size_t>(fsize), out);
}

// Verifies an existing directory is a real directory (not a symlink/file).
KnowledgeResult verify_real_dir(const std::string& path) {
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
      return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound, "Directory not found: " + path);
    }
    if (errno == ELOOP || errno == ENOTDIR) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                      "Refusing symlink or non-directory path: " + path);
    }
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Cannot open directory " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  const bool ok = (::fstat(fd, &st) == 0 && S_ISDIR(st.st_mode));
  ::close(fd);
  if (!ok) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "Path is not a real directory: " + path);
  }
  return KnowledgeResult::success();
}

// Creates directories recursively without following symlinks on existing segments.
KnowledgeResult ensure_dir_safe(const std::string& path) {
  if (path.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument, "Empty directory path");
  }
  if (has_path_traversal_segment(path)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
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
    const std::string seg = (slash == std::string::npos) ? norm.substr(i) : norm.substr(i, slash - i);
    i = (slash == std::string::npos) ? norm.size() : slash + 1;
    if (seg.empty()) continue;
    cur = (cur == "/" || cur.empty()) ? (cur + seg) : (cur + "/" + seg);
    if (::mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "mkdir failed for " + cur + ": " + std::strerror(errno));
    }
    auto v = verify_real_dir(cur);
    if (!v.ok) return v;
  }
  return verify_real_dir(norm);
}

// Writes payload into an exclusive temp file, fsyncs, and closes it.
KnowledgeResult write_temp_file_synced(const std::string& target_path,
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
        return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                        "Refusing to create temp file over symlink: " + candidate);
      }
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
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
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "fsync failed for " + candidate + ": " + std::strerror(e));
    }
    const int close_rc = ::close(sfd.release());
    if (close_rc != 0) {
      const int e = errno;
      std::remove(candidate.c_str());
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "close failed for " + candidate + ": " + std::strerror(e));
    }
    tmp_path_out = candidate;
    return KnowledgeResult::success();
  }
  return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                  "Unable to allocate unique temp file for " + target_path);
}

// Writes target atomically via exclusive temp file + fsync + rename.
// Never truncates or removes an existing target if writing or rename fails.
KnowledgeResult atomic_write_file(const std::string& target_path, const std::string& payload) {
  // Refuse to write over an existing symlink or non-regular file.
  {
    int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int probe = ::open(target_path.c_str(), flags);
    if (probe >= 0) {
      struct stat st = {};
      const bool is_reg = (::fstat(probe, &st) == 0 && S_ISREG(st.st_mode));
      ::close(probe);
      if (!is_reg) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                        "Target path is not a regular file: " + target_path);
      }
    } else if (errno == ELOOP) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                      "Refusing to overwrite symlink: " + target_path);
    } else if (errno != ENOENT) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "Cannot inspect target " + target_path + ": " + std::strerror(errno));
    }
  }

  std::string tmp_path;
  auto wr = write_temp_file_synced(target_path, payload, tmp_path);
  if (!wr.ok) return wr;
  ScopedTempFile guard(tmp_path);

  if (std::rename(tmp_path.c_str(), target_path.c_str()) != 0) {
    return KnowledgeResult::failure(
        KnowledgeStoreStatus::IoError,
        "Atomic rename failed for " + target_path + ": " + std::strerror(errno) +
            " (existing file preserved)");
  }
  guard.dismiss();
  fsync_parent_dir_best_effort(target_path);
  return KnowledgeResult::success();
}

bool file_exists_regular(const std::string& path) {
  ScopedFd fd;
  return open_regular_readonly(path, fd).ok;
}

// Removes a game directory safely (non-recursive beyond expected leaf files).
KnowledgeResult remove_game_dir_contents(const std::string& game_dir) {
  auto v = verify_real_dir(game_dir);
  if (!v.ok) return v;
  DIR* d = ::opendir(game_dir.c_str());
  if (!d) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    std::string("Cannot open game directory for removal: ") +
                                        std::strerror(errno));
  }
  std::vector<std::string> names;
  while (dirent* ent = ::readdir(d)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    names.push_back(name);
  }
  ::closedir(d);

  for (const auto& name : names) {
    const std::string full = join_path(game_dir, name);
    if (::unlink(full.c_str()) != 0) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "Failed removing " + full + ": " + std::strerror(errno));
    }
  }
  if (::rmdir(game_dir.c_str()) != 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed removing directory " + game_dir + ": " + std::strerror(errno));
  }
  fsync_parent_dir_best_effort(game_dir);
  return KnowledgeResult::success();
}

std::uint32_t scan_dir_temp_files(const std::string& dir_path, bool remove_tmp) {
  if (!verify_real_dir(dir_path).ok) return 0;
  DIR* d = ::opendir(dir_path.c_str());
  if (!d) return 0;
  std::vector<std::string> found;
  while (dirent* ent = ::readdir(d)) {
    const std::string name = ent->d_name;
    if (name == "." || name == "..") continue;
    if (ends_with(name, ".tmp")) {
      found.push_back(join_path(dir_path, name));
    }
  }
  ::closedir(d);
  std::uint32_t count = 0;
  for (const auto& path : found) {
    if (!remove_tmp) {
      ++count;
    } else if (file_exists_regular(path) && ::unlink(path.c_str()) == 0) {
      ++count;
    }
  }
  return count;
}

// ---------------------------------------------------------------------------
// JSON serialization & strict validation helpers.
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

KnowledgeResult validate_bounded_utf8_field(const std::string& value,
                                            const char* field_name,
                                            std::size_t max_bytes,
                                            bool allow_control_ws,
                                            bool allow_empty = true) {
  if (!allow_empty && value.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                    std::string("Field cannot be empty: ") + field_name);
  }
  if (value.size() > max_bytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    std::string("Field exceeds size limit: ") + field_name);
  }
  std::string utf8_err;
  if (!is_valid_utf8(value, allow_control_ws, &utf8_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8,
                                    std::string("Invalid UTF-8 in ") + field_name + ": " + utf8_err);
  }
  return KnowledgeResult::success();
}

KnowledgeResult validate_manifest(const GameKnowledgeManifest& m) {
  std::string err;
  if (!is_valid_game_id(m.game_id, &err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, err);
  }
  if (m.schema_version != kKnowledgeSchemaVersion) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Unsupported knowledge schema_version");
  }
  auto r = validate_bounded_utf8_field(m.display_name, "display_name", kMaxDisplayNameLength, false, false);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(m.platform, "platform", kMaxPlatformLength, false, true);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(m.content_version, "content_version", kMaxVersionLength, false, false);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(m.source, "source", kMaxSourceLength, false, true);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(m.license, "license", kMaxLicenseLength, false, true);
  if (!r.ok) return r;
  if (m.categories.size() > kMaxCategoriesPerGame) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Manifest exceeds maximum categories count");
  }
  if (m.tags.size() > kMaxTagCount) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Manifest exceeds maximum tags count");
  }
  for (const auto& tag : m.tags) {
    r = validate_bounded_utf8_field(tag, "manifest.tag", kMaxTagLength, false, false);
    if (!r.ok) return r;
  }
  return KnowledgeResult::success();
}

KnowledgeResult validate_entry(const KnowledgeEntry& e, const std::string& expected_game_id) {
  std::string err;
  if (!is_valid_entry_id(e.id, &err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument, err);
  }
  if (!is_valid_game_id(e.game_id, &err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, err);
  }
  if (e.game_id != expected_game_id) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId,
                                    "Entry game_id does not match target game_id");
  }
  auto r = validate_bounded_utf8_field(e.title, "entry.title", kMaxTitleLength, false, false);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(e.content, "entry.content", kMaxEntryContentBytes, true, false);
  if (!r.ok) return r;
  r = validate_bounded_utf8_field(e.source, "entry.source", kMaxSourceLength, false, true);
  if (!r.ok) return r;
  if (e.tags.size() > kMaxTagCount) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Entry exceeds maximum tag count");
  }
  for (const auto& tag : e.tags) {
    r = validate_bounded_utf8_field(tag, "entry.tag", kMaxTagLength, false, false);
    if (!r.ok) return r;
  }
  return KnowledgeResult::success();
}

std::string serialize_manifest(const GameKnowledgeManifest& m) {
  std::vector<json::Value> cats;
  cats.reserve(m.categories.size());
  for (const auto c : m.categories) {
    cats.push_back(json::Value::make_string(to_string(c)));
  }
  std::vector<json::Value> tags;
  tags.reserve(m.tags.size());
  for (const auto& t : m.tags) {
    tags.push_back(json::Value::make_string(t));
  }
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(m.schema_version))},
      {"game_id", json::Value::make_string(m.game_id)},
      {"display_name", json::Value::make_string(m.display_name)},
      {"platform", json::Value::make_string(m.platform)},
      {"content_version", json::Value::make_string(m.content_version)},
      {"categories", json::Value::make_array(std::move(cats))},
      {"tags", json::Value::make_array(std::move(tags))},
      {"source", json::Value::make_string(m.source)},
      {"license", json::Value::make_string(m.license)},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(m.updated_at_ms))},
      {"entry_count", json::Value::make_number(static_cast<double>(m.entry_count))},
      {"storage_bytes", json::Value::make_number(static_cast<double>(m.storage_bytes))},
      {"entries_sha256", json::Value::make_string(m.entries_sha256)},
      {"input_sha256", json::Value::make_string(m.input_sha256)},
      {"status", json::Value::make_string(to_string(m.status))},
  });
  return json::stringify(obj) + "\n";
}

KnowledgeResult deserialize_manifest(const std::string& raw, GameKnowledgeManifest& out) {
  if (raw.size() > kMaxManifestFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "manifest.json exceeds size limit");
  }
  std::string utf8_err;
  if (!is_valid_utf8(raw, true, &utf8_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8,
                                    "manifest.json invalid UTF-8: " + utf8_err);
  }
  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Malformed manifest.json: " + parsed.error);
  }
  const auto& v = parsed.value;
  GameKnowledgeManifest m;
  if (!read_uint32_field(v, "schema_version", m.schema_version) ||
      m.schema_version != kKnowledgeSchemaVersion) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Missing or unsupported manifest schema_version");
  }
  m.game_id = v.get_string("game_id");
  m.display_name = v.get_string("display_name");
  m.platform = v.get_string("platform");
  m.content_version = v.get_string("content_version");
  m.source = v.get_string("source");
  m.license = v.get_string("license");
  m.entries_sha256 = v.get_string("entries_sha256");
  m.input_sha256 = v.get_string("input_sha256");
  (void)read_int64_field(v, "updated_at_ms", m.updated_at_ms);
  (void)read_uint64_field(v, "entry_count", m.entry_count);
  (void)read_uint64_field(v, "storage_bytes", m.storage_bytes);
  if (!parse_manifest_status(v.get_string("status"), m.status)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid manifest status");
  }
  if (const auto* cats = v.get("categories")) {
    if (!cats->is_array()) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "manifest.categories must be array");
    }
    for (const auto& elem : cats->arr_val) {
      if (!elem.is_string()) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "manifest category must be string");
      }
      KnowledgeCategory cat = KnowledgeCategory::General;
      if (!parse_knowledge_category(elem.str_val, cat)) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Unknown manifest category");
      }
      m.categories.push_back(cat);
    }
  }
  if (const auto* tags = v.get("tags")) {
    if (!tags->is_array()) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "manifest.tags must be array");
    }
    for (const auto& elem : tags->arr_val) {
      if (!elem.is_string()) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "manifest tag must be string");
      }
      m.tags.push_back(elem.str_val);
    }
  }
  auto vr = validate_manifest(m);
  if (!vr.ok) return vr;
  out = std::move(m);
  return KnowledgeResult::success();
}

std::string serialize_entry_jsonl_line(const KnowledgeEntry& e) {
  std::vector<json::Value> tags;
  tags.reserve(e.tags.size());
  for (const auto& t : e.tags) {
    tags.push_back(json::Value::make_string(t));
  }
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

KnowledgeResult deserialize_entry_jsonl_line(const std::string& raw_line,
                                             const std::string& expected_game_id,
                                             std::uint64_t byte_offset,
                                             std::uint32_t byte_length,
                                             bool verify_hash,
                                             KnowledgeEntry& out) {
  if (raw_line.size() > kMaxJsonlLineBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "JSONL entry exceeds kMaxJsonlLineBytes");
  }
  if (raw_line.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Empty JSONL line");
  }
  std::string utf8_err;
  if (!is_valid_utf8(raw_line, false, &utf8_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8,
                                    "Invalid UTF-8 in JSONL line: " + utf8_err);
  }
  const auto parsed = json::parse(raw_line);
  if (!parsed.ok || !parsed.value.is_object()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Malformed JSONL record: " + parsed.error);
  }
  const auto& v = parsed.value;
  KnowledgeEntry e;
  e.id = v.get_string("id");
  e.game_id = v.get_string("game_id");
  e.title = v.get_string("title");
  e.content = v.get_string("content");
  e.source = v.get_string("source");
  e.content_hash = v.get_string("content_hash");
  if (!parse_knowledge_category(v.get_string("category"), e.category)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid entry category");
  }
  std::uint32_t sp_num = 0;
  if (!read_uint32_field(v, "spoiler_level", sp_num) ||
      !parse_spoiler_level(static_cast<int>(sp_num), e.spoiler_level)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid entry spoiler_level");
  }
  (void)read_uint32_field(v, "chunk_index", e.chunk_index);
  (void)read_int64_field(v, "updated_at_ms", e.updated_at_ms);

  if (const auto* tags = v.get("tags")) {
    if (!tags->is_array()) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "entry.tags must be array");
    }
    for (const auto& elem : tags->arr_val) {
      if (!elem.is_string()) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "entry tag must be string");
      }
      e.tags.push_back(elem.str_val);
    }
  }

  auto vr = validate_entry(e, expected_game_id);
  if (!vr.ok) return vr;

  if (verify_hash) {
    const std::string computed = compute_sha256_hex(e.content);
    if (e.content_hash.empty() || e.content_hash != computed) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Entry content_hash mismatch for id=" + e.id);
    }
  }

  e.byte_offset = byte_offset;
  e.byte_length = byte_length;
  out = std::move(e);
  return KnowledgeResult::success();
}

std::string serialize_metadata(const KnowledgeStorageMetadata& md) {
  std::vector<json::Value> offs;
  offs.reserve(md.offsets.size());
  for (const auto& o : md.offsets) {
    offs.push_back(json::Value::make_array({
        json::Value::make_string(o.id),
        json::Value::make_number(static_cast<double>(o.byte_offset)),
        json::Value::make_number(static_cast<double>(o.byte_length)),
        json::Value::make_string(o.content_hash),
    }));
  }
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(md.schema_version))},
      {"game_id", json::Value::make_string(md.game_id)},
      {"entry_count", json::Value::make_number(static_cast<double>(md.entry_count))},
      {"entries_bytes", json::Value::make_number(static_cast<double>(md.entries_bytes))},
      {"manifest_bytes", json::Value::make_number(static_cast<double>(md.manifest_bytes))},
      {"total_bytes", json::Value::make_number(static_cast<double>(md.total_bytes))},
      {"entries_sha256", json::Value::make_string(md.entries_sha256)},
      {"last_updated_ms", json::Value::make_number(static_cast<double>(md.last_updated_ms))},
      {"last_verified_ms", json::Value::make_number(static_cast<double>(md.last_verified_ms))},
      {"corrupt_records_detected", json::Value::make_number(static_cast<double>(md.corrupt_records_detected))},
      {"healthy", json::Value::make_bool(md.healthy)},
      {"last_error", json::Value::make_string(md.last_error)},
      {"offsets", json::Value::make_array(std::move(offs))},
  });
  return json::stringify(obj) + "\n";
}

KnowledgeResult deserialize_metadata(const std::string& raw,
                                     const std::string& expected_game_id,
                                     KnowledgeStorageMetadata& out) {
  if (raw.size() > kMaxMetadataFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "metadata.json exceeds size limit");
  }
  std::string utf8_err;
  if (!is_valid_utf8(raw, true, &utf8_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8,
                                    "metadata.json invalid UTF-8: " + utf8_err);
  }
  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Malformed metadata.json: " + parsed.error);
  }
  const auto& v = parsed.value;
  KnowledgeStorageMetadata md;
  if (!read_uint32_field(v, "schema_version", md.schema_version) ||
      md.schema_version != kKnowledgeSchemaVersion) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Missing or unsupported metadata schema_version");
  }
  md.game_id = v.get_string("game_id");
  if (md.game_id != expected_game_id) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "metadata.json game_id mismatch");
  }
  (void)read_uint64_field(v, "entry_count", md.entry_count);
  (void)read_uint64_field(v, "entries_bytes", md.entries_bytes);
  (void)read_uint64_field(v, "manifest_bytes", md.manifest_bytes);
  (void)read_uint64_field(v, "total_bytes", md.total_bytes);
  md.entries_sha256 = v.get_string("entries_sha256");
  (void)read_int64_field(v, "last_updated_ms", md.last_updated_ms);
  (void)read_int64_field(v, "last_verified_ms", md.last_verified_ms);
  (void)read_uint32_field(v, "corrupt_records_detected", md.corrupt_records_detected);
  (void)read_bool_field(v, "healthy", md.healthy);
  md.last_error = v.get_string("last_error");

  if (const auto* offs = v.get("offsets")) {
    if (!offs->is_array()) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "metadata.offsets must be array");
    }
    if (offs->arr_val.size() > kMaxEntriesPerGame) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                      "metadata.offsets exceeds entry limit");
    }
    md.offsets.reserve(offs->arr_val.size());
    for (const auto& row : offs->arr_val) {
      if (!row.is_array() || row.arr_val.size() != 4 ||
          !row.arr_val[0].is_string() || !row.arr_val[1].is_number() ||
          !row.arr_val[2].is_number() || !row.arr_val[3].is_string()) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                        "Malformed metadata offset row");
      }
      if (row.arr_val[1].num_val < 0.0 || row.arr_val[2].num_val <= 0.0 ||
          row.arr_val[2].num_val > static_cast<double>(kMaxJsonlLineBytes + 1)) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                        "Out-of-range byte offset/length in metadata.json");
      }
      KnowledgeEntryOffset rec;
      rec.id = row.arr_val[0].str_val;
      rec.byte_offset = static_cast<std::uint64_t>(row.arr_val[1].num_val);
      rec.byte_length = static_cast<std::uint32_t>(row.arr_val[2].num_val);
      rec.content_hash = row.arr_val[3].str_val;
      md.offsets.push_back(std::move(rec));
    }
  }
  out = std::move(md);
  return KnowledgeResult::success();
}

std::string serialize_registry(const KnowledgeRegistry& reg) {
  std::vector<json::Value> games;
  games.reserve(reg.games.size());
  for (const auto& g : reg.games) {
    games.push_back(json::Value::make_object({
        {"game_id", json::Value::make_string(g.game_id)},
        {"display_name", json::Value::make_string(g.display_name)},
        {"content_version", json::Value::make_string(g.content_version)},
        {"entry_count", json::Value::make_number(static_cast<double>(g.entry_count))},
        {"storage_bytes", json::Value::make_number(static_cast<double>(g.storage_bytes))},
        {"updated_at_ms", json::Value::make_number(static_cast<double>(g.updated_at_ms))},
        {"status", json::Value::make_string(to_string(g.status))},
    }));
  }
  const auto obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(reg.schema_version))},
      {"updated_at_ms", json::Value::make_number(static_cast<double>(reg.updated_at_ms))},
      {"games", json::Value::make_array(std::move(games))},
  });
  return json::stringify(obj) + "\n";
}

KnowledgeResult deserialize_registry(const std::string& raw, KnowledgeRegistry& out) {
  if (raw.size() > kMaxRegistryFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "registry.json exceeds size limit");
  }
  std::string utf8_err;
  if (!is_valid_utf8(raw, true, &utf8_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8,
                                    "registry.json invalid UTF-8: " + utf8_err);
  }
  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Malformed registry.json: " + parsed.error);
  }
  const auto& v = parsed.value;
  KnowledgeRegistry reg;
  if (!read_uint32_field(v, "schema_version", reg.schema_version) ||
      reg.schema_version != kKnowledgeSchemaVersion) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Missing or unsupported registry schema_version");
  }
  (void)read_int64_field(v, "updated_at_ms", reg.updated_at_ms);
  const auto* games = v.get("games");
  if (!games || !games->is_array()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "registry.json missing 'games' array");
  }
  std::unordered_set<std::string> seen;
  for (const auto& elem : games->arr_val) {
    if (!elem.is_object()) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "registry.json game entry must be object");
    }
    KnowledgeRegistryEntry entry;
    entry.game_id = elem.get_string("game_id");
    std::string id_err;
    if (!is_valid_game_id(entry.game_id, &id_err)) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Invalid game_id in registry.json: " + id_err);
    }
    if (!seen.insert(entry.game_id).second) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Duplicate game_id in registry.json: " + entry.game_id);
    }
    entry.display_name = elem.get_string("display_name");
    entry.content_version = elem.get_string("content_version");
    (void)read_uint64_field(elem, "entry_count", entry.entry_count);
    (void)read_uint64_field(elem, "storage_bytes", entry.storage_bytes);
    (void)read_int64_field(elem, "updated_at_ms", entry.updated_at_ms);
    if (!parse_manifest_status(elem.get_string("status"), entry.status)) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Invalid status in registry.json for " + entry.game_id);
    }
    reg.games.push_back(std::move(entry));
  }
  out = std::move(reg);
  return KnowledgeResult::success();
}

}  // namespace

// ---------------------------------------------------------------------------
// Enum conversions & pure validators
// ---------------------------------------------------------------------------
const char* to_string(KnowledgeCategory category) {
  switch (category) {
    case KnowledgeCategory::General:         return "general";
    case KnowledgeCategory::Lore:            return "lore";
    case KnowledgeCategory::Quest:           return "quest";
    case KnowledgeCategory::Boss:            return "boss";
    case KnowledgeCategory::Item:            return "item";
    case KnowledgeCategory::Mechanic:        return "mechanic";
    case KnowledgeCategory::Build:           return "build";
    case KnowledgeCategory::Collectible:     return "collectible";
    case KnowledgeCategory::Troubleshooting: return "troubleshooting";
  }
  return "general";
}

bool parse_knowledge_category(const std::string& text, KnowledgeCategory& out) {
  if (text == "general")         { out = KnowledgeCategory::General; return true; }
  if (text == "lore")            { out = KnowledgeCategory::Lore; return true; }
  if (text == "quest")           { out = KnowledgeCategory::Quest; return true; }
  if (text == "boss")            { out = KnowledgeCategory::Boss; return true; }
  if (text == "item")            { out = KnowledgeCategory::Item; return true; }
  if (text == "mechanic")        { out = KnowledgeCategory::Mechanic; return true; }
  if (text == "build")           { out = KnowledgeCategory::Build; return true; }
  if (text == "collectible")     { out = KnowledgeCategory::Collectible; return true; }
  if (text == "troubleshooting") { out = KnowledgeCategory::Troubleshooting; return true; }
  return false;
}

const char* to_string(SpoilerLevel level) {
  switch (level) {
    case SpoilerLevel::None: return "none";
    case SpoilerLevel::Mid:  return "mid";
    case SpoilerLevel::Late: return "late";
  }
  return "none";
}

bool parse_spoiler_level(const std::string& text, SpoilerLevel& out) {
  if (text == "none") { out = SpoilerLevel::None; return true; }
  if (text == "mid")  { out = SpoilerLevel::Mid; return true; }
  if (text == "late") { out = SpoilerLevel::Late; return true; }
  return false;
}

bool parse_spoiler_level(int value, SpoilerLevel& out) {
  if (value == 0) { out = SpoilerLevel::None; return true; }
  if (value == 1) { out = SpoilerLevel::Mid; return true; }
  if (value == 2) { out = SpoilerLevel::Late; return true; }
  return false;
}

const char* to_string(KnowledgeStoreStatus status) {
  switch (status) {
    case KnowledgeStoreStatus::Ok:                return "ok";
    case KnowledgeStoreStatus::NotInitialized:    return "not_initialized";
    case KnowledgeStoreStatus::NotFound:          return "not_found";
    case KnowledgeStoreStatus::AlreadyExists:     return "already_exists";
    case KnowledgeStoreStatus::InvalidArgument:   return "invalid_argument";
    case KnowledgeStoreStatus::InvalidGameId:     return "invalid_game_id";
    case KnowledgeStoreStatus::InvalidUtf8:       return "invalid_utf8";
    case KnowledgeStoreStatus::SizeLimitExceeded: return "size_limit_exceeded";
    case KnowledgeStoreStatus::CorruptData:       return "corrupt_data";
    case KnowledgeStoreStatus::PathUnsafe:        return "path_unsafe";
    case KnowledgeStoreStatus::IoError:           return "io_error";
    case KnowledgeStoreStatus::CacheSuspended:    return "cache_suspended";
  }
  return "unknown";
}

const char* to_string(ManifestStatus status) {
  switch (status) {
    case ManifestStatus::Ready:   return "ready";
    case ManifestStatus::Empty:   return "empty";
    case ManifestStatus::Corrupt: return "corrupt";
    case ManifestStatus::Missing: return "missing";
  }
  return "missing";
}

bool parse_manifest_status(const std::string& text, ManifestStatus& out) {
  if (text == "ready")   { out = ManifestStatus::Ready; return true; }
  if (text == "empty")   { out = ManifestStatus::Empty; return true; }
  if (text == "corrupt") { out = ManifestStatus::Corrupt; return true; }
  if (text == "missing") { out = ManifestStatus::Missing; return true; }
  return false;
}

bool is_valid_game_id(const std::string& game_id, std::string* reason_out) {
  auto fail = [&](const char* msg) {
    if (reason_out) *reason_out = msg;
    return false;
  };
  if (game_id.empty()) return fail("game_id cannot be empty");
  if (game_id.size() > kMaxGameIdLength) return fail("game_id exceeds maximum length (64)");
  const char first = game_id.front();
  if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) {
    return fail("game_id must start with lowercase ASCII letter or digit");
  }
  for (char ch : game_id) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                    ch == '_' || ch == '-';
    if (!ok) {
      return fail("game_id may contain only [a-z0-9_-]");
    }
  }
  return true;
}

bool is_valid_entry_id(const std::string& entry_id, std::string* reason_out) {
  auto fail = [&](const char* msg) {
    if (reason_out) *reason_out = msg;
    return false;
  };
  if (entry_id.empty()) return fail("entry id cannot be empty");
  if (entry_id.size() > kMaxEntryIdLength) return fail("entry id exceeds maximum length (64)");
  const char first = entry_id.front();
  if (!((first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') ||
        (first >= '0' && first <= '9'))) {
    return fail("entry id must start with ASCII alphanumeric character");
  }
  for (char ch : entry_id) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '.';
    if (!ok) {
      return fail("entry id contains invalid characters");
    }
  }
  if (entry_id.find("..") != std::string::npos) {
    return fail("entry id cannot contain '..'");
  }
  return true;
}

bool is_valid_utf8(const std::string& text, bool allow_control_ws, std::string* reason_out) {
  auto fail = [&](const char* msg) {
    if (reason_out) *reason_out = msg;
    return false;
  };
  const std::size_t n = text.size();
  std::size_t i = 0;
  while (i < n) {
    const unsigned char b0 = static_cast<unsigned char>(text[i]);
    if (b0 < 0x80) {
      if (b0 < 0x20 || b0 == 0x7F) {
        if (!(allow_control_ws && (b0 == '\n' || b0 == '\r' || b0 == '\t'))) {
          return fail("disallowed control byte");
        }
      }
      ++i;
      continue;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
      if (i + 1 >= n) return fail("truncated 2-byte UTF-8 sequence");
      const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
      if ((b1 & 0xC0) != 0x80) return fail("invalid continuation byte in 2-byte UTF-8");
      i += 2;
      continue;
    }
    if (b0 >= 0xE0 && b0 <= 0xEF) {
      if (i + 2 >= n) return fail("truncated 3-byte UTF-8 sequence");
      const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
        return fail("invalid continuation byte in 3-byte UTF-8");
      }
      if (b0 == 0xE0 && b1 < 0xA0) return fail("overlong 3-byte UTF-8 sequence");
      if (b0 == 0xED && b1 >= 0xA0) return fail("UTF-16 surrogate code point not allowed");
      i += 3;
      continue;
    }
    if (b0 >= 0xF0 && b0 <= 0xF4) {
      if (i + 3 >= n) return fail("truncated 4-byte UTF-8 sequence");
      const unsigned char b1 = static_cast<unsigned char>(text[i + 1]);
      const unsigned char b2 = static_cast<unsigned char>(text[i + 2]);
      const unsigned char b3 = static_cast<unsigned char>(text[i + 3]);
      if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
        return fail("invalid continuation byte in 4-byte UTF-8");
      }
      if (b0 == 0xF0 && b1 < 0x90) return fail("overlong 4-byte UTF-8 sequence");
      if (b0 == 0xF4 && b1 > 0x8F) return fail("code point above U+10FFFF");
      i += 4;
      continue;
    }
    return fail("invalid UTF-8 lead byte");
  }
  return true;
}

std::string compute_sha256_hex(const std::string& data) {
  Sha256 hasher;
  hasher.update(data);
  return hasher.final_hex();
}

// ---------------------------------------------------------------------------
// FilesystemKnowledgeStore
// ---------------------------------------------------------------------------
FilesystemKnowledgeStore::FilesystemKnowledgeStore(std::uint64_t cache_budget_bytes)
    : cache_budget_bytes_(cache_budget_bytes) {}

std::string FilesystemKnowledgeStore::games_root_locked() const {
  return join_path(root_, "games");
}

std::string FilesystemKnowledgeStore::registry_path_locked() const {
  return join_path(root_, "registry.json");
}

std::string FilesystemKnowledgeStore::game_dir_locked(const std::string& game_id) const {
  return join_path(games_root_locked(), game_id);
}

std::string FilesystemKnowledgeStore::knowledge_root() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return root_;
}

bool FilesystemKnowledgeStore::is_initialized() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return initialized_;
}

KnowledgeResult FilesystemKnowledgeStore::ensure_safe_dirs_locked(const std::string& game_id,
                                                                  std::string& game_dir_out) const {
  std::string err;
  if (!is_valid_game_id(game_id, &err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, err);
  }
  auto r = verify_real_dir(root_);
  if (!r.ok) return r;
  r = ensure_dir_safe(games_root_locked());
  if (!r.ok) return r;
  const std::string gdir = game_dir_locked(game_id);
  r = ensure_dir_safe(gdir);
  if (!r.ok) return r;
  game_dir_out = gdir;
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::init(const std::string& knowledge_root) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (knowledge_root.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                    "knowledge_root cannot be empty");
  }
  if (has_path_traversal_segment(knowledge_root)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "knowledge_root contains path traversal segment");
  }
  const std::string norm = normalize_root_path(knowledge_root);
  auto r = ensure_dir_safe(norm);
  if (!r.ok) return r;
  r = ensure_dir_safe(join_path(norm, "games"));
  if (!r.ok) return r;

  root_ = norm;
  cache_.clear();
  cache_suspended_ = false;

  KnowledgeRegistry reg;
  const std::string reg_path = registry_path_locked();
  if (!file_exists_regular(reg_path)) {
    // Refuse if reg_path is a symlink.
    int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int probe = ::open(reg_path.c_str(), flags);
    if (probe >= 0) {
      ::close(probe);
      root_.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                      "registry.json is not a regular file");
    }
    if (errno == ELOOP) {
      root_.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                      "Refusing symlink registry.json");
    }
    reg.schema_version = kKnowledgeSchemaVersion;
    reg.updated_at_ms = now_epoch_ms();
    auto sr = save_registry_locked(reg);
    if (!sr.ok) {
      root_.clear();
      return sr;
    }
  } else {
    auto lr = load_registry_locked(reg);
    if (!lr.ok) {
      root_.clear();
      return lr;
    }
  }

  initialized_ = true;
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::load_registry_locked(KnowledgeRegistry& out) const {
  std::string raw;
  auto r = read_bounded_file(registry_path_locked(), kMaxRegistryFileBytes, raw);
  if (!r.ok) return r;
  return deserialize_registry(raw, out);
}

KnowledgeResult FilesystemKnowledgeStore::save_registry_locked(const KnowledgeRegistry& reg) const {
  const std::string payload = serialize_registry(reg);
  if (payload.size() > kMaxRegistryFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "registry.json exceeds size limit");
  }
  return atomic_write_file(registry_path_locked(), payload);
}

KnowledgeResult FilesystemKnowledgeStore::load_manifest_from_disk_locked(
    const std::string& game_id,
    GameKnowledgeManifest& out,
    std::uint64_t* file_bytes_out) const {
  const std::string gdir = game_dir_locked(game_id);
  auto dv = verify_real_dir(gdir);
  if (!dv.ok) return dv;
  std::string raw;
  auto rr = read_bounded_file(join_path(gdir, "manifest.json"), kMaxManifestFileBytes, raw, file_bytes_out);
  if (!rr.ok) return rr;
  GameKnowledgeManifest m;
  auto dr = deserialize_manifest(raw, m);
  if (!dr.ok) return dr;
  if (m.game_id != game_id) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "manifest.json game_id does not match directory");
  }
  out = std::move(m);
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::load_metadata_from_disk_locked(
    const std::string& game_id,
    KnowledgeStorageMetadata& out) const {
  const std::string gdir = game_dir_locked(game_id);
  auto dv = verify_real_dir(gdir);
  if (!dv.ok) return dv;
  std::string raw;
  auto rr = read_bounded_file(join_path(gdir, "metadata.json"), kMaxMetadataFileBytes, raw);
  if (!rr.ok) return rr;
  return deserialize_metadata(raw, game_id, out);
}

std::uint64_t FilesystemKnowledgeStore::estimate_manifest_bytes(const GameKnowledgeManifest& m) {
  std::uint64_t bytes = sizeof(GameKnowledgeManifest) +
                        m.game_id.capacity() + m.display_name.capacity() +
                        m.platform.capacity() + m.content_version.capacity() +
                        m.source.capacity() + m.license.capacity() +
                        m.entries_sha256.capacity() +
                        m.categories.capacity() * sizeof(KnowledgeCategory);
  for (const auto& t : m.tags) bytes += sizeof(std::string) + t.capacity();
  return bytes;
}

std::uint64_t FilesystemKnowledgeStore::estimate_offsets_bytes(
    const std::vector<KnowledgeEntryOffset>& offsets) {
  std::uint64_t bytes = offsets.capacity() * sizeof(KnowledgeEntryOffset);
  for (const auto& o : offsets) {
    bytes += o.id.capacity() + o.content_hash.capacity();
  }
  return bytes;
}

std::uint64_t FilesystemKnowledgeStore::compute_cache_bytes_locked() const {
  std::uint64_t total = 0;
  for (const auto& kv : cache_) {
    total += kv.second.estimated_bytes;
  }
  return total;
}

void FilesystemKnowledgeStore::trim_cache_to_budget_locked() {
  if (cache_budget_bytes_ == 0) {
    cache_.clear();
    return;
  }
  // Drop offset tables first to preserve lightweight manifests.
  for (auto& kv : cache_) {
    if (compute_cache_bytes_locked() <= cache_budget_bytes_) return;
    if (kv.second.has_offsets) {
      kv.second.offsets.clear();
      kv.second.offsets.shrink_to_fit();
      kv.second.has_offsets = false;
      kv.second.estimated_bytes = estimate_manifest_bytes(kv.second.manifest);
    }
  }
  while (compute_cache_bytes_locked() > cache_budget_bytes_ && !cache_.empty()) {
    cache_.erase(cache_.begin());
  }
}

void FilesystemKnowledgeStore::update_cache_locked(
    const std::string& game_id,
    const GameKnowledgeManifest& manifest,
    const std::vector<KnowledgeEntryOffset>* offsets) {
  if (cache_suspended_ || cache_budget_bytes_ == 0) {
    return;
  }
  CachedGameData data;
  data.manifest = manifest;
  if (offsets) {
    data.offsets = *offsets;
    data.has_offsets = true;
    data.estimated_bytes = estimate_manifest_bytes(data.manifest) + estimate_offsets_bytes(data.offsets);
  } else {
    data.estimated_bytes = estimate_manifest_bytes(data.manifest);
  }
  cache_[game_id] = std::move(data);
  trim_cache_to_budget_locked();
}

void FilesystemKnowledgeStore::erase_cache_locked(const std::string& game_id) {
  cache_.erase(game_id);
}

KnowledgeResult FilesystemKnowledgeStore::register_game(const GameKnowledgeManifest& input) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }

  GameKnowledgeManifest m = input;
  if (m.schema_version == 0) m.schema_version = kKnowledgeSchemaVersion;
  if (m.updated_at_ms == 0) m.updated_at_ms = now_epoch_ms();
  m.entry_count = 0;
  m.storage_bytes = 0;
  m.entries_sha256 = compute_sha256_hex("");
  m.status = ManifestStatus::Empty;

  auto vr = validate_manifest(m);
  if (!vr.ok) return vr;

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;

  for (const auto& existing : reg.games) {
    if (existing.game_id == m.game_id) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::AlreadyExists,
                                      "Game already registered: " + m.game_id);
    }
  }

  std::string game_dir;
  auto dr = ensure_safe_dirs_locked(m.game_id, game_dir);
  if (!dr.ok) return dr;

  const std::string entries_path = join_path(game_dir, "entries.jsonl");
  const std::string manifest_path = join_path(game_dir, "manifest.json");
  const std::string metadata_path = join_path(game_dir, "metadata.json");

  auto wr = atomic_write_file(entries_path, "");
  if (!wr.ok) return wr;

  std::string manifest_raw = serialize_manifest(m);
  m.storage_bytes = manifest_raw.size();
  manifest_raw = serialize_manifest(m);

  KnowledgeStorageMetadata md;
  md.schema_version = kKnowledgeSchemaVersion;
  md.game_id = m.game_id;
  md.entry_count = 0;
  md.entries_bytes = 0;
  md.manifest_bytes = manifest_raw.size();
  md.total_bytes = manifest_raw.size();
  md.entries_sha256 = m.entries_sha256;
  md.last_updated_ms = m.updated_at_ms;
  md.last_verified_ms = m.updated_at_ms;
  md.healthy = true;
  const std::string metadata_raw = serialize_metadata(md);

  wr = atomic_write_file(manifest_path, manifest_raw);
  if (!wr.ok) return wr;
  wr = atomic_write_file(metadata_path, metadata_raw);
  if (!wr.ok) return wr;

  KnowledgeRegistryEntry re;
  re.game_id = m.game_id;
  re.display_name = m.display_name;
  re.content_version = m.content_version;
  re.entry_count = m.entry_count;
  re.storage_bytes = m.storage_bytes;
  re.updated_at_ms = m.updated_at_ms;
  re.status = m.status;
  reg.games.push_back(std::move(re));
  reg.updated_at_ms = m.updated_at_ms;

  auto sr = save_registry_locked(reg);
  if (!sr.ok) return sr;

  update_cache_locked(m.game_id, m, &md.offsets);
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::get_manifest(const std::string& game_id,
                                                       GameKnowledgeManifest& out) const {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }
  auto it = cache_.find(game_id);
  if (it != cache_.end() && !cache_suspended_) {
    out = it->second.manifest;
    return KnowledgeResult::success();
  }
  GameKnowledgeManifest loaded;
  auto lr = load_manifest_from_disk_locked(game_id, loaded);
  if (!lr.ok) return lr;
  out = loaded;
  if (!cache_suspended_ && cache_budget_bytes_ > 0) {
    CachedGameData d;
    d.manifest = loaded;
    d.estimated_bytes = estimate_manifest_bytes(d.manifest);
    cache_[game_id] = std::move(d);
    const_cast<FilesystemKnowledgeStore*>(this)->trim_cache_to_budget_locked();
  }
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::list_games(std::vector<KnowledgeRegistryEntry>& out) const {
  out.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }
  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;
  out = std::move(reg.games);
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::store_entries(
    const std::string& game_id,
    const std::vector<KnowledgeEntry>& entries) {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }
  if (entries.size() > kMaxEntriesPerGame) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Entry batch exceeds kMaxEntriesPerGame");
  }

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;
  auto reg_it = std::find_if(reg.games.begin(), reg.games.end(),
                             [&](const KnowledgeRegistryEntry& g) { return g.game_id == game_id; });
  if (reg_it == reg.games.end()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound,
                                    "Game is not registered: " + game_id);
  }

  GameKnowledgeManifest manifest;
  auto mr = load_manifest_from_disk_locked(game_id, manifest);
  if (!mr.ok) return mr;

  std::string game_dir;
  auto dr = ensure_safe_dirs_locked(game_id, game_dir);
  if (!dr.ok) return dr;

  // Validate entries, reject duplicates, compute hashes/offsets, and stage JSONL.
  std::unordered_set<std::string> seen_ids;
  seen_ids.reserve(entries.size() * 2 + 1);
  std::string jsonl_payload;
  std::vector<KnowledgeEntryOffset> offsets;
  offsets.reserve(entries.size());
  Sha256 file_hasher;
  const std::int64_t ts = now_epoch_ms();

  for (const auto& input : entries) {
    auto vr = validate_entry(input, game_id);
    if (!vr.ok) return vr;
    if (!seen_ids.insert(input.id).second) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                      "Duplicate entry id in batch: " + input.id);
    }

    KnowledgeEntry e = input;
    e.content_hash = compute_sha256_hex(e.content);
    if (e.updated_at_ms == 0) e.updated_at_ms = ts;
    const std::string line = serialize_entry_jsonl_line(e);
    if (line.size() - 1 > kMaxJsonlLineBytes) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                      "Serialized JSONL entry exceeds kMaxJsonlLineBytes: " + e.id);
    }
    if (jsonl_payload.size() + line.size() > kMaxEntriesFileBytes) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                      "entries.jsonl exceeds kMaxEntriesFileBytes");
    }

    KnowledgeEntryOffset off;
    off.id = e.id;
    off.byte_offset = jsonl_payload.size();
    off.byte_length = static_cast<std::uint32_t>(line.size());
    off.content_hash = e.content_hash;
    offsets.push_back(std::move(off));

    file_hasher.update(line);
    jsonl_payload.append(line);
  }

  const std::string entries_sha256 = file_hasher.final_hex();
  manifest.entry_count = entries.size();
  manifest.updated_at_ms = ts;
  manifest.entries_sha256 = entries_sha256;
  manifest.status = entries.empty() ? ManifestStatus::Empty : ManifestStatus::Ready;
  manifest.storage_bytes = jsonl_payload.size();
  std::string manifest_raw = serialize_manifest(manifest);
  manifest.storage_bytes = jsonl_payload.size() + manifest_raw.size();
  manifest_raw = serialize_manifest(manifest);

  KnowledgeStorageMetadata md;
  md.schema_version = kKnowledgeSchemaVersion;
  md.game_id = game_id;
  md.entry_count = entries.size();
  md.entries_bytes = jsonl_payload.size();
  md.manifest_bytes = manifest_raw.size();
  md.total_bytes = jsonl_payload.size() + manifest_raw.size();
  md.entries_sha256 = entries_sha256;
  md.last_updated_ms = ts;
  md.last_verified_ms = ts;
  md.corrupt_records_detected = 0;
  md.healthy = true;
  md.offsets = offsets;
  const std::string metadata_raw = serialize_metadata(md);
  if (metadata_raw.size() > kMaxMetadataFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "metadata.json exceeds kMaxMetadataFileBytes");
  }

  const std::string entries_path = join_path(game_dir, "entries.jsonl");
  const std::string manifest_path = join_path(game_dir, "manifest.json");
  const std::string metadata_path = join_path(game_dir, "metadata.json");

  // Stage all three temp files and fsync them before touching any live file.
  std::string entries_tmp;
  std::string manifest_tmp;
  std::string metadata_tmp;
  auto wr = write_temp_file_synced(entries_path, jsonl_payload, entries_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile entries_guard(entries_tmp);

  wr = write_temp_file_synced(manifest_path, manifest_raw, manifest_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile manifest_guard(manifest_tmp);

  wr = write_temp_file_synced(metadata_path, metadata_raw, metadata_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile metadata_guard(metadata_tmp);

  // Back up existing live files so multi-file commit can roll back if rename fails.
  const std::string entries_bak = entries_path + ".bak";
  const std::string manifest_bak = manifest_path + ".bak";
  const bool had_entries = file_exists_regular(entries_path);
  const bool had_manifest = file_exists_regular(manifest_path);

  if (had_entries) {
    std::string tmp_copy;
    std::string old_entries;
    if (read_bounded_file(entries_path, kMaxEntriesFileBytes, old_entries).ok &&
        write_temp_file_synced(entries_bak, old_entries, tmp_copy).ok) {
      std::rename(tmp_copy.c_str(), entries_bak.c_str());
    }
  }
  if (had_manifest) {
    std::string tmp_copy;
    std::string old_manifest;
    if (read_bounded_file(manifest_path, kMaxManifestFileBytes, old_manifest).ok &&
        write_temp_file_synced(manifest_bak, old_manifest, tmp_copy).ok) {
      std::rename(tmp_copy.c_str(), manifest_bak.c_str());
    }
  }

  auto cleanup_baks = [&]() {
    std::remove(entries_bak.c_str());
    std::remove(manifest_bak.c_str());
  };

  if (std::rename(entries_tmp.c_str(), entries_path.c_str()) != 0) {
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing entries.jsonl: " + std::string(std::strerror(errno)));
  }
  entries_guard.dismiss();

  if (std::rename(manifest_tmp.c_str(), manifest_path.c_str()) != 0) {
    if (had_entries && file_exists_regular(entries_bak)) {
      std::rename(entries_bak.c_str(), entries_path.c_str());
    }
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing manifest.json (rolled back entries.jsonl): " +
                                        std::string(std::strerror(errno)));
  }
  manifest_guard.dismiss();

  if (std::rename(metadata_tmp.c_str(), metadata_path.c_str()) != 0) {
    if (had_entries && file_exists_regular(entries_bak)) {
      std::rename(entries_bak.c_str(), entries_path.c_str());
    }
    if (had_manifest && file_exists_regular(manifest_bak)) {
      std::rename(manifest_bak.c_str(), manifest_path.c_str());
    }
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing metadata.json (rolled back): " +
                                        std::string(std::strerror(errno)));
  }
  metadata_guard.dismiss();
  fsync_parent_dir_best_effort(entries_path);
  cleanup_baks();

  reg_it->display_name = manifest.display_name;
  reg_it->content_version = manifest.content_version;
  reg_it->entry_count = manifest.entry_count;
  reg_it->storage_bytes = manifest.storage_bytes;
  reg_it->updated_at_ms = manifest.updated_at_ms;
  reg_it->status = manifest.status;
  reg.updated_at_ms = ts;

  auto sr = save_registry_locked(reg);
  if (!sr.ok) return sr;

  update_cache_locked(game_id, manifest, &offsets);
  return KnowledgeResult::success();
}

KnowledgeReadResult FilesystemKnowledgeStore::read_entries(
    const std::string& game_id,
    const KnowledgeReadOptions& opts) const {
  KnowledgeReadResult out;
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    out.result = KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
    return out;
  }
  const std::size_t max_entries = std::max<std::size_t>(
      1, std::min<std::size_t>(opts.max_entries, kMaxReadBatchEntries));

  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    out.result = KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
    return out;
  }

  const std::string gdir = game_dir_locked(game_id);
  auto dv = verify_real_dir(gdir);
  if (!dv.ok) {
    out.result = dv;
    return out;
  }

  ScopedFd fd;
  std::uint64_t fsize = 0;
  auto orr = open_regular_readonly(join_path(gdir, "entries.jsonl"), fd, &fsize);
  if (!orr.ok) {
    out.result = orr;
    return out;
  }
  if (opts.start_offset > fsize) {
    out.result = KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                          "start_offset exceeds entries.jsonl file size");
    return out;
  }
  if (opts.start_offset == fsize) {
    out.next_offset = fsize;
    out.has_more = false;
    out.result = KnowledgeResult::success();
    return out;
  }

  // Stream line-by-line with bounded read chunks (never loads whole file).
  constexpr std::size_t kChunkSize = 4096;
  std::uint64_t pos = opts.start_offset;
  std::uint64_t line_start = pos;
  std::string line_buf;
  line_buf.reserve(512);
  char chunk[kChunkSize];

  while (pos < fsize && out.entries.size() < max_entries) {
    const std::size_t to_read = static_cast<std::size_t>(std::min<std::uint64_t>(kChunkSize, fsize - pos));
    const ssize_t n = ::pread(fd.fd, chunk, to_read, static_cast<off_t>(pos));
    if (n < 0) {
      if (errno == EINTR) continue;
      out.result = KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                            std::string("pread failed: ") + std::strerror(errno));
      return out;
    }
    if (n == 0) break;

    for (ssize_t i = 0; i < n; ++i) {
      const char ch = chunk[i];
      ++pos;
      if (ch == '\n') {
        const std::uint64_t rec_len = pos - line_start;
        KnowledgeEntry e;
        auto dr = deserialize_entry_jsonl_line(
            line_buf, game_id, line_start, static_cast<std::uint32_t>(rec_len), opts.verify_hashes, e);
        if (!dr.ok) {
          out.corrupt_count += 1;
          out.result = dr;
          return out;
        }
        out.entries.push_back(std::move(e));
        line_buf.clear();
        line_start = pos;
        if (out.entries.size() >= max_entries) break;
      } else {
        if (line_buf.size() >= kMaxJsonlLineBytes) {
          out.corrupt_count += 1;
          out.result = KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                                "JSONL line exceeds kMaxJsonlLineBytes");
          return out;
        }
        line_buf.push_back(ch);
      }
    }
  }

  // Trailing bytes without newline indicate a truncated/partially written record.
  if (!line_buf.empty() && pos == fsize) {
    out.corrupt_count += 1;
    out.result = KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                          "Truncated JSONL record (missing trailing newline)");
    return out;
  }

  out.next_offset = line_start;
  out.has_more = (line_start < fsize);
  out.result = KnowledgeResult::success();
  return out;
}

KnowledgeResult FilesystemKnowledgeStore::read_entry_at_offset(const std::string& game_id,
                                                               std::uint64_t byte_offset,
                                                               std::uint32_t byte_length,
                                                               KnowledgeEntry& out,
                                                               bool verify_hash) const {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  if (byte_length == 0 || byte_length > kMaxJsonlLineBytes + 1) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Requested record byte_length is out of bounds");
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }
  const std::string gdir = game_dir_locked(game_id);
  auto dv = verify_real_dir(gdir);
  if (!dv.ok) return dv;

  ScopedFd fd;
  std::uint64_t fsize = 0;
  auto orr = open_regular_readonly(join_path(gdir, "entries.jsonl"), fd, &fsize);
  if (!orr.ok) return orr;
  if (byte_offset > fsize || byte_length > fsize - byte_offset) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Requested entry offset/length exceeds entries.jsonl bounds");
  }
  std::string raw;
  auto rr = read_exact_fd(fd.fd, byte_offset, byte_length, raw);
  if (!rr.ok) return rr;
  if (raw.back() != '\n') {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Record at byte_offset does not terminate with newline");
  }
  raw.pop_back();
  return deserialize_entry_jsonl_line(raw, game_id, byte_offset, byte_length, verify_hash, out);
}

KnowledgeResult FilesystemKnowledgeStore::get_metadata(const std::string& game_id,
                                                       KnowledgeStorageMetadata& out) const {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }
  return load_metadata_from_disk_locked(game_id, out);
}

KnowledgeResult FilesystemKnowledgeStore::remove_game(const std::string& game_id) {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized, "Knowledge store not initialized");
  }

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;

  auto it = std::find_if(reg.games.begin(), reg.games.end(),
                         [&](const KnowledgeRegistryEntry& g) { return g.game_id == game_id; });
  if (it == reg.games.end()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound,
                                    "Game is not registered: " + game_id);
  }

  const std::string gdir = game_dir_locked(game_id);
  auto dv = verify_real_dir(gdir);
  if (!dv.ok && dv.status == KnowledgeStoreStatus::PathUnsafe) {
    return dv;
  }

  // Persist registry removal first so a write failure never leaves a live registry
  // entry pointing at partially deleted files.
  reg.games.erase(it);
  reg.updated_at_ms = now_epoch_ms();
  auto sr = save_registry_locked(reg);
  if (!sr.ok) return sr;

  erase_cache_locked(game_id);

  if (dv.ok) {
    auto rm = remove_game_dir_contents(gdir);
    if (!rm.ok) return rm;
  }
  return KnowledgeResult::success();
}

KnowledgeHealthReport FilesystemKnowledgeStore::health_check(bool verify_entry_hashes) const {
  KnowledgeHealthReport report;
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    report.healthy = false;
    report.status = KnowledgeStoreStatus::NotInitialized;
    report.issues.push_back("Knowledge store not initialized");
    return report;
  }

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) {
    report.healthy = false;
    report.status = lr.status;
    report.issues.push_back(lr.error);
    return report;
  }

  report.registered_games = static_cast<std::uint32_t>(reg.games.size());
  report.orphaned_temp_files += scan_dir_temp_files(root_, false);

  for (const auto& entry : reg.games) {
    bool game_ok = true;
    const std::string gdir = game_dir_locked(entry.game_id);
    report.orphaned_temp_files += scan_dir_temp_files(gdir, false);

    GameKnowledgeManifest m;
    auto mr = load_manifest_from_disk_locked(entry.game_id, m);
    if (!mr.ok) {
      game_ok = false;
      report.issues.push_back(entry.game_id + ": " + mr.error);
    }

    KnowledgeStorageMetadata md;
    auto mdr = load_metadata_from_disk_locked(entry.game_id, md);
    if (!mdr.ok) {
      game_ok = false;
      report.issues.push_back(entry.game_id + ": " + mdr.error);
    }

    if (game_ok && verify_entry_hashes) {
      const std::string epath = join_path(gdir, "entries.jsonl");
      ScopedFd fd;
      std::uint64_t fsize = 0;
      auto orr = open_regular_readonly(epath, fd, &fsize);
      if (!orr.ok) {
        game_ok = false;
        report.issues.push_back(entry.game_id + ": " + orr.error);
      } else {
        Sha256 hasher;
        std::uint64_t pos = 0;
        std::uint64_t line_start = 0;
        std::uint64_t count = 0;
        std::string line_buf;
        line_buf.reserve(512);
        char chunk[4096];
        while (pos < fsize) {
          const std::size_t nread = static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(chunk), fsize - pos));
          const ssize_t n = ::pread(fd.fd, chunk, nread, static_cast<off_t>(pos));
          if (n <= 0) {
            game_ok = false;
            report.issues.push_back(entry.game_id + ": read error during hash check");
            break;
          }
          hasher.update(reinterpret_cast<const std::uint8_t*>(chunk), static_cast<std::size_t>(n));
          for (ssize_t i = 0; i < n; ++i) {
            if (chunk[i] == '\n') {
              const std::uint64_t rec_len = (pos + static_cast<std::uint64_t>(i) + 1) - line_start;
              KnowledgeEntry parsed;
              auto dr = deserialize_entry_jsonl_line(
                  line_buf, entry.game_id, line_start,
                  static_cast<std::uint32_t>(rec_len), true, parsed);
              if (!dr.ok) {
                game_ok = false;
                report.issues.push_back(entry.game_id + ": " + dr.error);
                break;
              }
              ++count;
              line_buf.clear();
              line_start = pos + static_cast<std::uint64_t>(i) + 1;
            } else {
              if (line_buf.size() >= kMaxJsonlLineBytes) {
                game_ok = false;
                report.issues.push_back(entry.game_id + ": JSONL line exceeds kMaxJsonlLineBytes");
                break;
              }
              line_buf.push_back(chunk[i]);
            }
          }
          if (!game_ok) break;
          pos += static_cast<std::uint64_t>(n);
        }
        if (game_ok && !line_buf.empty()) {
          game_ok = false;
          report.issues.push_back(entry.game_id + ": truncated trailing JSONL record");
        }
        if (game_ok && count != m.entry_count) {
          game_ok = false;
          report.issues.push_back(entry.game_id + ": entry count mismatch vs manifest");
        }
        if (game_ok && hasher.final_hex() != m.entries_sha256) {
          game_ok = false;
          report.issues.push_back(entry.game_id + ": entries_sha256 mismatch");
        }
      }
    }

    if (game_ok) {
      ++report.healthy_games;
    } else {
      ++report.corrupt_games;
    }
  }

  report.healthy = (report.corrupt_games == 0 && report.issues.empty());
  report.status = report.healthy ? KnowledgeStoreStatus::Ok : KnowledgeStoreStatus::CorruptData;
  return report;
}

KnowledgeStorageUsage FilesystemKnowledgeStore::storage_usage() const {
  KnowledgeStorageUsage usage;
  std::lock_guard<std::mutex> lock(mutex_);
  usage.cache_budget_bytes = cache_budget_bytes_;
  if (!initialized_) return usage;

  ScopedFd rfd;
  if (open_regular_readonly(registry_path_locked(), rfd, &usage.registry_bytes).ok) {
    usage.total_bytes += usage.registry_bytes;
  }

  KnowledgeRegistry reg;
  if (load_registry_locked(reg).ok) {
    usage.game_count = static_cast<std::uint32_t>(reg.games.size());
    for (const auto& g : reg.games) {
      usage.total_entries += g.entry_count;
      usage.total_bytes += g.storage_bytes;
    }
  }

  usage.cached_bytes = compute_cache_bytes_locked();
  usage.cached_manifests = cache_.size();
  for (const auto& kv : cache_) {
    if (kv.second.has_offsets) ++usage.cached_offset_tables;
  }
  return usage;
}

std::uint64_t FilesystemKnowledgeStore::evict_cache(PressureLevel level, const std::string& reason) {
  (void)reason;
  std::lock_guard<std::mutex> lock(mutex_);
  const std::uint64_t before = compute_cache_bytes_locked();
  if (level == PressureLevel::Critical) {
    cache_.clear();
    cache_suspended_ = true;
    return before;
  }
  if (level == PressureLevel::Elevated) {
    // Release heavier offset tables while keeping compact manifests cached.
    for (auto& kv : cache_) {
      if (kv.second.has_offsets) {
        kv.second.offsets.clear();
        kv.second.offsets.shrink_to_fit();
        kv.second.has_offsets = false;
        kv.second.estimated_bytes = estimate_manifest_bytes(kv.second.manifest);
      }
    }
    const std::uint64_t after = compute_cache_bytes_locked();
    return before > after ? (before - after) : 0;
  }
  if (level == PressureLevel::Normal) {
    cache_suspended_ = false;
  }
  return 0;
}

std::uint32_t FilesystemKnowledgeStore::cleanup_orphaned_temp_files() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) return 0;
  std::uint32_t removed = scan_dir_temp_files(root_, true);
  KnowledgeRegistry reg;
  if (load_registry_locked(reg).ok) {
    for (const auto& g : reg.games) {
      removed += scan_dir_temp_files(game_dir_locked(g.game_id), true);
    }
  }
  return removed;
}

namespace {

// Streams src_path into a newly created temp file beside target_path using a
// bounded 64 KiB buffer, optionally computing SHA-256 and exact byte count.
KnowledgeResult copy_file_to_temp_synced(const std::string& src_path,
                                         const std::string& target_path,
                                         std::size_t max_bytes,
                                         std::string& tmp_path_out,
                                         std::uint64_t* bytes_out = nullptr,
                                         std::string* sha256_out = nullptr) {
  tmp_path_out.clear();
  ScopedFd src_fd;
  std::uint64_t src_size = 0;
  auto orr = open_regular_readonly(src_path, src_fd, &src_size);
  if (!orr.ok) return orr;
  if (src_size > max_bytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "File exceeds bounded copy limit: " + src_path);
  }

  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::uint64_t seq = g_tmp_seq.fetch_add(1, std::memory_order_relaxed);
    const std::string candidate = target_path + ".tmp." + std::to_string(::getpid()) + "." +
                                  std::to_string(seq);
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int dst_raw = ::open(candidate.c_str(), flags, 0600);
    if (dst_raw < 0) {
      if (errno == EEXIST) continue;
      if (errno == ELOOP) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                        "Refusing symlink temp path: " + candidate);
      }
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "Cannot create temp file: " + std::string(std::strerror(errno)));
    }
    ScopedFd dst_fd(dst_raw);
    ScopedTempFile guard(candidate);

    static constexpr std::size_t kChunk = 65536;
    std::string buf(kChunk, '\0');
    Sha256 hasher;
    std::uint64_t copied = 0;
    while (true) {
      const ssize_t n = ::read(src_fd.fd, &buf[0], kChunk);
      if (n < 0) {
        if (errno == EINTR) continue;
        return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                        std::string("read failed: ") + std::strerror(errno));
      }
      if (n == 0) break;
      const std::size_t got = static_cast<std::size_t>(n);
      if (copied + got > max_bytes) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                        "Staged file grew past bounded limit during copy");
      }
      if (sha256_out) {
        hasher.update(reinterpret_cast<const std::uint8_t*>(buf.data()), got);
      }
      auto wr = write_all_fd(dst_fd.fd, buf.data(), got);
      if (!wr.ok) return wr;
      copied += got;
    }

    if (::fsync(dst_fd.fd) != 0) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("fsync failed: ") + std::strerror(errno));
    }
    const int close_rc = ::close(dst_fd.release());
    if (close_rc != 0) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("close failed: ") + std::strerror(errno));
    }
    guard.dismiss();
    tmp_path_out = candidate;
    if (bytes_out) *bytes_out = copied;
    if (sha256_out) *sha256_out = hasher.final_hex();
    return KnowledgeResult::success();
  }
  return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                  "Failed to allocate unique temp file for staged copy");
}

}  // namespace

KnowledgeResult FilesystemKnowledgeStore::update_manifest(const GameKnowledgeManifest& input) {
  std::string id_err;
  if (!is_valid_game_id(input.game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized,
                                    "Knowledge store not initialized");
  }

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;
  auto reg_it = std::find_if(reg.games.begin(), reg.games.end(),
                             [&](const KnowledgeRegistryEntry& g) { return g.game_id == input.game_id; });
  if (reg_it == reg.games.end()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound,
                                    "Game is not registered: " + input.game_id);
  }

  GameKnowledgeManifest existing;
  auto mr = load_manifest_from_disk_locked(input.game_id, existing);
  if (!mr.ok) return mr;

  GameKnowledgeManifest updated = existing;
  updated.display_name = input.display_name;
  updated.platform = input.platform;
  updated.content_version = input.content_version;
  updated.categories = input.categories;
  updated.tags = input.tags;
  updated.source = input.source;
  updated.license = input.license;
  updated.updated_at_ms = now_epoch_ms();
  auto vr = validate_manifest(updated);
  if (!vr.ok) return vr;

  std::string game_dir;
  auto dr = ensure_safe_dirs_locked(input.game_id, game_dir);
  if (!dr.ok) return dr;

  const std::string entries_path = join_path(game_dir, "entries.jsonl");
  std::uint64_t entries_bytes = 0;
  {
    ScopedFd efd;
    if (open_regular_readonly(entries_path, efd, &entries_bytes).ok) {
      updated.storage_bytes = entries_bytes;
    }
  }
  std::string manifest_raw = serialize_manifest(updated);
  updated.storage_bytes = entries_bytes + manifest_raw.size();
  manifest_raw = serialize_manifest(updated);

  const std::string manifest_path = join_path(game_dir, "manifest.json");
  auto wr = atomic_write_file(manifest_path, manifest_raw);
  if (!wr.ok) return wr;

  reg_it->display_name = updated.display_name;
  reg_it->content_version = updated.content_version;
  reg_it->storage_bytes = updated.storage_bytes;
  reg_it->updated_at_ms = updated.updated_at_ms;
  reg.updated_at_ms = updated.updated_at_ms;
  auto sr = save_registry_locked(reg);
  if (!sr.ok) return sr;

  update_cache_locked(input.game_id, updated, nullptr);
  return KnowledgeResult::success();
}

KnowledgeResult FilesystemKnowledgeStore::commit_staged_pack(
    const GameKnowledgeManifest& input,
    const std::string& staged_entries_path,
    const std::string& expected_entries_sha256,
    std::uint64_t expected_entry_count,
    const std::vector<KnowledgeEntryOffset>& offsets,
    bool allow_update,
    bool* replaced_existing_out) {
  if (replaced_existing_out) *replaced_existing_out = false;
  std::string id_err;
  if (!is_valid_game_id(input.game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  if (has_path_traversal_segment(staged_entries_path) || staged_entries_path.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "Invalid staged entries path");
  }
  if (expected_entry_count > kMaxEntriesPerGame || offsets.size() != expected_entry_count) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidArgument,
                                    "Staged entry count does not match offset table");
  }

  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotInitialized,
                                    "Knowledge store not initialized");
  }

  KnowledgeRegistry reg;
  auto lr = load_registry_locked(reg);
  if (!lr.ok) return lr;

  auto reg_it = std::find_if(reg.games.begin(), reg.games.end(),
                             [&](const KnowledgeRegistryEntry& g) { return g.game_id == input.game_id; });
  const bool exists = (reg_it != reg.games.end());
  if (exists && !allow_update) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::AlreadyExists,
                                    "Game already registered: " + input.game_id);
  }

  const std::int64_t ts = now_epoch_ms();
  GameKnowledgeManifest manifest = input;
  if (manifest.schema_version == 0) manifest.schema_version = kKnowledgeSchemaVersion;
  manifest.entry_count = expected_entry_count;
  manifest.entries_sha256 = expected_entries_sha256;
  manifest.status = expected_entry_count == 0 ? ManifestStatus::Empty : ManifestStatus::Ready;
  manifest.updated_at_ms = ts;
  auto vr = validate_manifest(manifest);
  if (!vr.ok) return vr;

  std::string game_dir;
  auto dr = ensure_safe_dirs_locked(manifest.game_id, game_dir);
  if (!dr.ok) return dr;

  const std::string entries_path = join_path(game_dir, "entries.jsonl");
  const std::string manifest_path = join_path(game_dir, "manifest.json");
  const std::string metadata_path = join_path(game_dir, "metadata.json");

  // Stream-copy staged entries into a synced temp file inside the target game
  // directory while verifying SHA-256 and size bounds (never holds full file in RAM).
  std::string entries_tmp;
  std::uint64_t staged_bytes = 0;
  std::string computed_sha;
  auto cr = copy_file_to_temp_synced(staged_entries_path, entries_path, kMaxEntriesFileBytes,
                                     entries_tmp, &staged_bytes, &computed_sha);
  if (!cr.ok) return cr;
  ScopedTempFile entries_guard(entries_tmp);

  if (expected_entries_sha256.empty() || computed_sha != expected_entries_sha256) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Staged entries.jsonl SHA-256 mismatch");
  }

  // Verify offset table bounds against the exact staged file size.
  std::uint64_t prev_end = 0;
  for (const auto& off : offsets) {
    if (off.byte_offset < prev_end || off.byte_length == 0 ||
        off.byte_offset + off.byte_length > staged_bytes) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Staged offset table out of bounds");
    }
    prev_end = off.byte_offset + off.byte_length;
  }

  manifest.storage_bytes = staged_bytes;
  std::string manifest_raw = serialize_manifest(manifest);
  manifest.storage_bytes = staged_bytes + manifest_raw.size();
  manifest_raw = serialize_manifest(manifest);
  if (manifest_raw.size() > kMaxManifestFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "manifest.json exceeds kMaxManifestFileBytes");
  }

  KnowledgeStorageMetadata md;
  md.schema_version = kKnowledgeSchemaVersion;
  md.game_id = manifest.game_id;
  md.entry_count = expected_entry_count;
  md.entries_bytes = staged_bytes;
  md.manifest_bytes = manifest_raw.size();
  md.total_bytes = staged_bytes + manifest_raw.size();
  md.entries_sha256 = computed_sha;
  md.last_updated_ms = ts;
  md.last_verified_ms = ts;
  md.corrupt_records_detected = 0;
  md.healthy = true;
  md.offsets = offsets;
  const std::string metadata_raw = serialize_metadata(md);
  if (metadata_raw.size() > kMaxMetadataFileBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "metadata.json exceeds kMaxMetadataFileBytes");
  }

  std::string manifest_tmp;
  std::string metadata_tmp;
  auto wr = write_temp_file_synced(manifest_path, manifest_raw, manifest_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile manifest_guard(manifest_tmp);

  wr = write_temp_file_synced(metadata_path, metadata_raw, metadata_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile metadata_guard(metadata_tmp);

  // Back up existing live files using bounded streaming copies for rollback safety.
  const std::string entries_bak = entries_path + ".bak";
  const std::string manifest_bak = manifest_path + ".bak";
  const std::string metadata_bak = metadata_path + ".bak";
  const bool had_entries = file_exists_regular(entries_path);
  const bool had_manifest = file_exists_regular(manifest_path);
  const bool had_metadata = file_exists_regular(metadata_path);

  auto cleanup_baks = [&]() {
    std::remove(entries_bak.c_str());
    std::remove(manifest_bak.c_str());
    std::remove(metadata_bak.c_str());
  };

  auto stage_bak = [&](const std::string& live, const std::string& bak, std::size_t cap) {
    std::string tmp_bak;
    auto br = copy_file_to_temp_synced(live, bak, cap, tmp_bak);
    if (!br.ok) return br;
    ScopedTempFile bguard(tmp_bak);
    if (std::rename(tmp_bak.c_str(), bak.c_str()) != 0) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "Failed preparing rollback backup: " + std::string(std::strerror(errno)));
    }
    bguard.dismiss();
    return KnowledgeResult::success();
  };

  if (had_entries) {
    auto br = stage_bak(entries_path, entries_bak, kMaxEntriesFileBytes);
    if (!br.ok) {
      cleanup_baks();
      return br;
    }
  }
  if (had_manifest) {
    auto br = stage_bak(manifest_path, manifest_bak, kMaxManifestFileBytes);
    if (!br.ok) {
      cleanup_baks();
      return br;
    }
  }
  if (had_metadata) {
    auto br = stage_bak(metadata_path, metadata_bak, kMaxMetadataFileBytes);
    if (!br.ok) {
      cleanup_baks();
      return br;
    }
  }

  auto rollback_live = [&](bool restore_entries, bool restore_manifest, bool restore_metadata) {
    if (restore_entries) {
      if (had_entries && file_exists_regular(entries_bak)) {
        std::rename(entries_bak.c_str(), entries_path.c_str());
      } else if (!exists) {
        std::remove(entries_path.c_str());
      }
    }
    if (restore_manifest) {
      if (had_manifest && file_exists_regular(manifest_bak)) {
        std::rename(manifest_bak.c_str(), manifest_path.c_str());
      } else if (!exists) {
        std::remove(manifest_path.c_str());
      }
    }
    if (restore_metadata) {
      if (had_metadata && file_exists_regular(metadata_bak)) {
        std::rename(metadata_bak.c_str(), metadata_path.c_str());
      } else if (!exists) {
        std::remove(metadata_path.c_str());
      }
    }
  };

  if (std::rename(entries_tmp.c_str(), entries_path.c_str()) != 0) {
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing entries.jsonl: " + std::string(std::strerror(errno)));
  }
  entries_guard.dismiss();

  if (std::rename(manifest_tmp.c_str(), manifest_path.c_str()) != 0) {
    rollback_live(true, false, false);
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing manifest.json (rolled back): " +
                                        std::string(std::strerror(errno)));
  }
  manifest_guard.dismiss();

  if (std::rename(metadata_tmp.c_str(), metadata_path.c_str()) != 0) {
    rollback_live(true, true, false);
    cleanup_baks();
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing metadata.json (rolled back): " +
                                        std::string(std::strerror(errno)));
  }
  metadata_guard.dismiss();

  if (exists) {
    reg_it->display_name = manifest.display_name;
    reg_it->content_version = manifest.content_version;
    reg_it->entry_count = manifest.entry_count;
    reg_it->storage_bytes = manifest.storage_bytes;
    reg_it->updated_at_ms = manifest.updated_at_ms;
    reg_it->status = manifest.status;
  } else {
    KnowledgeRegistryEntry re;
    re.game_id = manifest.game_id;
    re.display_name = manifest.display_name;
    re.content_version = manifest.content_version;
    re.entry_count = manifest.entry_count;
    re.storage_bytes = manifest.storage_bytes;
    re.updated_at_ms = manifest.updated_at_ms;
    re.status = manifest.status;
    reg.games.push_back(std::move(re));
  }
  reg.updated_at_ms = ts;

  auto sr = save_registry_locked(reg);
  if (!sr.ok) {
    rollback_live(true, true, true);
    cleanup_baks();
    return sr;
  }

  fsync_parent_dir_best_effort(entries_path);
  cleanup_baks();
  update_cache_locked(manifest.game_id, manifest, &offsets);
  if (replaced_existing_out) *replaced_existing_out = exists;
  return KnowledgeResult::success();
}

void register_knowledge_cache_cleanup(ResourceManager& rm, IKnowledgeStore& store) {
  rm.register_cleanup_callback(
      "knowledge_cache",
      [&store](PressureLevel level, const std::string& reason) -> std::uint64_t {
        return store.evict_cache(level, reason);
      });
}

}  // namespace orbit
