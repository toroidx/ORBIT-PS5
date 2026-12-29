// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/knowledge_retriever.hpp"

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
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_set>

#include "core/json_min.hpp"

namespace orbit {

namespace {

std::atomic<std::uint64_t> g_idx_tmp_seq{1};

constexpr char kIndexMagic[4] = {'O', 'R', 'B', 'X'};
constexpr std::size_t kIndexHeaderBytes = 40;

std::int64_t now_epoch_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

double elapsed_ms(std::chrono::steady_clock::time_point start) {
  using namespace std::chrono;
  return duration_cast<duration<double, std::milli>>(steady_clock::now() - start).count();
}

std::string join_path(const std::string& base, const std::string& leaf) {
  if (base.empty()) return leaf;
  if (base.back() == '/') return base + leaf;
  return base + "/" + leaf;
}

std::string ascii_lower_copy(const std::string& s) {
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

bool is_stop_word(const std::string& tok) {
  // Compact English stop-word list intentionally preserving short/useful gaming
  // terms such as hp, mp, xp, mk, ii, iv, ix, v, q, l1, r1, no, up, ak, 47.
  static const std::unordered_set<std::string> kStopWords = {
      "a", "an", "and", "are", "as", "at", "be", "but", "by", "can",
      "could", "did", "do", "does", "for", "from", "had", "has", "have",
      "how", "i", "in", "into", "is", "it", "its", "of", "on", "or",
      "our", "should", "that", "the", "this", "to", "was", "were", "what",
      "when", "where", "which", "who", "why", "will", "with", "would",
      "you", "your",
  };
  return kStopWords.find(tok) != kStopWords.end();
}

// Fast standard IEEE 802.3 CRC-32 for index.dat payload integrity checks.
std::uint32_t compute_crc32(const std::uint8_t* data, std::size_t len) {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < len; ++i) {
    crc ^= static_cast<std::uint32_t>(data[i]);
    for (int bit = 0; bit < 8; ++bit) {
      const std::uint32_t mask = static_cast<std::uint32_t>(-static_cast<std::int32_t>(crc & 1u));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

// Little-endian binary serialization helpers.
void append_u8(std::string& out, std::uint8_t v) { out.push_back(static_cast<char>(v)); }
void append_u16(std::string& out, std::uint16_t v) {
  out.push_back(static_cast<char>(v & 0xFFu));
  out.push_back(static_cast<char>((v >> 8) & 0xFFu));
}
void append_u32(std::string& out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((v >> (i * 8)) & 0xFFu));
}
void append_u64(std::string& out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) out.push_back(static_cast<char>((v >> (i * 8)) & 0xFFu));
}

bool read_u8(const std::string& buf, std::size_t& pos, std::uint8_t& out) {
  if (pos + 1 > buf.size()) return false;
  out = static_cast<std::uint8_t>(buf[pos++]);
  return true;
}
bool read_u16(const std::string& buf, std::size_t& pos, std::uint16_t& out) {
  if (pos + 2 > buf.size()) return false;
  out = static_cast<std::uint16_t>(static_cast<std::uint8_t>(buf[pos])) |
        static_cast<std::uint16_t>(static_cast<std::uint8_t>(buf[pos + 1]) << 8);
  pos += 2;
  return true;
}
bool read_u32(const std::string& buf, std::size_t& pos, std::uint32_t& out) {
  if (pos + 4 > buf.size()) return false;
  out = 0;
  for (int i = 0; i < 4; ++i) {
    out |= static_cast<std::uint32_t>(static_cast<std::uint8_t>(buf[pos + i])) << (i * 8);
  }
  pos += 4;
  return true;
}
bool read_u64(const std::string& buf, std::size_t& pos, std::uint64_t& out) {
  if (pos + 8 > buf.size()) return false;
  out = 0;
  for (int i = 0; i < 8; ++i) {
    out |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(buf[pos + i])) << (i * 8);
  }
  pos += 8;
  return true;
}

bool read_len_prefixed_str(const std::string& buf,
                           std::size_t& pos,
                           std::size_t max_len,
                           std::string& out) {
  std::uint16_t len = 0;
  if (!read_u16(buf, pos, len)) return false;
  if (len > max_len || pos + len > buf.size()) return false;
  out.assign(buf, pos, len);
  pos += len;
  return true;
}

// ---------------------------------------------------------------------------
// PS5-safe file helpers (O_NOFOLLOW | O_NONBLOCK + fstat; avoids lstat EPERM).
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
  const std::string dir = (slash == std::string::npos) ? "." : (slash == 0 ? "/" : path.substr(0, slash));
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_DIRECTORY
  flags |= O_DIRECTORY;
#endif
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  ScopedFd dfd(::open(dir.c_str(), flags));
  if (dfd.fd >= 0) (void)::fsync(dfd.fd);
}

KnowledgeResult stat_regular_file_size(const std::string& path, std::uint64_t& size_out) {
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  ScopedFd fd(::open(path.c_str(), flags));
  if (fd.fd < 0) {
    if (errno == ENOENT) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound, "File not found: " + path);
    }
    if (errno == ELOOP) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe, "Refusing symlink: " + path);
    }
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Cannot open " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  if (::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "Not a regular file: " + path);
  }
  size_out = static_cast<std::uint64_t>(st.st_size);
  return KnowledgeResult::success();
}

KnowledgeResult read_bounded_regular_file(const std::string& path,
                                          std::size_t max_bytes,
                                          std::string& out,
                                          std::uint64_t* file_size_out = nullptr) {
  out.clear();
  int flags = O_RDONLY | O_NONBLOCK;
#ifdef O_NOFOLLOW
  flags |= O_NOFOLLOW;
#endif
  ScopedFd fd(::open(path.c_str(), flags));
  if (fd.fd < 0) {
    if (errno == ENOENT) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound, "File not found: " + path);
    }
    if (errno == ELOOP) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe, "Refusing symlink: " + path);
    }
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Cannot open " + path + ": " + std::strerror(errno));
  }
  struct stat st = {};
  if (::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                    "Not a regular file: " + path);
  }
  const std::uint64_t fsize = static_cast<std::uint64_t>(st.st_size);
  if (fsize > max_bytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Index file exceeds bounded limit: " + path);
  }
  if (file_size_out) *file_size_out = fsize;
  out.resize(static_cast<std::size_t>(fsize));
  std::size_t total = 0;
  while (total < fsize) {
    const ssize_t n = ::pread(fd.fd, &out[total], static_cast<std::size_t>(fsize) - total,
                              static_cast<off_t>(total));
    if (n < 0) {
      if (errno == EINTR) continue;
      out.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("pread failed: ") + std::strerror(errno));
    }
    if (n == 0) {
      out.clear();
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                      "Truncated index file read: " + path);
    }
    total += static_cast<std::size_t>(n);
  }
  return KnowledgeResult::success();
}

KnowledgeResult write_temp_synced(const std::string& target,
                                  const std::string& payload,
                                  std::string& tmp_out) {
  tmp_out.clear();
  for (int attempt = 0; attempt < 8; ++attempt) {
    const std::string candidate =
        target + "." + std::to_string(static_cast<unsigned long>(::getpid())) + "." +
        std::to_string(g_idx_tmp_seq.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int fd = ::open(candidate.c_str(), flags, 0600);
    if (fd < 0) {
      if (errno == EEXIST) continue;
      if (errno == ELOOP) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::PathUnsafe,
                                        "Refusing symlink temp path: " + candidate);
      }
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      "Cannot create index temp file: " + std::string(std::strerror(errno)));
    }
    ScopedFd sfd(fd);
    std::size_t written = 0;
    while (written < payload.size()) {
      const ssize_t n = ::write(sfd.fd, payload.data() + written, payload.size() - written);
      if (n < 0) {
        if (errno == EINTR) continue;
        ::close(sfd.release());
        std::remove(candidate.c_str());
        return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                        std::string("Index write failed: ") + std::strerror(errno));
      }
      written += static_cast<std::size_t>(n);
    }
    if (::fsync(sfd.fd) != 0) {
      const int e = errno;
      ::close(sfd.release());
      std::remove(candidate.c_str());
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("Index fsync failed: ") + std::strerror(e));
    }
    if (::close(sfd.release()) != 0) {
      const int e = errno;
      std::remove(candidate.c_str());
      return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                      std::string("Index close failed: ") + std::strerror(e));
    }
    tmp_out = candidate;
    return KnowledgeResult::success();
  }
  return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                  "Could not allocate unique index temp file");
}

bool read_u64_json(const json::Value& obj, const char* key, std::uint64_t& out) {
  const auto* v = obj.get(key);
  if (!v || !v->is_number() || !std::isfinite(v->num_val) || v->num_val < 0.0 ||
      std::floor(v->num_val) != v->num_val) {
    return false;
  }
  out = static_cast<std::uint64_t>(v->num_val);
  return true;
}

bool read_u32_json(const json::Value& obj, const char* key, std::uint32_t& out) {
  std::uint64_t tmp = 0;
  if (!read_u64_json(obj, key, tmp) || tmp > std::numeric_limits<std::uint32_t>::max()) {
    return false;
  }
  out = static_cast<std::uint32_t>(tmp);
  return true;
}

// Checks whether a full word sequence appears as a token-bounded phrase inside haystack.
bool contains_bounded_phrase(const std::string& haystack, const std::string& needle) {
  if (needle.empty() || haystack.size() < needle.size()) return false;
  std::size_t pos = 0;
  while ((pos = haystack.find(needle, pos)) != std::string::npos) {
    const bool left_ok = (pos == 0 || haystack[pos - 1] == ' ');
    const std::size_t end = pos + needle.size();
    const bool right_ok = (end == haystack.size() || haystack[end] == ' ');
    if (left_ok && right_ok) return true;
    ++pos;
  }
  return false;
}

// Returns true if the token starts a valid UTF-8 character and advances len accordingly.
std::size_t utf8_char_len(const std::string& s, std::size_t pos) {
  const unsigned char b0 = static_cast<unsigned char>(s[pos]);
  if (b0 < 0x80) return 1;
  if (b0 >= 0xC2 && b0 <= 0xDF && pos + 1 < s.size() &&
      (static_cast<unsigned char>(s[pos + 1]) & 0xC0) == 0x80) {
    return 2;
  }
  if (b0 >= 0xE0 && b0 <= 0xEF && pos + 2 < s.size() &&
      (static_cast<unsigned char>(s[pos + 1]) & 0xC0) == 0x80 &&
      (static_cast<unsigned char>(s[pos + 2]) & 0xC0) == 0x80) {
    if ((b0 == 0xE0 && static_cast<unsigned char>(s[pos + 1]) < 0xA0) ||
        (b0 == 0xED && static_cast<unsigned char>(s[pos + 1]) >= 0xA0)) {
      return 0;  // invalid
    }
    return 3;
  }
  if (b0 >= 0xF0 && b0 <= 0xF4 && pos + 3 < s.size() &&
      (static_cast<unsigned char>(s[pos + 1]) & 0xC0) == 0x80 &&
      (static_cast<unsigned char>(s[pos + 2]) & 0xC0) == 0x80 &&
      (static_cast<unsigned char>(s[pos + 3]) & 0xC0) == 0x80) {
    if ((b0 == 0xF0 && static_cast<unsigned char>(s[pos + 1]) < 0x90) ||
        (b0 == 0xF4 && static_cast<unsigned char>(s[pos + 1]) > 0x8F)) {
      return 0;  // invalid
    }
    return 4;
  }
  return 0;
}

bool is_ascii_word_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// Strips trailing ASCII possessive "'s" or UTF-8 right single quote "’s" if present.
bool is_possessive_suffix(const std::string& text, std::size_t pos) {
  if (pos + 1 < text.size() && text[pos] == '\'' &&
      (text[pos + 1] == 's' || text[pos + 1] == 'S')) {
    const bool end_ok = (pos + 2 >= text.size()) ||
                        (!is_ascii_word_char(static_cast<unsigned char>(text[pos + 2])) &&
                         static_cast<unsigned char>(text[pos + 2]) < 0x80);
    return end_ok;
  }
  if (pos + 3 < text.size() &&
      static_cast<unsigned char>(text[pos]) == 0xE2 &&
      static_cast<unsigned char>(text[pos + 1]) == 0x80 &&
      static_cast<unsigned char>(text[pos + 2]) == 0x99 &&
      (text[pos + 3] == 's' || text[pos + 3] == 'S')) {
    const bool end_ok = (pos + 4 >= text.size()) ||
                        (!is_ascii_word_char(static_cast<unsigned char>(text[pos + 4])) &&
                         static_cast<unsigned char>(text[pos + 4]) < 0x80);
    return end_ok;
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Deterministic UTF-8-safe tokenizer & phrase normalizer
// ---------------------------------------------------------------------------
std::vector<std::string> tokenize_knowledge_text(const std::string& text,
                                                 std::size_t max_tokens,
                                                 bool filter_stop_words) {
  std::vector<std::string> tokens;
  if (text.empty() || max_tokens == 0) return tokens;

  std::string current;
  current.reserve(32);

  auto flush_token = [&]() {
    if (current.empty()) return;
    if (!filter_stop_words || !is_stop_word(current)) {
      if (tokens.size() < max_tokens) {
        tokens.push_back(current);
      }
    }
    current.clear();
  };

  std::size_t i = 0;
  const std::size_t n = text.size();
  while (i < n && tokens.size() < max_tokens) {
    const unsigned char b0 = static_cast<unsigned char>(text[i]);
    if (b0 < 0x80) {
      if (is_ascii_word_char(b0)) {
        const char lower = (b0 >= 'A' && b0 <= 'Z') ? static_cast<char>(b0 - 'A' + 'a')
                                                    : static_cast<char>(b0);
        if (current.size() < kMaxTokenLength) {
          current.push_back(lower);
        }
        ++i;
      } else if (is_possessive_suffix(text, i)) {
        // Drop possessive 's cleanly without splitting into stray "s".
        flush_token();
        i += 2;
      } else {
        flush_token();
        ++i;
      }
    } else {
      // UTF-8 multibyte sequence: keep valid non-punctuation characters intact.
      if (is_possessive_suffix(text, i)) {
        flush_token();
        i += 4;
        continue;
      }
      const std::size_t clen = utf8_char_len(text, i);
      if (clen == 0) {
        // Skip invalid byte defensively without throwing or splitting valid chars.
        flush_token();
        ++i;
        continue;
      }
      // Treat common UTF-8 punctuation dashes/quotes (U+2010..U+2027) as delimiters.
      if (clen == 3 &&
          static_cast<unsigned char>(text[i]) == 0xE2 &&
          static_cast<unsigned char>(text[i + 1]) == 0x80 &&
          static_cast<unsigned char>(text[i + 2]) >= 0x90 &&
          static_cast<unsigned char>(text[i + 2]) <= 0xA7) {
        flush_token();
      } else {
        if (current.size() + clen <= kMaxTokenLength) {
          current.append(text, i, clen);
        }
      }
      i += clen;
    }
  }
  flush_token();
  return tokens;
}

std::string normalize_knowledge_phrase(const std::string& text) {
  const auto tokens = tokenize_knowledge_text(text, kMaxDocTokens, false);
  std::string out;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (i > 0) out.push_back(' ');
    out.append(tokens[i]);
  }
  return out;
}

// ---------------------------------------------------------------------------
// Bm25KnowledgeRetriever
// ---------------------------------------------------------------------------
Bm25KnowledgeRetriever::Bm25KnowledgeRetriever(IKnowledgeStore& store,
                                               Bm25Config config,
                                               std::uint64_t index_budget_bytes,
                                               std::uint64_t search_buffer_budget_bytes)
    : store_(store),
      config_(config),
      index_budget_bytes_(index_budget_bytes),
      search_buffer_budget_bytes_(search_buffer_budget_bytes) {}

void Bm25KnowledgeRetriever::set_config(const Bm25Config& config) {
  std::lock_guard<std::mutex> lock(mutex_);
  config_ = config;
}

Bm25Config Bm25KnowledgeRetriever::config() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return config_;
}

void Bm25KnowledgeRetriever::set_budgets(std::uint64_t index_budget_bytes,
                                         std::uint64_t search_buffer_budget_bytes) {
  std::lock_guard<std::mutex> lock(mutex_);
  index_budget_bytes_ = index_budget_bytes;
  search_buffer_budget_bytes_ = search_buffer_budget_bytes;
  if (index_loaded_ && index_.estimated_ram_bytes > index_budget_bytes_) {
    release_index_locked();
    low_memory_mode_ = true;
  }
  if (compute_search_buffer_bytes_locked() > search_buffer_budget_bytes_) {
    shrink_search_buffers_locked();
  }
}

void Bm25KnowledgeRetriever::release_index_locked() {
  index_ = InvertedIndex{};
  index_loaded_ = false;
  index_loaded_from_disk_ = false;
  index_rebuilt_ = false;
}

void Bm25KnowledgeRetriever::shrink_search_buffers_locked() {
  score_buf_.clear();
  score_buf_.shrink_to_fit();
  bm25_buf_.clear();
  bm25_buf_.shrink_to_fit();
  title_hits_buf_.clear();
  title_hits_buf_.shrink_to_fit();
  tag_hits_buf_.clear();
  tag_hits_buf_.shrink_to_fit();
  seen_stamp_buf_.clear();
  seen_stamp_buf_.shrink_to_fit();
  touched_docs_buf_.clear();
  touched_docs_buf_.shrink_to_fit();
  current_stamp_ = 1;
}

std::uint64_t Bm25KnowledgeRetriever::compute_search_buffer_bytes_locked() const {
  return score_buf_.capacity() * sizeof(double) +
         bm25_buf_.capacity() * sizeof(double) +
         title_hits_buf_.capacity() * sizeof(std::uint16_t) +
         tag_hits_buf_.capacity() * sizeof(std::uint16_t) +
         seen_stamp_buf_.capacity() * sizeof(std::uint32_t) +
         touched_docs_buf_.capacity() * sizeof(std::uint32_t);
}

std::uint64_t Bm25KnowledgeRetriever::estimate_index_bytes(const InvertedIndex& idx) {
  std::uint64_t bytes = sizeof(InvertedIndex) +
                        idx.game_id.capacity() +
                        idx.source_entries_sha256.capacity() +
                        idx.source_content_version.capacity();
  bytes += idx.docs.capacity() * sizeof(IndexedDoc);
  for (const auto& d : idx.docs) {
    bytes += d.id.capacity() + d.normalized_title.capacity();
    bytes += d.tags_lower.capacity() * sizeof(std::string);
    for (const auto& t : d.tags_lower) bytes += t.capacity();
  }
  bytes += idx.terms.capacity() * sizeof(std::string);
  for (const auto& term : idx.terms) bytes += term.capacity();
  // Conservative estimate for unordered_map bucket array + nodes.
  bytes += static_cast<std::uint64_t>(idx.term_to_id.bucket_count()) * sizeof(void*) +
           static_cast<std::uint64_t>(idx.term_to_id.size()) *
               (sizeof(std::string) + sizeof(std::uint32_t) + sizeof(void*) * 2);
  bytes += idx.postings.capacity() * sizeof(std::vector<Posting>);
  for (const auto& p : idx.postings) {
    bytes += p.capacity() * sizeof(Posting);
  }
  return bytes;
}

bool Bm25KnowledgeRetriever::validate_index_offsets_locked(
    const InvertedIndex& idx,
    std::uint64_t actual_entries_size) const {
  if (idx.docs.size() != idx.source_entry_count) return false;
  std::uint64_t prev_end = 0;
  for (const auto& doc : idx.docs) {
    if (doc.byte_length == 0 || doc.byte_length > kMaxJsonlLineBytes + 1) return false;
    if (doc.byte_offset > actual_entries_size ||
        doc.byte_length > actual_entries_size - doc.byte_offset) {
      return false;
    }
    if (doc.byte_offset < prev_end) return false;  // Overlapping or out-of-order
    prev_end = doc.byte_offset + doc.byte_length;
  }
  // Verify postings only reference valid doc indices.
  const std::uint32_t doc_count = static_cast<std::uint32_t>(idx.docs.size());
  for (const auto& plist : idx.postings) {
    for (const auto& p : plist) {
      if (p.doc_idx >= doc_count || p.tf == 0) return false;
    }
  }
  return true;
}

KnowledgeResult Bm25KnowledgeRetriever::persist_index_locked(
    const std::string& game_id,
    const InvertedIndex& idx,
    std::uint64_t* dat_bytes_out) const {
  const std::string root = store_.knowledge_root();
  if (root.empty()) {
    return KnowledgeResult::success();  // In-memory-only store backend.
  }
  const std::string gdir = join_path(join_path(root, "games"), game_id);
  const std::string dat_path = join_path(gdir, "index.dat");
  const std::string meta_path = join_path(gdir, "index.meta.json");

  // Serialize binary payload after the 40-byte header.
  std::string payload;
  payload.reserve(idx.docs.size() * 64 + idx.terms.size() * 32);

  for (const auto& d : idx.docs) {
    if (d.id.size() > 0xFFFFu || d.normalized_title.size() > 0xFFFFu || d.tags_lower.size() > 255u) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                      "Indexed doc metadata exceeds binary index limits");
    }
    append_u16(payload, static_cast<std::uint16_t>(d.id.size()));
    payload.append(d.id);
    append_u16(payload, static_cast<std::uint16_t>(d.normalized_title.size()));
    payload.append(d.normalized_title);
    append_u8(payload, static_cast<std::uint8_t>(d.category));
    append_u8(payload, static_cast<std::uint8_t>(d.spoiler_level));
    append_u8(payload, static_cast<std::uint8_t>(d.tags_lower.size()));
    for (const auto& tag : d.tags_lower) {
      if (tag.size() > 0xFFFFu) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                        "Tag exceeds binary index limit");
      }
      append_u16(payload, static_cast<std::uint16_t>(tag.size()));
      payload.append(tag);
    }
    append_u64(payload, d.byte_offset);
    append_u32(payload, d.byte_length);
    append_u32(payload, d.doc_len);
  }

  for (std::size_t ti = 0; ti < idx.terms.size(); ++ti) {
    const std::string& term = idx.terms[ti];
    const auto& plist = idx.postings[ti];
    if (term.size() > 0xFFFFu) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                      "Term exceeds binary index limit");
    }
    append_u16(payload, static_cast<std::uint16_t>(term.size()));
    payload.append(term);
    append_u32(payload, static_cast<std::uint32_t>(plist.size()));
    for (const auto& p : plist) {
      append_u32(payload, p.doc_idx);
      append_u16(payload, p.tf);
      append_u8(payload, p.flags);
      append_u8(payload, 0);
    }
  }

  if (kIndexHeaderBytes + payload.size() > kMaxIndexDatBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                    "Serialized index.dat exceeds kMaxIndexDatBytes");
  }

  const std::uint32_t crc = compute_crc32(
      reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());

  std::string dat;
  dat.reserve(kIndexHeaderBytes + payload.size());
  dat.append(kIndexMagic, 4);
  append_u32(dat, kKnowledgeIndexFormatVersion);
  append_u32(dat, static_cast<std::uint32_t>(idx.docs.size()));
  append_u32(dat, static_cast<std::uint32_t>(idx.terms.size()));
  append_u64(dat, idx.total_doc_len);
  append_u64(dat, idx.source_entries_bytes);
  append_u32(dat, crc);
  append_u32(dat, 0u);  // reserved flags
  dat.append(payload);

  const double avgdl = idx.docs.empty() ? 0.0
                                        : static_cast<double>(idx.total_doc_len) /
                                              static_cast<double>(idx.docs.size());
  const std::string dat_sha256 = compute_sha256_hex(dat);

  const auto meta_obj = json::Value::make_object({
      {"schema_version", json::Value::make_number(static_cast<double>(kKnowledgeSchemaVersion))},
      {"index_format_version", json::Value::make_number(static_cast<double>(kKnowledgeIndexFormatVersion))},
      {"game_id", json::Value::make_string(game_id)},
      {"source_entries_sha256", json::Value::make_string(idx.source_entries_sha256)},
      {"source_entries_bytes", json::Value::make_number(static_cast<double>(idx.source_entries_bytes))},
      {"source_entry_count", json::Value::make_number(static_cast<double>(idx.source_entry_count))},
      {"source_content_version", json::Value::make_string(idx.source_content_version)},
      {"index_dat_bytes", json::Value::make_number(static_cast<double>(dat.size()))},
      {"index_dat_sha256", json::Value::make_string(dat_sha256)},
      {"doc_count", json::Value::make_number(static_cast<double>(idx.docs.size()))},
      {"term_count", json::Value::make_number(static_cast<double>(idx.terms.size()))},
      {"avg_doc_length", json::Value::make_number(avgdl)},
      {"built_at_ms", json::Value::make_number(static_cast<double>(now_epoch_ms()))},
      {"offsets_validated", json::Value::make_bool(true)},
  });
  const std::string meta_raw = json::stringify(meta_obj) + "\n";

  // Write & fsync both temp files before committing either live file.
  std::string dat_tmp;
  std::string meta_tmp;
  auto wr = write_temp_synced(dat_path, dat, dat_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile dat_guard(dat_tmp);

  wr = write_temp_synced(meta_path, meta_raw, meta_tmp);
  if (!wr.ok) return wr;
  ScopedTempFile meta_guard(meta_tmp);

  if (std::rename(dat_tmp.c_str(), dat_path.c_str()) != 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing index.dat: " + std::string(std::strerror(errno)));
  }
  dat_guard.dismiss();

  if (std::rename(meta_tmp.c_str(), meta_path.c_str()) != 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::IoError,
                                    "Failed committing index.meta.json: " + std::string(std::strerror(errno)));
  }
  meta_guard.dismiss();
  fsync_parent_dir_best_effort(dat_path);

  if (dat_bytes_out) *dat_bytes_out = dat.size();
  return KnowledgeResult::success();
}

KnowledgeResult Bm25KnowledgeRetriever::try_load_persisted_index_locked(
    const std::string& game_id,
    const GameKnowledgeManifest& manifest,
    std::uint64_t actual_entries_size,
    InvertedIndex& out,
    std::uint64_t* dat_bytes_out) const {
  const std::string root = store_.knowledge_root();
  if (root.empty()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::NotFound, "No persistent root");
  }
  const std::string gdir = join_path(join_path(root, "games"), game_id);
  const std::string dat_path = join_path(gdir, "index.dat");
  const std::string meta_path = join_path(gdir, "index.meta.json");

  std::string meta_raw;
  auto mr = read_bounded_regular_file(meta_path, kMaxIndexMetaBytes, meta_raw);
  if (!mr.ok) return mr;
  if (!is_valid_utf8(meta_raw, true)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidUtf8, "Invalid UTF-8 in index.meta.json");
  }
  const auto parsed = json::parse(meta_raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Malformed index.meta.json");
  }
  const auto& mv = parsed.value;
  std::uint32_t fmt_ver = 0;
  std::uint64_t src_bytes = 0;
  std::uint64_t src_count = 0;
  std::uint64_t expected_dat_bytes = 0;
  if (!read_u32_json(mv, "index_format_version", fmt_ver) || fmt_ver != kKnowledgeIndexFormatVersion) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Unsupported index_format_version");
  }
  if (mv.get_string("game_id") != game_id) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "index.meta.json game_id mismatch");
  }
  if (!read_u64_json(mv, "source_entries_bytes", src_bytes) || src_bytes != actual_entries_size) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Stale index: entries.jsonl size changed");
  }
  if (!read_u64_json(mv, "source_entry_count", src_count) || src_count != manifest.entry_count) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Stale index: entry count changed");
  }
  if (mv.get_string("source_entries_sha256") != manifest.entries_sha256) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Stale index: source SHA-256 changed");
  }
  if (mv.get_string("source_content_version") != manifest.content_version) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Stale index: content_version changed");
  }
  if (!read_u64_json(mv, "index_dat_bytes", expected_dat_bytes) || expected_dat_bytes < kIndexHeaderBytes ||
      expected_dat_bytes > kMaxIndexDatBytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid index_dat_bytes in index.meta.json");
  }
  const std::string expected_dat_sha = mv.get_string("index_dat_sha256");

  std::string dat;
  std::uint64_t actual_dat_size = 0;
  auto dr = read_bounded_regular_file(dat_path, kMaxIndexDatBytes, dat, &actual_dat_size);
  if (!dr.ok) return dr;
  if (actual_dat_size != expected_dat_bytes) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "index.dat size mismatch");
  }
  if (expected_dat_sha.empty() || compute_sha256_hex(dat) != expected_dat_sha) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "index.dat SHA-256 mismatch");
  }
  if (dat.size() < kIndexHeaderBytes || std::memcmp(dat.data(), kIndexMagic, 4) != 0) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid index.dat magic");
  }

  std::size_t pos = 4;
  std::uint32_t bin_ver = 0;
  std::uint32_t doc_count = 0;
  std::uint32_t term_count = 0;
  std::uint64_t total_doc_len = 0;
  std::uint64_t hdr_src_bytes = 0;
  std::uint32_t expected_crc = 0;
  std::uint32_t hdr_flags = 0;
  if (!read_u32(dat, pos, bin_ver) || !read_u32(dat, pos, doc_count) ||
      !read_u32(dat, pos, term_count) || !read_u64(dat, pos, total_doc_len) ||
      !read_u64(dat, pos, hdr_src_bytes) || !read_u32(dat, pos, expected_crc) ||
      !read_u32(dat, pos, hdr_flags)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Truncated index.dat header");
  }
  if (bin_ver != kKnowledgeIndexFormatVersion || doc_count != manifest.entry_count ||
      doc_count > kMaxEntriesPerGame || term_count > kMaxIndexTermCount ||
      hdr_src_bytes != actual_entries_size) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Incompatible index.dat header");
  }
  const std::uint32_t actual_crc = compute_crc32(
      reinterpret_cast<const std::uint8_t*>(dat.data() + kIndexHeaderBytes),
      dat.size() - kIndexHeaderBytes);
  if (actual_crc != expected_crc) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "index.dat CRC-32 mismatch");
  }

  InvertedIndex idx;
  idx.game_id = game_id;
  idx.source_entries_sha256 = manifest.entries_sha256;
  idx.source_content_version = manifest.content_version;
  idx.source_entries_bytes = actual_entries_size;
  idx.source_entry_count = manifest.entry_count;
  idx.total_doc_len = total_doc_len;
  idx.docs.reserve(doc_count);

  std::uint64_t sum_doc_len = 0;
  for (std::uint32_t i = 0; i < doc_count; ++i) {
    IndexedDoc d;
    std::uint8_t cat = 0;
    std::uint8_t sp = 0;
    std::uint8_t tag_count = 0;
    if (!read_len_prefixed_str(dat, pos, kMaxEntryIdLength, d.id) ||
        !read_len_prefixed_str(dat, pos, kMaxTitleLength * 2, d.normalized_title) ||
        !read_u8(dat, pos, cat) || !read_u8(dat, pos, sp) || !read_u8(dat, pos, tag_count)) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Truncated index doc record");
    }
    if (cat > static_cast<std::uint8_t>(KnowledgeCategory::Troubleshooting) ||
        sp > static_cast<std::uint8_t>(SpoilerLevel::Late) || tag_count > kMaxTagCount) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Invalid enum/tag_count in index");
    }
    d.category = static_cast<KnowledgeCategory>(cat);
    d.spoiler_level = static_cast<SpoilerLevel>(sp);
    d.tags_lower.reserve(tag_count);
    for (std::uint8_t t = 0; t < tag_count; ++t) {
      std::string tag;
      if (!read_len_prefixed_str(dat, pos, kMaxTagLength, tag)) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Truncated index doc tag");
      }
      d.tags_lower.push_back(std::move(tag));
    }
    if (!read_u64(dat, pos, d.byte_offset) || !read_u32(dat, pos, d.byte_length) ||
        !read_u32(dat, pos, d.doc_len)) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Truncated index doc offset");
    }
    sum_doc_len += d.doc_len;
    idx.docs.push_back(std::move(d));
  }
  if (sum_doc_len != total_doc_len) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "total_doc_len mismatch in index.dat");
  }

  idx.terms.reserve(term_count);
  idx.term_to_id.reserve(term_count * 2 + 1);
  idx.postings.reserve(term_count);
  for (std::uint32_t ti = 0; ti < term_count; ++ti) {
    std::string term;
    std::uint32_t pcount = 0;
    if (!read_len_prefixed_str(dat, pos, kMaxTokenLength, term) ||
        !read_u32(dat, pos, pcount) || pcount == 0 || pcount > doc_count) {
      return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Corrupt term entry in index.dat");
    }
    std::vector<Posting> plist;
    plist.reserve(pcount);
    for (std::uint32_t pi = 0; pi < pcount; ++pi) {
      Posting p;
      if (!read_u32(dat, pos, p.doc_idx) || !read_u16(dat, pos, p.tf) ||
          !read_u8(dat, pos, p.flags) || !read_u8(dat, pos, p.reserved)) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Truncated posting in index.dat");
      }
      if (p.doc_idx >= doc_count || p.tf == 0) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Out-of-range posting in index.dat");
      }
      plist.push_back(p);
    }
    idx.term_to_id.emplace(term, ti);
    idx.terms.push_back(std::move(term));
    idx.postings.push_back(std::move(plist));
  }
  if (pos != dat.size()) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData, "Trailing garbage in index.dat");
  }

  if (!validate_index_offsets_locked(idx, actual_entries_size)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Persisted byte offsets failed validation against entries.jsonl");
  }

  // Also cross-check against metadata.json offset table when available.
  KnowledgeStorageMetadata md;
  if (store_.get_metadata(game_id, md).ok && md.offsets.size() == idx.docs.size()) {
    for (std::size_t i = 0; i < md.offsets.size(); ++i) {
      if (idx.docs[i].id != md.offsets[i].id ||
          idx.docs[i].byte_offset != md.offsets[i].byte_offset ||
          idx.docs[i].byte_length != md.offsets[i].byte_length) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                        "Persisted index offsets diverge from metadata.json");
      }
    }
  }

  idx.estimated_ram_bytes = estimate_index_bytes(idx);
  out = std::move(idx);
  if (dat_bytes_out) *dat_bytes_out = dat.size();
  return KnowledgeResult::success();
}

KnowledgeResult Bm25KnowledgeRetriever::rebuild_index_from_store_locked(
    const std::string& game_id,
    const GameKnowledgeManifest& manifest,
    std::uint64_t actual_entries_size,
    InvertedIndex& out,
    std::uint64_t* dat_bytes_out) {
  InvertedIndex idx;
  idx.game_id = game_id;
  idx.source_entries_sha256 = manifest.entries_sha256;
  idx.source_content_version = manifest.content_version;
  idx.source_entries_bytes = actual_entries_size;
  idx.source_entry_count = manifest.entry_count;

  std::uint64_t offset = 0;
  bool has_more = true;
  std::unordered_map<std::string, std::pair<std::uint16_t, std::uint8_t>> doc_terms;

  while (has_more) {
    KnowledgeReadOptions ropts;
    ropts.max_entries = kDefaultReadBatchEntries;
    ropts.start_offset = offset;
    ropts.verify_hashes = true;
    const KnowledgeReadResult batch = store_.read_entries(game_id, ropts);
    if (!batch.result.ok) {
      return batch.result;
    }

    for (const auto& entry : batch.entries) {
      if (idx.docs.size() >= kMaxEntriesPerGame) {
        return KnowledgeResult::failure(KnowledgeStoreStatus::SizeLimitExceeded,
                                        "Game exceeds kMaxEntriesPerGame during indexing");
      }
      const std::uint32_t doc_idx = static_cast<std::uint32_t>(idx.docs.size());
      IndexedDoc doc;
      doc.id = entry.id;
      doc.normalized_title = normalize_knowledge_phrase(entry.title);
      doc.category = entry.category;
      doc.spoiler_level = entry.spoiler_level;
      doc.byte_offset = entry.byte_offset;
      doc.byte_length = entry.byte_length;
      doc.tags_lower.reserve(entry.tags.size());
      for (const auto& tag : entry.tags) {
        doc.tags_lower.push_back(ascii_lower_copy(tag));
      }

      doc_terms.clear();
      std::uint32_t doc_len = 0;

      // Index title tokens (marked kPostingTitle).
      for (const auto& tok : tokenize_knowledge_text(entry.title, kMaxDocTokens, true)) {
        auto& slot = doc_terms[tok];
        if (slot.first < std::numeric_limits<std::uint16_t>::max()) ++slot.first;
        slot.second |= kPostingTitle;
        ++doc_len;
      }

      // Index tag tokens (marked kPostingTag).
      for (const auto& tag : entry.tags) {
        for (const auto& tok : tokenize_knowledge_text(tag, 16, true)) {
          auto& slot = doc_terms[tok];
          if (slot.first < std::numeric_limits<std::uint16_t>::max()) ++slot.first;
          slot.second |= kPostingTag;
          ++doc_len;
        }
      }

      // Index body tokens (bounded by kMaxDocTokens).
      for (const auto& tok : tokenize_knowledge_text(entry.content, kMaxDocTokens, true)) {
        auto& slot = doc_terms[tok];
        if (slot.first < std::numeric_limits<std::uint16_t>::max()) ++slot.first;
        ++doc_len;
      }

      doc.doc_len = doc_len;
      idx.total_doc_len += doc_len;
      idx.docs.push_back(std::move(doc));

      for (const auto& kv : doc_terms) {
        auto it = idx.term_to_id.find(kv.first);
        std::uint32_t tid = 0;
        if (it == idx.term_to_id.end()) {
          if (idx.terms.size() >= kMaxIndexTermCount) continue;
          tid = static_cast<std::uint32_t>(idx.terms.size());
          idx.term_to_id.emplace(kv.first, tid);
          idx.terms.push_back(kv.first);
          idx.postings.emplace_back();
        } else {
          tid = it->second;
        }
        idx.postings[tid].push_back(Posting{doc_idx, kv.second.first, kv.second.second, 0});
      }
    }

    offset = batch.next_offset;
    has_more = batch.has_more;
  }

  idx.source_entry_count = idx.docs.size();
  idx.estimated_ram_bytes = estimate_index_bytes(idx);

  if (!validate_index_offsets_locked(idx, actual_entries_size)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::CorruptData,
                                    "Newly built index failed offset validation");
  }

  // Persist atomically (best-effort if store is read-only / non-filesystem).
  std::uint64_t dat_bytes = 0;
  auto pr = persist_index_locked(game_id, idx, &dat_bytes);
  if (pr.ok && dat_bytes_out) {
    *dat_bytes_out = dat_bytes;
  }
  out = std::move(idx);
  return KnowledgeResult::success();
}

KnowledgeResult Bm25KnowledgeRetriever::init_game(const std::string& game_id) {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_game_id_ != game_id) {
      release_index_locked();
      shrink_search_buffers_locked();
      active_game_id_ = game_id;
      has_active_game_ = true;
      low_memory_mode_ = false;
      cache_suspended_ = false;
      index_disk_bytes_ = 0;
      index_stale_ = false;
      last_error_.clear();
    }
  }
  return build_or_load_index(game_id, false);
}

KnowledgeResult Bm25KnowledgeRetriever::build_or_load_index(const std::string& game_id,
                                                            bool force_rebuild) {
  std::string id_err;
  if (!is_valid_game_id(game_id, &id_err)) {
    return KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const auto t0 = std::chrono::steady_clock::now();

  if (active_game_id_ != game_id) {
    release_index_locked();
    shrink_search_buffers_locked();
    active_game_id_ = game_id;
    has_active_game_ = true;
    index_stale_ = false;
  }

  GameKnowledgeManifest manifest;
  auto mr = store_.get_manifest(game_id, manifest);
  if (!mr.ok) {
    last_error_ = mr.error;
    return mr;
  }

  std::uint64_t actual_entries_size = 0;
  const std::string root = store_.knowledge_root();
  if (!root.empty()) {
    const std::string epath = join_path(join_path(join_path(root, "games"), game_id), "entries.jsonl");
    auto sr = stat_regular_file_size(epath, actual_entries_size);
    if (!sr.ok) {
      last_error_ = sr.error;
      return sr;
    }
  }

  if (cache_suspended_ || index_budget_bytes_ == 0) {
    release_index_locked();
    low_memory_mode_ = true;
    last_build_ms_ = elapsed_ms(t0);
    return KnowledgeResult::success();
  }

  InvertedIndex loaded;
  std::uint64_t dat_bytes = 0;
  bool from_disk = false;
  if (!force_rebuild && !index_stale_ && !root.empty()) {
    auto lr = try_load_persisted_index_locked(game_id, manifest, actual_entries_size, loaded, &dat_bytes);
    if (lr.ok) {
      from_disk = true;
    }
  }

  if (!from_disk) {
    auto rr = rebuild_index_from_store_locked(game_id, manifest, actual_entries_size, loaded, &dat_bytes);
    if (!rr.ok) {
      last_error_ = rr.error;
      return rr;
    }
    ++rebuild_count_;
    index_rebuilt_ = true;
    index_loaded_from_disk_ = false;
  } else {
    index_loaded_from_disk_ = true;
    index_rebuilt_ = false;
  }

  index_stale_ = false;
  last_build_ms_ = elapsed_ms(t0);
  index_disk_bytes_ = dat_bytes;

  // Enforce index RAM budget cleanly: fall back to bounded low-memory streaming
  // scan mode rather than exceeding the configured budget.
  if (loaded.estimated_ram_bytes > index_budget_bytes_) {
    release_index_locked();
    low_memory_mode_ = true;
    last_error_ = "Index RAM footprint exceeds knowledge_cache_bytes; using low-memory scan mode";
    return KnowledgeResult::success();
  }

  index_ = std::move(loaded);
  index_loaded_ = true;
  low_memory_mode_ = false;
  last_error_.clear();
  return KnowledgeResult::success();
}

KnowledgeSearchResult Bm25KnowledgeRetriever::search(const std::string& query,
                                                     const KnowledgeSearchOptions& opts) {
  KnowledgeSearchResult out;
  const auto t0 = std::chrono::steady_clock::now();

  std::string id_err;
  if (!is_valid_game_id(opts.game_id, &id_err)) {
    out.result = KnowledgeResult::failure(KnowledgeStoreStatus::InvalidGameId, id_err);
    return out;
  }

  const auto query_tokens = tokenize_knowledge_text(query, kMaxQueryTokens, true);
  if (query_tokens.empty()) {
    out.result = KnowledgeResult::success();
    out.query_time_ms = elapsed_ms(t0);
    return out;
  }
  const std::string norm_query = normalize_knowledge_phrase(query);

  std::lock_guard<std::mutex> lock(mutex_);
  if (!has_active_game_ || active_game_id_ != opts.game_id) {
    // Hard game_id isolation: never search another game's resident index.
    out.result = KnowledgeResult::failure(
        KnowledgeStoreStatus::NotInitialized,
        "Retriever is not initialized for game_id: " + opts.game_id);
    return out;
  }

  if (index_loaded_ && !cache_suspended_ && !low_memory_mode_) {
    out = search_with_index_locked(query, norm_query, query_tokens, opts);
  } else {
    out = search_streaming_low_mem_locked(query, norm_query, query_tokens, opts);
  }

  out.query_time_ms = elapsed_ms(t0);
  last_query_ms_ = out.query_time_ms;
  ++searches_completed_;
  return out;
}

KnowledgeSearchResult Bm25KnowledgeRetriever::search_with_index_locked(
    const std::string& /*query*/,
    const std::string& norm_query,
    const std::vector<std::string>& query_tokens,
    const KnowledgeSearchOptions& opts) {
  KnowledgeSearchResult res;
  const std::size_t doc_count = index_.docs.size();
  if (doc_count == 0) {
    res.result = KnowledgeResult::success();
    return res;
  }

  // Ensure reused scratch buffers fit within search_buffer_budget_bytes_.
  const std::uint64_t required_buf =
      doc_count * (sizeof(double) * 2 + sizeof(std::uint16_t) * 2 + sizeof(std::uint32_t));
  if (required_buf > search_buffer_budget_bytes_) {
    return search_streaming_low_mem_locked("", norm_query, query_tokens, opts);
  }
  if (score_buf_.size() < doc_count) {
    score_buf_.assign(doc_count, 0.0);
    bm25_buf_.assign(doc_count, 0.0);
    title_hits_buf_.assign(doc_count, 0);
    tag_hits_buf_.assign(doc_count, 0);
    seen_stamp_buf_.assign(doc_count, 0);
    current_stamp_ = 1;
  }
  touched_docs_buf_.clear();
  ++current_stamp_;
  if (current_stamp_ == 0) {
    std::fill(seen_stamp_buf_.begin(), seen_stamp_buf_.end(), 0);
    current_stamp_ = 1;
  }

  // Deduplicate query tokens preserving order.
  std::vector<std::string> unique_q;
  unique_q.reserve(query_tokens.size());
  for (const auto& qt : query_tokens) {
    if (std::find(unique_q.begin(), unique_q.end(), qt) == unique_q.end()) {
      unique_q.push_back(qt);
    }
  }

  const double N = static_cast<double>(doc_count);
  const double avgdl = index_.total_doc_len > 0
                           ? static_cast<double>(index_.total_doc_len) / N
                           : 1.0;

  // Prepare normalized required tag list once.
  std::vector<std::string> req_tags;
  req_tags.reserve(opts.required_tags.size());
  for (const auto& t : opts.required_tags) {
    req_tags.push_back(ascii_lower_copy(t));
  }

  // Accumulate BM25 scores over postings lists for query terms.
  for (const auto& qt : unique_q) {
    const auto it = index_.term_to_id.find(qt);
    if (it == index_.term_to_id.end()) continue;
    const auto& plist = index_.postings[it->second];
    const double df = static_cast<double>(plist.size());
    const double idf = std::log(1.0 + ((N - df + 0.5) / (df + 0.5)));

    for (const auto& p : plist) {
      const std::uint32_t d = p.doc_idx;
      if (seen_stamp_buf_[d] != current_stamp_) {
        seen_stamp_buf_[d] = current_stamp_;
        score_buf_[d] = 0.0;
        bm25_buf_[d] = 0.0;
        title_hits_buf_[d] = 0;
        tag_hits_buf_[d] = 0;
        touched_docs_buf_.push_back(d);
      }
      const double dl = static_cast<double>(index_.docs[d].doc_len);
      const double tf = static_cast<double>(p.tf);
      const double denom = tf + config_.k1 * (1.0 - config_.b + config_.b * (dl / avgdl));
      const double contrib = denom > 0.0 ? idf * ((tf * (config_.k1 + 1.0)) / denom) : 0.0;
      bm25_buf_[d] += contrib;
      score_buf_[d] += contrib;
      if (p.flags & kPostingTitle) title_hits_buf_[d] += 1;
      if (p.flags & kPostingTag) tag_hits_buf_[d] += 1;
    }
  }

  res.candidates_scored = touched_docs_buf_.size();
  std::vector<RankedCandidate> ranked;
  ranked.reserve(touched_docs_buf_.size());

  const std::size_t q_count = unique_q.size();
  for (const std::uint32_t d : touched_docs_buf_) {
    const IndexedDoc& doc = index_.docs[d];

    // Strict spoiler filtering BEFORE ranking/returning.
    if (static_cast<int>(doc.spoiler_level) > static_cast<int>(opts.max_spoiler_level)) {
      ++res.filtered_by_spoiler;
      continue;
    }

    // Optional category filter.
    if (!opts.categories.empty()) {
      if (std::find(opts.categories.begin(), opts.categories.end(), doc.category) ==
          opts.categories.end()) {
        continue;
      }
    }

    // Optional required tag filter (all specified tags must match).
    if (!req_tags.empty()) {
      bool all_present = true;
      for (const auto& rt : req_tags) {
        if (std::find(doc.tags_lower.begin(), doc.tags_lower.end(), rt) == doc.tags_lower.end()) {
          all_present = false;
          break;
        }
      }
      if (!all_present) continue;
    }

    RankedCandidate c;
    c.doc_idx = d;
    c.bm25_base = bm25_buf_[d];
    c.title_term_hits = title_hits_buf_[d];
    c.tag_term_hits = tag_hits_buf_[d];
    double total = c.bm25_base;

    if (!norm_query.empty() && doc.normalized_title == norm_query) {
      c.exact_title = true;
      total += config_.title_exact_boost;
    } else if (unique_q.size() >= 2 && contains_bounded_phrase(doc.normalized_title, norm_query)) {
      c.exact_entity = true;
      total += config_.entity_exact_boost;
    }

    if (c.title_term_hits > 0 && q_count > 0) {
      total += config_.title_term_boost * (static_cast<double>(c.title_term_hits) /
                                           static_cast<double>(q_count));
    }
    if (c.tag_term_hits > 0 && q_count > 0) {
      total += config_.tag_match_boost * (static_cast<double>(c.tag_term_hits) /
                                          static_cast<double>(q_count));
    }
    // Exact entity boost if a tag matches the normalized query string verbatim.
    if (!c.exact_entity && !norm_query.empty()) {
      for (const auto& tl : doc.tags_lower) {
        if (normalize_knowledge_phrase(tl) == norm_query) {
          c.exact_entity = true;
          total += config_.entity_exact_boost;
          break;
        }
      }
    }
    // Category boost if query explicitly mentions the doc's category name.
    const std::string cat_name = to_string(doc.category);
    if (std::find(unique_q.begin(), unique_q.end(), cat_name) != unique_q.end()) {
      c.category_boosted = true;
      total += config_.category_match_boost;
    }

    if (total < opts.min_score) continue;
    c.score = total;
    ranked.push_back(std::move(c));
  }

  std::sort(ranked.begin(), ranked.end(),
            [&](const RankedCandidate& a, const RankedCandidate& b) {
              if (std::fabs(a.score - b.score) > 1e-12) return a.score > b.score;
              const auto& da = index_.docs[a.doc_idx];
              const auto& db = index_.docs[b.doc_idx];
              if (da.byte_offset != db.byte_offset) return da.byte_offset < db.byte_offset;
              return da.id < db.id;
            });

  const std::size_t max_results = std::max<std::size_t>(
      1, std::min<std::size_t>(opts.max_results, kMaxSearchResultsCap));
  const std::size_t max_ctx = std::min<std::size_t>(
      opts.max_context_bytes > 0 ? opts.max_context_bytes : kDefaultSearchContextBytes,
      kMaxSearchContextBytesCap);

  // Fetch winning entries on-demand via IKnowledgeStore::read_entry_at_offset()
  // and enforce strict context-byte budget.
  for (const auto& cand : ranked) {
    if (res.hits.size() >= max_results) break;
    const IndexedDoc& doc = index_.docs[cand.doc_idx];
    KnowledgeEntry entry;
    auto er = store_.read_entry_at_offset(opts.game_id, doc.byte_offset, doc.byte_length, entry, true);
    if (!er.ok) {
      res.result = er;
      return res;
    }
    if (res.total_context_bytes + entry.content.size() > max_ctx) {
      continue;  // Never exceed configured context budget.
    }

    KnowledgeSearchHit hit;
    hit.score = cand.score;
    for (const auto& qt : unique_q) {
      const auto it = index_.term_to_id.find(qt);
      if (it == index_.term_to_id.end()) continue;
      for (const auto& p : index_.postings[it->second]) {
        if (p.doc_idx == cand.doc_idx) {
          hit.matched_terms.push_back(qt);
          break;
        }
      }
    }

    std::ostringstream reason;
    reason << std::fixed << std::setprecision(2) << "bm25=" << cand.bm25_base;
    if (cand.exact_title) reason << "; title_exact(+" << config_.title_exact_boost << ")";
    if (cand.exact_entity) reason << "; entity_exact(+" << config_.entity_exact_boost << ")";
    if (cand.title_term_hits > 0) reason << "; title_terms(" << cand.title_term_hits << "/" << q_count << ")";
    if (cand.tag_term_hits > 0) reason << "; tag_terms(" << cand.tag_term_hits << "/" << q_count << ")";
    if (cand.category_boosted) reason << "; category(+" << config_.category_match_boost << ")";
    hit.match_reason = reason.str();

    res.total_context_bytes += entry.content.size();
    hit.entry = std::move(entry);
    res.hits.push_back(std::move(hit));
  }

  res.result = KnowledgeResult::success();
  return res;
}

KnowledgeSearchResult Bm25KnowledgeRetriever::search_streaming_low_mem_locked(
    const std::string& /*query*/,
    const std::string& norm_query,
    const std::vector<std::string>& query_tokens,
    const KnowledgeSearchOptions& opts) {
  KnowledgeSearchResult res;
  res.used_low_memory_scan = true;

  std::vector<std::string> unique_q;
  for (const auto& qt : query_tokens) {
    if (std::find(unique_q.begin(), unique_q.end(), qt) == unique_q.end()) {
      unique_q.push_back(qt);
    }
  }
  std::vector<std::string> req_tags;
  for (const auto& t : opts.required_tags) req_tags.push_back(ascii_lower_copy(t));

  struct LowMemHit {
    KnowledgeEntry entry;
    double score = 0.0;
    std::vector<std::string> matched;
    std::string reason;
  };
  std::vector<LowMemHit> top;
  const std::size_t max_results = std::max<std::size_t>(
      1, std::min<std::size_t>(opts.max_results, kMaxSearchResultsCap));
  const std::size_t max_ctx = std::min<std::size_t>(
      opts.max_context_bytes > 0 ? opts.max_context_bytes : kDefaultSearchContextBytes,
      kMaxSearchContextBytesCap);

  std::uint64_t offset = 0;
  bool has_more = true;
  while (has_more) {
    KnowledgeReadOptions ropts;
    ropts.max_entries = kDefaultReadBatchEntries;
    ropts.start_offset = offset;
    ropts.verify_hashes = true;
    const auto batch = store_.read_entries(opts.game_id, ropts);
    if (!batch.result.ok) {
      res.result = batch.result;
      return res;
    }

    for (const auto& entry : batch.entries) {
      if (static_cast<int>(entry.spoiler_level) > static_cast<int>(opts.max_spoiler_level)) {
        ++res.filtered_by_spoiler;
        continue;
      }
      if (!opts.categories.empty() &&
          std::find(opts.categories.begin(), opts.categories.end(), entry.category) ==
              opts.categories.end()) {
        continue;
      }
      if (!req_tags.empty()) {
        bool ok = true;
        for (const auto& rt : req_tags) {
          bool found = false;
          for (const auto& et : entry.tags) {
            if (ascii_lower_copy(et) == rt) { found = true; break; }
          }
          if (!found) { ok = false; break; }
        }
        if (!ok) continue;
      }

      const auto title_toks = tokenize_knowledge_text(entry.title, kMaxDocTokens, true);
      const auto body_toks = tokenize_knowledge_text(entry.content, kMaxDocTokens, true);
      double score = 0.0;
      std::vector<std::string> matched;
      for (const auto& qt : unique_q) {
        std::size_t tf = 0;
        for (const auto& t : title_toks) if (t == qt) ++tf;
        for (const auto& t : body_toks) if (t == qt) ++tf;
        if (tf > 0) {
          score += static_cast<double>(tf) / (static_cast<double>(tf) + config_.k1);
          matched.push_back(qt);
        }
      }
      if (matched.empty()) continue;
      ++res.candidates_scored;
      if (normalize_knowledge_phrase(entry.title) == norm_query) {
        score += config_.title_exact_boost;
      }
      if (score < opts.min_score) continue;

      LowMemHit h;
      h.entry = entry;
      h.score = score;
      h.matched = std::move(matched);
      std::ostringstream oss;
      oss << std::fixed << std::setprecision(2) << "low_mem_tf=" << score;
      h.reason = oss.str();
      top.push_back(std::move(h));
      std::sort(top.begin(), top.end(), [](const LowMemHit& a, const LowMemHit& b) {
        if (std::fabs(a.score - b.score) > 1e-12) return a.score > b.score;
        return a.entry.byte_offset < b.entry.byte_offset;
      });
      if (top.size() > max_results * 2) top.pop_back();
    }

    offset = batch.next_offset;
    has_more = batch.has_more;
  }

  for (auto& h : top) {
    if (res.hits.size() >= max_results) break;
    if (res.total_context_bytes + h.entry.content.size() > max_ctx) continue;
    res.total_context_bytes += h.entry.content.size();
    KnowledgeSearchHit hit;
    hit.entry = std::move(h.entry);
    hit.score = h.score;
    hit.matched_terms = std::move(h.matched);
    hit.match_reason = std::move(h.reason);
    res.hits.push_back(std::move(hit));
  }
  res.result = KnowledgeResult::success();
  return res;
}

std::uint64_t Bm25KnowledgeRetriever::release_cache(PressureLevel level,
                                                    const std::string& /*reason*/) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::uint64_t before = index_.estimated_ram_bytes + compute_search_buffer_bytes_locked();
  if (level == PressureLevel::Critical) {
    release_index_locked();
    shrink_search_buffers_locked();
    cache_suspended_ = true;
    low_memory_mode_ = true;
    return before;
  }
  if (level == PressureLevel::Elevated) {
    shrink_search_buffers_locked();
    if (index_loaded_ && index_.estimated_ram_bytes > (index_budget_bytes_ / 2)) {
      release_index_locked();
      low_memory_mode_ = true;
    }
    const std::uint64_t after = index_.estimated_ram_bytes + compute_search_buffer_bytes_locked();
    return before > after ? (before - after) : 0;
  }
  if (level == PressureLevel::Normal) {
    cache_suspended_ = false;
  }
  return 0;
}

void Bm25KnowledgeRetriever::mark_index_stale(const std::string& game_id) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (has_active_game_ && active_game_id_ == game_id) {
    release_index_locked();
    index_loaded_from_disk_ = false;
    index_rebuilt_ = false;
    index_stale_ = true;
  }
}

void Bm25KnowledgeRetriever::clear_active_game() {
  std::lock_guard<std::mutex> lock(mutex_);
  release_index_locked();
  shrink_search_buffers_locked();
  has_active_game_ = false;
  active_game_id_.clear();
  index_loaded_from_disk_ = false;
  index_rebuilt_ = false;
  index_stale_ = false;
  index_disk_bytes_ = 0;
  low_memory_mode_ = false;
  cache_suspended_ = false;
  last_error_.clear();
}

KnowledgeRetrieverStatus Bm25KnowledgeRetriever::status() const {
  std::lock_guard<std::mutex> lock(mutex_);
  KnowledgeRetrieverStatus s;
  s.initialized = has_active_game_;
  s.active_game_id = active_game_id_;
  s.index_loaded = index_loaded_;
  s.index_loaded_from_disk = index_loaded_from_disk_;
  s.index_rebuilt = index_rebuilt_;
  s.index_stale = index_stale_;
  s.low_memory_mode = low_memory_mode_;
  s.cache_suspended = cache_suspended_;
  s.doc_count = static_cast<std::uint32_t>(index_.docs.size());
  s.term_count = static_cast<std::uint32_t>(index_.terms.size());
  s.avg_doc_length = index_.docs.empty() ? 0.0
                                         : static_cast<double>(index_.total_doc_len) /
                                               static_cast<double>(index_.docs.size());
  s.index_ram_bytes = index_.estimated_ram_bytes;
  s.search_buffer_ram_bytes = compute_search_buffer_bytes_locked();
  s.index_budget_bytes = index_budget_bytes_;
  s.search_buffer_budget_bytes = search_buffer_budget_bytes_;
  s.index_disk_bytes = index_disk_bytes_;
  s.searches_completed = searches_completed_;
  s.rebuild_count = rebuild_count_;
  s.last_build_ms = last_build_ms_;
  s.last_query_ms = last_query_ms_;
  s.last_error = last_error_;
  return s;
}

void register_knowledge_retriever_cleanup(ResourceManager& rm, IKnowledgeRetriever& retriever) {
  rm.register_cleanup_callback(
      "knowledge_retriever_index",
      [&retriever](PressureLevel level, const std::string& reason) -> std::uint64_t {
        return retriever.release_cache(level, reason);
      });
}

}  // namespace orbit
