// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/visual_input.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

#if defined(ORBIT_HAVE_STB_IMAGE)
// libmtmd.a (tools/mtmd/mtmd-helper.cpp) owns global stbi_* symbols in the PS5 link.
// Keep this translation unit's stb_image definitions strictly internal (static).
#ifndef STB_IMAGE_STATIC
#define STB_IMAGE_STATIC
#endif
#undef STBIDEF
#define STBIDEF static
#ifndef STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#endif
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "stb_image.h"
#endif

namespace orbit {

namespace {

std::int64_t wall_now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string to_lower_str(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

std::uint16_t read_be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                    static_cast<std::uint16_t>(p[1]));
}

std::uint32_t read_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) |
         static_cast<std::uint32_t>(p[3]);
}

std::string join_dir(const std::string& dir, const std::string& leaf) {
  if (dir.empty()) return leaf;
  if (dir.back() == '/') return dir + leaf;
  return dir + "/" + leaf;
}

bool checked_mul_u64(std::uint64_t a, std::uint64_t b, std::uint64_t& out) {
  if (a != 0 && b > std::numeric_limits<std::uint64_t>::max() / a) return false;
  out = a * b;
  return true;
}

bool check_dimensions_and_budget(std::uint32_t w,
                                 std::uint32_t h,
                                 std::uint64_t bytes_per_pixel_est,
                                 const VisualValidationConfig& cfg,
                                 std::uint64_t& decoded_est_out,
                                 std::string& err) {
  if (w < cfg.min_width || h < cfg.min_height) {
    err = "Image dimensions below minimum allowed";
    return false;
  }
  if (w > cfg.max_width || h > cfg.max_height) {
    err = "Image dimensions exceed maximum allowed (" + std::to_string(w) + "x" +
          std::to_string(h) + ")";
    return false;
  }
  std::uint64_t pixels = 0;
  if (!checked_mul_u64(static_cast<std::uint64_t>(w), static_cast<std::uint64_t>(h), pixels) ||
      pixels > cfg.max_pixels) {
    err = "Image pixel count exceeds maximum allowed";
    return false;
  }
  if (!checked_mul_u64(pixels, bytes_per_pixel_est, decoded_est_out) ||
      decoded_est_out > cfg.max_decoded_bytes) {
    err = "Decoded image memory estimate exceeds bomb-protection limit";
    return false;
  }
  return true;
}

// IEEE 802.3 CRC-32 used for every PNG chunk.
std::uint32_t png_crc32(const std::uint8_t* data, std::size_t len) {
  static const auto table = []() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
      std::uint32_t c = i;
      for (int k = 0; k < 8; ++k) {
        c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
      }
      t[i] = c;
    }
    return t;
  }();

  std::uint32_t crc = 0xFFFFFFFFu;
  for (std::size_t i = 0; i < len; ++i) {
    crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

// Exact uncompressed scanline size for a PNG sub-image (supports Adam7 interlacing).
bool png_expected_uncompressed_bytes(std::uint32_t w,
                                     std::uint32_t h,
                                     std::uint8_t bit_depth,
                                     std::uint8_t color_type,
                                     std::uint8_t interlace,
                                     std::uint64_t& total_out) {
  std::uint64_t channels = 0;
  switch (color_type) {
    case 0: channels = 1; break;  // Grayscale
    case 2: channels = 3; break;  // RGB
    case 3: channels = 1; break;  // Indexed palette
    case 4: channels = 2; break;  // Grayscale + Alpha
    case 6: channels = 4; break;  // RGBA
    default: return false;
  }
  std::uint64_t bpp = 0;
  if (!checked_mul_u64(channels, bit_depth, bpp) || bpp == 0) return false;

  auto pass_bytes = [&](std::uint32_t pw, std::uint32_t ph, std::uint64_t& out) -> bool {
    if (pw == 0 || ph == 0) {
      out = 0;
      return true;
    }
    std::uint64_t row_bits = 0;
    if (!checked_mul_u64(pw, bpp, row_bits)) return false;
    if (row_bits > std::numeric_limits<std::uint64_t>::max() - 7u) return false;
    const std::uint64_t row_bytes = (row_bits + 7u) / 8u;
    if (row_bytes == std::numeric_limits<std::uint64_t>::max()) return false;
    return checked_mul_u64(ph, row_bytes + 1u, out);  // +1 filter byte per scanline
  };

  total_out = 0;
  if (interlace == 0) {
    return pass_bytes(w, h, total_out);
  }
  if (interlace != 1) return false;
  static constexpr std::uint32_t kStartX[7] = {0, 4, 0, 2, 0, 1, 0};
  static constexpr std::uint32_t kStartY[7] = {0, 0, 4, 0, 2, 0, 1};
  static constexpr std::uint32_t kStepX[7]  = {8, 8, 4, 4, 2, 2, 1};
  static constexpr std::uint32_t kStepY[7]  = {8, 8, 8, 4, 4, 2, 2};
  for (int p = 0; p < 7; ++p) {
    const std::uint32_t pw = (w > kStartX[p]) ? (1u + (w - 1u - kStartX[p]) / kStepX[p]) : 0u;
    const std::uint32_t ph = (h > kStartY[p]) ? (1u + (h - 1u - kStartY[p]) / kStepY[p]) : 0u;
    std::uint64_t pb = 0;
    if (!pass_bytes(pw, ph, pb)) return false;
    if (total_out > std::numeric_limits<std::uint64_t>::max() - pb) return false;
    total_out += pb;
  }
  return true;
}

bool valid_png_depth_color(std::uint8_t bit_depth, std::uint8_t color_type) {
  switch (color_type) {
    case 0: return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8 || bit_depth == 16;
    case 2: return bit_depth == 8 || bit_depth == 16;
    case 3: return bit_depth == 1 || bit_depth == 2 || bit_depth == 4 || bit_depth == 8;
    case 4: return bit_depth == 8 || bit_depth == 16;
    case 6: return bit_depth == 8 || bit_depth == 16;
    default: return false;
  }
}

// Streaming RFC 1950 (zlib) + RFC 1951 (DEFLATE) full stream verifier.
// Decompresses into a fixed 32 KiB sliding window (zero full-pixel retention),
// verifies Huffman tables, back-references, exact uncompressed byte count
// (bomb protection), and trailing Adler-32 checksum.
class ZlibStreamVerifier {
 public:
  struct Slice {
    const std::uint8_t* ptr = nullptr;
    std::size_t len = 0;
  };

  bool verify(const std::vector<Slice>& slices,
              std::uint64_t expected_out_bytes,
              std::uint64_t max_out_bytes,
              std::string& err) {
    slices_ = &slices;
    slice_idx_ = 0;
    byte_pos_ = 0;
    bit_buf_ = 0;
    bit_count_ = 0;
    out_bytes_ = 0;
    max_out_bytes_ = max_out_bytes;
    win_pos_ = 0;
    s1_ = 1;
    s2_ = 0;

    if (expected_out_bytes == 0 || expected_out_bytes > max_out_bytes) {
      err = "PNG decoded stream exceeds bomb-protection limit";
      return false;
    }

    // Zlib header (CMF + FLG).
    std::uint8_t cmf = 0, flg = 0;
    if (!read_byte(cmf) || !read_byte(flg)) {
      err = "Truncated PNG zlib header";
      return false;
    }
    if ((cmf & 0x0Fu) != 8u || ((cmf >> 4) & 0x0Fu) > 7u) {
      err = "Unsupported PNG zlib compression header";
      return false;
    }
    if (((static_cast<unsigned>(cmf) << 8) + flg) % 31u != 0u) {
      err = "Invalid PNG zlib header checksum";
      return false;
    }
    if ((flg & 0x20u) != 0u) {
      err = "Unsupported PNG zlib preset dictionary";
      return false;
    }

    bool bfinal = false;
    do {
      std::uint32_t bf = 0, btype = 0;
      if (!read_bits(1, bf) || !read_bits(2, btype)) {
        err = "Truncated PNG DEFLATE block header";
        return false;
      }
      bfinal = (bf != 0);
      if (btype == 0) {
        if (!decode_stored(err)) return false;
      } else if (btype == 1) {
        if (!decode_fixed(err)) return false;
      } else if (btype == 2) {
        if (!decode_dynamic(err)) return false;
      } else {
        err = "Invalid PNG DEFLATE block type";
        return false;
      }
    } while (!bfinal);

    align_byte();
    std::uint8_t adler_bytes[4]{};
    for (int i = 0; i < 4; ++i) {
      if (!read_byte(adler_bytes[i])) {
        err = "Truncated PNG zlib Adler-32 checksum";
        return false;
      }
    }
    const std::uint32_t expected_adler = read_be32(adler_bytes);
    const std::uint32_t actual_adler = (s2_ << 16) | s1_;
    if (actual_adler != expected_adler) {
      err = "PNG zlib Adler-32 checksum mismatch";
      return false;
    }
    if (out_bytes_ != expected_out_bytes) {
      err = "PNG decompressed scanline size does not match IHDR dimensions";
      return false;
    }
    return true;
  }

 private:
  static constexpr std::size_t kWindowSize = 32768;
  static constexpr std::uint32_t kMaxBits = 15;

  struct Huffman {
    std::array<std::uint16_t, kMaxBits + 1> count{};
    std::vector<std::uint16_t> symbols;

    bool build(const std::uint8_t* lengths, std::size_t num_syms) {
      count.fill(0);
      for (std::size_t i = 0; i < num_syms; ++i) {
        if (lengths[i] > kMaxBits) return false;
        ++count[lengths[i]];
      }
      if (count[0] == num_syms) {
        symbols.clear();
        return true;
      }
      int left = 1;
      for (std::uint32_t len = 1; len <= kMaxBits; ++len) {
        left <<= 1;
        left -= count[len];
        if (left < 0) return false;  // Over-subscribed Huffman tree
      }
      std::array<std::uint16_t, kMaxBits + 1> offsets{};
      for (std::uint32_t len = 1; len < kMaxBits; ++len) {
        offsets[len + 1] = static_cast<std::uint16_t>(offsets[len] + count[len]);
      }
      symbols.assign(num_syms, 0);
      for (std::size_t sym = 0; sym < num_syms; ++sym) {
        if (lengths[sym] != 0) {
          symbols[offsets[lengths[sym]]++] = static_cast<std::uint16_t>(sym);
        }
      }
      return true;
    }
  };

  bool read_byte(std::uint8_t& out) {
    while (slice_idx_ < slices_->size()) {
      const auto& s = (*slices_)[slice_idx_];
      if (byte_pos_ < s.len) {
        out = s.ptr[byte_pos_++];
        return true;
      }
      ++slice_idx_;
      byte_pos_ = 0;
    }
    return false;
  }

  bool read_bits(std::uint32_t n, std::uint32_t& out) {
    while (bit_count_ < n) {
      std::uint8_t b = 0;
      if (!read_byte(b)) return false;
      bit_buf_ |= static_cast<std::uint32_t>(b) << bit_count_;
      bit_count_ += 8;
    }
    out = bit_buf_ & ((1u << n) - 1u);
    bit_buf_ >>= n;
    bit_count_ -= n;
    return true;
  }

  void align_byte() {
    const std::uint32_t drop = bit_count_ & 7u;
    bit_buf_ >>= drop;
    bit_count_ -= drop;
  }

  bool decode_symbol(const Huffman& h, std::uint32_t& sym_out) {
    std::int32_t code = 0;
    std::int32_t first = 0;
    std::int32_t index = 0;
    for (std::uint32_t len = 1; len <= kMaxBits; ++len) {
      std::uint32_t bit = 0;
      if (!read_bits(1, bit)) return false;
      code |= static_cast<std::int32_t>(bit);
      const std::int32_t cnt = h.count[len];
      if (code - cnt < first) {
        const std::size_t idx = static_cast<std::size_t>(index + (code - first));
        if (idx >= h.symbols.size()) return false;
        sym_out = h.symbols[idx];
        return true;
      }
      index += cnt;
      first = (first + cnt) << 1;
      code <<= 1;
    }
    return false;
  }

  bool emit_byte(std::uint8_t b, std::string& err) {
    if (out_bytes_ >= max_out_bytes_) {
      err = "PNG decompression bomb limit exceeded";
      return false;
    }
    window_[win_pos_] = b;
    win_pos_ = (win_pos_ + 1u) % kWindowSize;
    ++out_bytes_;
    s1_ = (s1_ + b) % 65521u;
    s2_ = (s2_ + s1_) % 65521u;
    return true;
  }

  bool decode_stored(std::string& err) {
    align_byte();
    std::uint8_t hdr[4]{};
    for (int i = 0; i < 4; ++i) {
      if (!read_byte(hdr[i])) {
        err = "Truncated PNG stored DEFLATE block";
        return false;
      }
    }
    const std::uint16_t len = static_cast<std::uint16_t>(hdr[0] | (hdr[1] << 8));
    const std::uint16_t nlen = static_cast<std::uint16_t>(hdr[2] | (hdr[3] << 8));
    if (static_cast<std::uint16_t>(len ^ nlen) != 0xFFFFu) {
      err = "Corrupt PNG stored DEFLATE block length check";
      return false;
    }
    for (std::uint16_t i = 0; i < len; ++i) {
      std::uint8_t b = 0;
      if (!read_byte(b)) {
        err = "Truncated PNG stored DEFLATE data";
        return false;
      }
      if (!emit_byte(b, err)) return false;
    }
    return true;
  }

  bool decode_huffman_block(const Huffman& litlen, const Huffman& dist, std::string& err) {
    static constexpr std::uint16_t kLenBase[29] = {
        3,  4,  5,  6,  7,  8,  9,  10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::uint16_t kDistBase[30] = {
        1,   2,   3,   4,   5,    7,    9,    13,   17,   25,
        33,  49,  65,  97,  129,  193,  257,  385,  513,  769,
        1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    while (true) {
      std::uint32_t sym = 0;
      if (!decode_symbol(litlen, sym)) {
        err = "Corrupt PNG DEFLATE literal/length code";
        return false;
      }
      if (sym < 256u) {
        if (!emit_byte(static_cast<std::uint8_t>(sym), err)) return false;
      } else if (sym == 256u) {
        return true;
      } else {
        sym -= 257u;
        if (sym >= 29u) {
          err = "Invalid PNG DEFLATE length symbol";
          return false;
        }
        std::uint32_t extra = 0;
        if (kLenExtra[sym] > 0 && !read_bits(kLenExtra[sym], extra)) {
          err = "Truncated PNG DEFLATE length extra bits";
          return false;
        }
        const std::uint32_t length = kLenBase[sym] + extra;

        std::uint32_t dsym = 0;
        if (!decode_symbol(dist, dsym) || dsym >= 30u) {
          err = "Invalid PNG DEFLATE distance code";
          return false;
        }
        std::uint32_t dextra = 0;
        if (kDistExtra[dsym] > 0 && !read_bits(kDistExtra[dsym], dextra)) {
          err = "Truncated PNG DEFLATE distance extra bits";
          return false;
        }
        const std::uint32_t distance = kDistBase[dsym] + dextra;
        if (distance == 0 || distance > out_bytes_ || distance > kWindowSize) {
          err = "Invalid PNG DEFLATE back-reference distance";
          return false;
        }
        for (std::uint32_t i = 0; i < length; ++i) {
          const std::size_t src = (win_pos_ + kWindowSize - distance) % kWindowSize;
          if (!emit_byte(window_[src], err)) return false;
        }
      }
    }
  }

  bool decode_fixed(std::string& err) {
    std::uint8_t ll[288]{};
    std::uint8_t dl[32]{};
    for (int i = 0; i <= 143; ++i) ll[i] = 8;
    for (int i = 144; i <= 255; ++i) ll[i] = 9;
    for (int i = 256; i <= 279; ++i) ll[i] = 7;
    for (int i = 280; i <= 287; ++i) ll[i] = 8;
    for (int i = 0; i < 32; ++i) dl[i] = 5;
    Huffman litlen, dist;
    if (!litlen.build(ll, 288) || !dist.build(dl, 32)) {
      err = "Internal error building fixed DEFLATE tables";
      return false;
    }
    return decode_huffman_block(litlen, dist, err);
  }

  bool decode_dynamic(std::string& err) {
    static constexpr std::uint8_t kOrder[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::uint32_t nlen = 0, ndist = 0, ncode = 0;
    if (!read_bits(5, nlen) || !read_bits(5, ndist) || !read_bits(4, ncode)) {
      err = "Truncated PNG dynamic DEFLATE header";
      return false;
    }
    nlen += 257u;
    ndist += 1u;
    ncode += 4u;
    if (nlen > 286u || ndist > 30u) {
      err = "Invalid PNG dynamic DEFLATE table sizes";
      return false;
    }
    std::uint8_t code_lens[19]{};
    for (std::uint32_t i = 0; i < ncode; ++i) {
      std::uint32_t v = 0;
      if (!read_bits(3, v)) {
        err = "Truncated PNG dynamic code length table";
        return false;
      }
      code_lens[kOrder[i]] = static_cast<std::uint8_t>(v);
    }
    Huffman code_huff;
    if (!code_huff.build(code_lens, 19)) {
      err = "Invalid PNG dynamic code-length Huffman tree";
      return false;
    }

    std::uint8_t lengths[286 + 30]{};
    std::uint32_t idx = 0;
    const std::uint32_t total = nlen + ndist;
    while (idx < total) {
      std::uint32_t sym = 0;
      if (!decode_symbol(code_huff, sym)) {
        err = "Corrupt PNG dynamic Huffman length code";
        return false;
      }
      if (sym < 16u) {
        lengths[idx++] = static_cast<std::uint8_t>(sym);
      } else {
        std::uint8_t val = 0;
        std::uint32_t rep = 0;
        std::uint32_t extra = 0;
        if (sym == 16u) {
          if (idx == 0 || !read_bits(2, extra)) {
            err = "Invalid PNG dynamic repeat-previous code";
            return false;
          }
          val = lengths[idx - 1];
          rep = 3u + extra;
        } else if (sym == 17u) {
          if (!read_bits(3, extra)) {
            err = "Truncated PNG dynamic zero-repeat code";
            return false;
          }
          rep = 3u + extra;
        } else if (sym == 18u) {
          if (!read_bits(7, extra)) {
            err = "Truncated PNG dynamic long zero-repeat code";
            return false;
          }
          rep = 11u + extra;
        } else {
          err = "Invalid PNG dynamic repeat symbol";
          return false;
        }
        if (idx + rep > total) {
          err = "PNG dynamic Huffman table overflow";
          return false;
        }
        for (std::uint32_t r = 0; r < rep; ++r) {
          lengths[idx++] = val;
        }
      }
    }
    if (lengths[256] == 0) {
      err = "PNG dynamic DEFLATE table missing end-of-block symbol";
      return false;
    }

    Huffman litlen, dist;
    if (!litlen.build(lengths, nlen) || !dist.build(lengths + nlen, ndist)) {
      err = "Invalid PNG dynamic literal/distance Huffman tree";
      return false;
    }
    return decode_huffman_block(litlen, dist, err);
  }

  const std::vector<Slice>* slices_ = nullptr;
  std::size_t slice_idx_ = 0;
  std::size_t byte_pos_ = 0;
  std::uint32_t bit_buf_ = 0;
  std::uint32_t bit_count_ = 0;
  std::uint64_t out_bytes_ = 0;
  std::uint64_t max_out_bytes_ = 0;
  std::uint8_t window_[kWindowSize]{};
  std::size_t win_pos_ = 0;
  std::uint32_t s1_ = 1;
  std::uint32_t s2_ = 0;
};

#if defined(ORBIT_HAVE_STB_IMAGE)
bool verify_with_stb_image(const std::uint8_t* data,
                           std::size_t size,
                           std::uint32_t expected_w,
                           std::uint32_t expected_h,
                           std::string& err) {
  int w = 0, h = 0, comp = 0;
  unsigned char* pixels = stbi_load_from_memory(data, static_cast<int>(size), &w, &h, &comp, 0);
  if (!pixels) {
    err = std::string("Full image decode failed: ") +
          (stbi_failure_reason() ? stbi_failure_reason() : "invalid image stream");
    return false;
  }
  stbi_image_free(pixels);  // Release decoded pixel buffer immediately.
  if (w <= 0 || h <= 0 ||
      static_cast<std::uint32_t>(w) != expected_w ||
      static_cast<std::uint32_t>(h) != expected_h) {
    err = "Decoded image dimensions disagree with validated header metadata";
    return false;
  }
  return true;
}
#endif

bool validate_jpeg_dqt(const std::uint8_t* seg, std::size_t seg_len, std::string& err) {
  std::size_t off = 2;
  if (off >= seg_len) {
    err = "Empty JPEG DQT segment";
    return false;
  }
  while (off < seg_len) {
    const std::uint8_t pq_tq = seg[off++];
    const std::uint8_t pq = (pq_tq >> 4) & 0x0Fu;
    const std::uint8_t tq = pq_tq & 0x0Fu;
    if (pq > 1u || tq > 3u) {
      err = "Invalid JPEG DQT precision or table ID";
      return false;
    }
    const std::size_t tbl_bytes = (pq == 0u) ? 64u : 128u;
    if (off + tbl_bytes > seg_len) {
      err = "Truncated JPEG quantization table";
      return false;
    }
    off += tbl_bytes;
  }
  return true;
}

bool validate_jpeg_dht(const std::uint8_t* seg, std::size_t seg_len, std::string& err) {
  std::size_t off = 2;
  if (off >= seg_len) {
    err = "Empty JPEG DHT segment";
    return false;
  }
  while (off < seg_len) {
    if (off + 17u > seg_len) {
      err = "Truncated JPEG DHT header";
      return false;
    }
    const std::uint8_t tc_th = seg[off++];
    const std::uint8_t tc = (tc_th >> 4) & 0x0Fu;
    const std::uint8_t th = tc_th & 0x0Fu;
    if (tc > 1u || th > 3u) {
      err = "Invalid JPEG DHT class or table ID";
      return false;
    }
    std::size_t sym_count = 0;
    std::int32_t code_space = 1;
    for (int bits = 0; bits < 16; ++bits) {
      const std::uint8_t cnt = seg[off + static_cast<std::size_t>(bits)];
      sym_count += cnt;
      code_space = (code_space << 1) - cnt;
      if (code_space < 0) {
        err = "Over-subscribed JPEG Huffman table";
        return false;
      }
    }
    off += 16u;
    if (off + sym_count > seg_len) {
      err = "Truncated JPEG Huffman symbol table";
      return false;
    }
    off += sym_count;
  }
  return true;
}

ImageValidationResult validate_jpeg(const std::uint8_t* data,
                                    std::size_t size,
                                    const VisualValidationConfig& cfg) {
  ImageValidationResult res;
  if (size < 4 || data[0] != 0xFF || data[1] != 0xD8) {
    res.error = "Malformed JPEG header";
    return res;
  }

  bool found_sof = false;
  bool found_sos = false;
  bool found_eoi = false;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint8_t sof_components = 0;
  std::uint8_t sof_comp_ids[4]{};

  std::size_t pos = 2;
  while (pos < size) {
    if (data[pos] != 0xFF) {
      res.error = "Malformed JPEG marker stream";
      return res;
    }
    while (pos < size && data[pos] == 0xFF) ++pos;
    if (pos >= size) {
      res.error = "Truncated JPEG marker";
      return res;
    }
    const std::uint8_t marker = data[pos++];
    if (marker == 0x00) {
      res.error = "Unexpected byte-stuffed JPEG marker before scan";
      return res;
    }
    if (marker == 0xD9) {
      found_eoi = true;
      break;
    }
    if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
      continue;
    }
    if (pos + 2 > size) {
      res.error = "Truncated JPEG segment length";
      return res;
    }
    const std::size_t seg_len = read_be16(data + pos);
    if (seg_len < 2 || pos + seg_len > size) {
      res.error = "Invalid JPEG segment length";
      return res;
    }
    const std::uint8_t* seg = data + pos;

    if (marker == 0xDB) {
      if (!validate_jpeg_dqt(seg, seg_len, res.error)) return res;
    } else if (marker == 0xC4) {
      if (!validate_jpeg_dht(seg, seg_len, res.error)) return res;
    } else if (marker == 0xDD) {
      if (seg_len != 4) {
        res.error = "Invalid JPEG DRI segment length";
        return res;
      }
    } else if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
      if (found_sof) {
        res.error = "Multiple JPEG SOF frames are unsupported";
        return res;
      }
      if (seg_len < 8) {
        res.error = "Truncated JPEG SOF segment";
        return res;
      }
      const std::uint8_t precision = seg[2];
      height = read_be16(seg + 3);
      width = read_be16(seg + 5);
      sof_components = seg[7];
      if (precision != 8) {
        res.error = "Unsupported JPEG sample precision (only 8-bit is allowed)";
        return res;
      }
      if (sof_components != 1 && sof_components != 3) {
        res.error = "Unsupported JPEG color component count (only grayscale/YCbCr RGB allowed)";
        return res;
      }
      if (seg_len != static_cast<std::size_t>(8 + sof_components * 3)) {
        res.error = "Invalid JPEG SOF component table length";
        return res;
      }
      for (std::uint8_t c = 0; c < sof_components; ++c) {
        const std::uint8_t cid = seg[8 + c * 3];
        const std::uint8_t hv = seg[8 + c * 3 + 1];
        const std::uint8_t tq = seg[8 + c * 3 + 2];
        const std::uint8_t h_samp = (hv >> 4) & 0x0Fu;
        const std::uint8_t v_samp = hv & 0x0Fu;
        if (h_samp < 1 || h_samp > 4 || v_samp < 1 || v_samp > 4 || tq > 3) {
          res.error = "Invalid JPEG component sampling factor or quantization selector";
          return res;
        }
        for (std::uint8_t prev = 0; prev < c; ++prev) {
          if (sof_comp_ids[prev] == cid) {
            res.error = "Duplicate JPEG component ID in SOF";
            return res;
          }
        }
        sof_comp_ids[c] = cid;
      }
      found_sof = true;
    } else if ((marker >= 0xC3 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) ||
               marker == 0xC9 || marker == 0xCA || marker == 0xCB) {
      res.error = "Unsupported JPEG coding mode (only baseline/extended/progressive DCT allowed)";
      return res;
    } else if (marker == 0xDA) {
      if (!found_sof) {
        res.error = "JPEG SOS appeared before SOF";
        return res;
      }
      if (seg_len < 6) {
        res.error = "Truncated JPEG SOS header";
        return res;
      }
      const std::uint8_t ns = seg[2];
      if (ns == 0 || ns > sof_components || seg_len != static_cast<std::size_t>(6 + ns * 2)) {
        res.error = "Invalid JPEG SOS component header";
        return res;
      }
      for (std::uint8_t i = 0; i < ns; ++i) {
        const std::uint8_t cid = seg[3 + i * 2];
        const std::uint8_t td_ta = seg[3 + i * 2 + 1];
        if (((td_ta >> 4) & 0x0Fu) > 3u || (td_ta & 0x0Fu) > 3u) {
          res.error = "Invalid JPEG SOS Huffman table selector";
          return res;
        }
        bool known_id = false;
        for (std::uint8_t c = 0; c < sof_components; ++c) {
          if (sof_comp_ids[c] == cid) known_id = true;
        }
        if (!known_id) {
          res.error = "JPEG SOS references unknown component ID";
          return res;
        }
      }
      const std::uint8_t ss = seg[3 + ns * 2];
      const std::uint8_t se = seg[4 + ns * 2];
      if (ss > 63 || se > 63 || ss > se) {
        res.error = "Invalid JPEG SOS spectral selection range";
        return res;
      }

      found_sos = true;
      // Validate entropy-coded scan stream framing strictly up to exact EOF EOI marker.
      std::size_t sp = pos + seg_len;
      while (sp < size) {
        if (data[sp] != 0xFF) {
          ++sp;
          continue;
        }
        if (sp + 1 >= size) {
          res.error = "Truncated JPEG marker inside scan data";
          return res;
        }
        const std::uint8_t next = data[sp + 1];
        if (next == 0x00) {
          sp += 2;  // Valid byte-stuffed 0xFF literal
        } else if (next >= 0xD0 && next <= 0xD7) {
          sp += 2;  // Valid restart marker RST0..RST7
        } else if (next == 0xFF) {
          ++sp;     // Fill byte
        } else if (next == 0xD9) {
          found_eoi = true;
          sp += 2;
          if (sp != size) {
            res.error = "Unexpected trailing bytes after JPEG EOI marker";
            return res;
          }
          break;
        } else if (next == 0xC4 || next == 0xDB || next == 0xDD || next == 0xDA) {
          // Progressive/multi-scan JPEG: jump back to outer segment parser.
          pos = sp;
          found_eoi = false;
          goto next_segment;
        } else {
          res.error = "Invalid marker inside JPEG entropy-coded scan data";
          return res;
        }
      }
      break;
    }

    pos += seg_len;
    continue;
  next_segment:
    continue;
  }

  if (!found_sof) {
    res.error = "JPEG missing frame dimensions (SOF marker)";
    return res;
  }
  if (!found_sos) {
    res.error = "JPEG missing scan data (SOS marker)";
    return res;
  }
  if (!found_eoi) {
    res.error = "Truncated JPEG: missing end-of-image marker (EOI)";
    return res;
  }

  std::uint64_t decoded_est = 0;
  if (!check_dimensions_and_budget(width, height, 4u, cfg, decoded_est, res.error)) {
    return res;
  }

#if defined(ORBIT_HAVE_STB_IMAGE)
  if (!verify_with_stb_image(data, size, width, height, res.error)) {
    return res;
  }
  res.full_pixel_decode = true;
  res.full_stream_verified = true;
  res.validator_name = "jpeg_structural+stb_image";
#else
  res.full_pixel_decode = false;
  res.full_stream_verified = false;
  res.validator_name = "jpeg_structural_v2_no_idct";
#endif

  res.ok = true;
  res.metadata.format = ImageFormat::Jpeg;
  res.metadata.width = width;
  res.metadata.height = height;
  res.metadata.size_bytes = size;
  res.metadata.decoded_byte_estimate = decoded_est;
  res.metadata.mime_type = mime_type_for(ImageFormat::Jpeg);
  res.metadata.extension = extension_for(ImageFormat::Jpeg);
  return res;
}

ImageValidationResult validate_png(const std::uint8_t* data,
                                   std::size_t size,
                                   const VisualValidationConfig& cfg) {
  static constexpr std::uint8_t kPngSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  ImageValidationResult res;
  if (size < 8 + 12 + 13 + 12 || std::memcmp(data, kPngSig, sizeof(kPngSig)) != 0) {
    res.error = "Malformed PNG signature or truncated header";
    return res;
  }

  std::size_t pos = 8;
  bool seen_ihdr = false;
  bool seen_plte = false;
  bool seen_idat = false;
  bool idat_ended = false;
  bool seen_iend = false;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint8_t bit_depth = 0;
  std::uint8_t color_type = 0;
  std::uint8_t interlace = 0;
  std::vector<ZlibStreamVerifier::Slice> idat_slices;

  while (pos + 12 <= size) {
    const std::uint32_t chunk_len = read_be32(data + pos);
    if (static_cast<std::uint64_t>(pos) + 12ull + static_cast<std::uint64_t>(chunk_len) > size) {
      res.error = "Truncated PNG chunk";
      return res;
    }
    const std::uint8_t* type = data + pos + 4;
    const std::uint8_t* payload = data + pos + 8;
    const std::uint32_t stored_crc = read_be32(payload + chunk_len);
    const std::uint32_t computed_crc = png_crc32(type, static_cast<std::size_t>(4u + chunk_len));
    if (stored_crc != computed_crc) {
      res.error = "PNG chunk CRC-32 mismatch";
      return res;
    }

    if (!seen_ihdr) {
      if (std::memcmp(type, "IHDR", 4) != 0 || chunk_len != 13) {
        res.error = "PNG missing valid leading IHDR chunk";
        return res;
      }
      width = read_be32(payload);
      height = read_be32(payload + 4);
      bit_depth = payload[8];
      color_type = payload[9];
      const std::uint8_t compression = payload[10];
      const std::uint8_t filter = payload[11];
      interlace = payload[12];
      if (!valid_png_depth_color(bit_depth, color_type) ||
          compression != 0 || filter != 0 || interlace > 1) {
        res.error = "Invalid PNG IHDR parameters or unsupported color format";
        return res;
      }
      seen_ihdr = true;
    } else if (std::memcmp(type, "IHDR", 4) == 0) {
      res.error = "Duplicate PNG IHDR chunk";
      return res;
    } else if (std::memcmp(type, "PLTE", 4) == 0) {
      if (seen_plte || seen_idat || color_type == 0 || color_type == 4 ||
          chunk_len == 0 || (chunk_len % 3u) != 0u || chunk_len > 256u * 3u) {
        res.error = "Invalid PNG PLTE chunk";
        return res;
      }
      seen_plte = true;
    } else if (std::memcmp(type, "IDAT", 4) == 0) {
      if (idat_ended) {
        res.error = "Non-contiguous PNG IDAT chunks";
        return res;
      }
      if (color_type == 3 && !seen_plte) {
        res.error = "Indexed PNG missing PLTE before IDAT";
        return res;
      }
      seen_idat = true;
      if (chunk_len > 0) {
        idat_slices.push_back(ZlibStreamVerifier::Slice{payload, chunk_len});
      }
    } else if (std::memcmp(type, "IEND", 4) == 0) {
      if (chunk_len != 0) {
        res.error = "Invalid PNG IEND chunk length";
        return res;
      }
      seen_iend = true;
      pos += 12u + chunk_len;
      if (pos != size) {
        res.error = "Unexpected trailing bytes after PNG IEND chunk";
        return res;
      }
      break;
    } else {
      if (seen_idat) idat_ended = true;
    }

    pos += 12u + chunk_len;
  }

  if (!seen_ihdr || !seen_idat || !seen_iend) {
    res.error = !seen_ihdr ? "PNG missing IHDR chunk"
                : (!seen_idat ? "PNG missing IDAT image data"
                              : "Truncated PNG: missing IEND chunk");
    return res;
  }

  std::uint64_t expected_scanline_bytes = 0;
  if (!png_expected_uncompressed_bytes(width, height, bit_depth, color_type, interlace,
                                       expected_scanline_bytes)) {
    res.error = "PNG uncompressed size overflow";
    return res;
  }
  std::uint64_t decoded_est = 0;
  if (!check_dimensions_and_budget(width, height, 4u, cfg, decoded_est, res.error)) {
    return res;
  }
  if (expected_scanline_bytes > cfg.max_decoded_bytes) {
    res.error = "PNG uncompressed scanlines exceed decompression-bomb limit";
    return res;
  }

  // Full streaming zlib + DEFLATE inflate, Adler-32 checksum, and scanline byte count check.
  ZlibStreamVerifier zlib;
  if (!zlib.verify(idat_slices, expected_scanline_bytes, cfg.max_decoded_bytes, res.error)) {
    return res;
  }
  res.full_stream_verified = true;

#if defined(ORBIT_HAVE_STB_IMAGE)
  if (!verify_with_stb_image(data, size, width, height, res.error)) {
    return res;
  }
  res.full_pixel_decode = true;
  res.validator_name = "png_crc32_zlib+stb_image";
#else
  res.full_pixel_decode = true;  // Full CRC-32 + DEFLATE inflate + Adler-32 + scanline count verified.
  res.validator_name = "png_crc32_deflate_adler32";
#endif

  res.ok = true;
  res.metadata.format = ImageFormat::Png;
  res.metadata.width = width;
  res.metadata.height = height;
  res.metadata.size_bytes = size;
  res.metadata.decoded_byte_estimate = std::max(decoded_est, expected_scanline_bytes);
  res.metadata.mime_type = mime_type_for(ImageFormat::Png);
  res.metadata.extension = extension_for(ImageFormat::Png);
  return res;
}

bool has_supported_image_extension(const std::string& name) {
  const std::string lower = to_lower_str(name);
  auto ends_with = [&](const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    return lower.size() > n && lower.compare(lower.size() - n, n, suffix) == 0;
  };
  return ends_with(".jpg") || ends_with(".jpeg") || ends_with(".png");
}

bool extension_matches_format(const std::string& name, ImageFormat fmt) {
  const std::string lower = to_lower_str(name);
  auto ends_with = [&](const char* suffix) {
    const std::size_t n = std::strlen(suffix);
    return lower.size() > n && lower.compare(lower.size() - n, n, suffix) == 0;
  };
  if (fmt == ImageFormat::Jpeg) return ends_with(".jpg") || ends_with(".jpeg");
  if (fmt == ImageFormat::Png) return ends_with(".png");
  return false;
}

}  // namespace

const char* to_string(ImageFormat fmt) {
  switch (fmt) {
    case ImageFormat::Jpeg: return "jpeg";
    case ImageFormat::Png: return "png";
    case ImageFormat::Unknown:
    default: return "unknown";
  }
}

const char* mime_type_for(ImageFormat fmt) {
  switch (fmt) {
    case ImageFormat::Jpeg: return "image/jpeg";
    case ImageFormat::Png: return "image/png";
    case ImageFormat::Unknown:
    default: return "application/octet-stream";
  }
}

const char* extension_for(ImageFormat fmt) {
  switch (fmt) {
    case ImageFormat::Jpeg: return "jpg";
    case ImageFormat::Png: return "png";
    case ImageFormat::Unknown:
    default: return "";
  }
}

ImageFormat parse_image_mime_type(const std::string& content_type) {
  std::string ct = content_type;
  const std::size_t semi = ct.find(';');
  if (semi != std::string::npos) ct = ct.substr(0, semi);
  while (!ct.empty() && (ct.front() == ' ' || ct.front() == '\t')) ct.erase(ct.begin());
  while (!ct.empty() && (ct.back() == ' ' || ct.back() == '\t' || ct.back() == '\r')) ct.pop_back();
  ct = to_lower_str(ct);
  if (ct == "image/jpeg" || ct == "image/jpg") return ImageFormat::Jpeg;
  if (ct == "image/png") return ImageFormat::Png;
  return ImageFormat::Unknown;
}

const char* to_string(VisualSource source) {
  switch (source) {
    case VisualSource::LocalCaptureDir: return "capture_dir";
    case VisualSource::LanUpload: return "lan_upload";
    case VisualSource::PhotoLibraryOptIn: return "photo_library_opt_in";
    case VisualSource::None:
    default: return "none";
  }
}

const char* to_string(VisualBufferMode mode) {
  switch (mode) {
    case VisualBufferMode::Active: return "active";
    case VisualBufferMode::Paused: return "paused";
    case VisualBufferMode::Disabled:
    default: return "disabled";
  }
}

bool is_safe_basename(const std::string& child_name) {
  if (child_name.empty() || child_name == "." || child_name == "..") return false;
  if (child_name.front() == '.') return false;
  if (child_name.size() > 128) return false;
  for (unsigned char c : child_name) {
    if (c == '/' || c == '\\' || c == '\0' || c < 0x20) return false;
  }
  return true;
}

ImageValidationResult validate_image_bytes(const std::uint8_t* data,
                                           std::size_t size,
                                           const VisualValidationConfig& cfg) {
  ImageValidationResult res;
  if (!data || size == 0) {
    res.error = "Empty image payload";
    return res;
  }
  if (size > cfg.max_file_bytes) {
    res.error = "Image payload exceeds size limit (" + std::to_string(size) + " > " +
                std::to_string(cfg.max_file_bytes) + " bytes)";
    return res;
  }
  if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) {
    return validate_jpeg(data, size, cfg);
  }
  if (size >= 8 && data[0] == 0x89 && data[1] == 0x50 && data[2] == 0x4E && data[3] == 0x47) {
    return validate_png(data, size, cfg);
  }
  res.error = "Unsupported image format (only JPEG and PNG are allowed)";
  return res;
}

ImageValidationResult validate_image_file(const std::string& path,
                                          const VisualValidationConfig& cfg,
                                          std::vector<std::uint8_t>* load_bytes_out) {
  ImageValidationResult res;
  struct stat st {};
  if (lstat(path.c_str(), &st) != 0) {
    res.error = "Image file is not accessible";
    return res;
  }
  if (!S_ISREG(st.st_mode)) {
    res.error = "Rejected non-regular file (symlinks and directories are disallowed)";
    return res;
  }
  if (st.st_size <= 0) {
    res.error = "Empty image file";
    return res;
  }
  const std::uint64_t fsize = static_cast<std::uint64_t>(st.st_size);
  if (fsize > cfg.max_file_bytes) {
    res.error = "Image file exceeds size limit (" + std::to_string(fsize) + " > " +
                std::to_string(cfg.max_file_bytes) + " bytes)";
    return res;
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    res.error = "Failed to open image file";
    return res;
  }

  std::vector<std::uint8_t> buf(static_cast<std::size_t>(fsize));
  in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
  if (!in || static_cast<std::size_t>(in.gcount()) != buf.size()) {
    res.error = "Failed to read complete image file";
    return res;
  }

  res = validate_image_bytes(buf.data(), buf.size(), cfg);
  if (res.ok && load_bytes_out != nullptr) {
    *load_bytes_out = std::move(buf);
  }
  return res;
}

std::string base64_encode(const std::uint8_t* data, std::size_t size) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  if (!data || size == 0) return {};
  std::string out;
  out.reserve(((size + 2u) / 3u) * 4u);
  for (std::size_t i = 0; i < size; i += 3u) {
    const std::uint32_t b0 = data[i];
    const bool has_b1 = (i + 1u < size);
    const bool has_b2 = (i + 2u < size);
    const std::uint32_t b1 = has_b1 ? data[i + 1u] : 0u;
    const std::uint32_t b2 = has_b2 ? data[i + 2u] : 0u;
    const std::uint32_t n = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kTable[(n >> 18) & 0x3Fu]);
    out.push_back(kTable[(n >> 12) & 0x3Fu]);
    out.push_back(has_b1 ? kTable[(n >> 6) & 0x3Fu] : '=');
    out.push_back(has_b2 ? kTable[n & 0x3Fu] : '=');
  }
  return out;
}

VisualPollResult NullVisualInputAdapter::poll_next_frame(ResourceManager*) {
  VisualPollResult r;
  r.has_frame = false;
  r.source_available = false;
  r.status = status_message();
  return r;
}

DirectoryVisualCaptureAdapter::DirectoryVisualCaptureAdapter(std::string capture_dir,
                                                             VisualValidationConfig validation)
    : capture_dir_(std::move(capture_dir)), validation_(validation) {}

void DirectoryVisualCaptureAdapter::set_capture_dir(const std::string& capture_dir) {
  std::lock_guard<std::mutex> lock(mutex_);
  capture_dir_ = capture_dir;
  seen_.clear();
  last_status_ = "Capture directory updated";
}

std::string DirectoryVisualCaptureAdapter::capture_dir() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return capture_dir_;
}

void DirectoryVisualCaptureAdapter::reset_seen() {
  std::lock_guard<std::mutex> lock(mutex_);
  seen_.clear();
}

bool DirectoryVisualCaptureAdapter::is_available() const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (capture_dir_.empty()) return false;
  struct stat st {};
  return lstat(capture_dir_.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string DirectoryVisualCaptureAdapter::status_message() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return last_status_;
}

std::uint64_t DirectoryVisualCaptureAdapter::accepted_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return accepted_;
}

std::uint64_t DirectoryVisualCaptureAdapter::rejected_count() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return rejected_;
}

VisualPollResult DirectoryVisualCaptureAdapter::poll_next_frame(ResourceManager* resources) {
  VisualPollResult out;
  std::string dir;
  VisualValidationConfig cfg;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    dir = capture_dir_;
    cfg = validation_;
  }
  if (dir.empty()) {
    out.error = "Capture directory path is empty";
    return out;
  }

  struct stat dst {};
  if (lstat(dir.c_str(), &dst) != 0 || !S_ISDIR(dst.st_mode)) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_status_ = "Capture directory unavailable or is a symlink";
    out.error = last_status_;
    return out;
  }

  DIR* dp = opendir(dir.c_str());
  if (!dp) {
    std::lock_guard<std::mutex> lock(mutex_);
    last_status_ = "Capture directory unavailable";
    out.error = last_status_;
    return out;
  }
  out.source_available = true;

  struct Candidate {
    SeenKey key;
    std::string full_path;
  };
  std::vector<Candidate> candidates;

  while (struct dirent* ent = readdir(dp)) {
    const std::string name = ent->d_name;
    if (!is_safe_basename(name) || !has_supported_image_extension(name)) {
      continue;
    }
    const std::string full = join_dir(dir, name);
    struct stat st {};
    if (lstat(full.c_str(), &st) != 0) continue;
    if (!S_ISREG(st.st_mode)) {
      std::lock_guard<std::mutex> lock(mutex_);
      ++rejected_;
      continue;
    }
    SeenKey key{name,
                st.st_size > 0 ? static_cast<std::uint64_t>(st.st_size) : 0u,
                static_cast<std::int64_t>(st.st_mtime)};
    candidates.push_back(Candidate{std::move(key), full});
  }
  closedir(dp);

  std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
    if (a.key.mtime_sec != b.key.mtime_sec) return a.key.mtime_sec < b.key.mtime_sec;
    return a.key.name < b.key.name;
  });

  for (const auto& cand : candidates) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (seen_.count(cand.key) != 0) continue;
    }

    std::vector<std::uint8_t> loaded;
    const auto val = validate_image_file(cand.full_path, cfg, &loaded);
    const bool ext_ok = val.ok && extension_matches_format(cand.key.name, val.metadata.format);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      // Bound seen_ to prevent unbounded growth across long sessions.
      if (seen_.size() >= 1024u) {
        seen_.erase(seen_.begin());
      }
      seen_.insert(cand.key);
      if (!val.ok || !ext_ok) {
        ++rejected_;
        last_status_ = !val.ok
                           ? ("Rejected " + cand.key.name + ": " + val.error)
                           : ("Rejected " + cand.key.name + ": extension does not match image format");
        out.error = last_status_;
        continue;
      }
      ++accepted_;
      out.frame.id = next_frame_id_++;
      last_status_ = "Accepted " + cand.key.name;
    }

    out.frame.source = VisualSource::LocalCaptureDir;
    out.frame.timestamp_ms = wall_now_ms();
    out.frame.metadata = val.metadata;
    out.frame.label = cand.key.name;
    if (resources != nullptr) {
      bool reused = false;
      out.frame.vision_buffer_handle =
          resources->acquire_vision_buffer(static_cast<std::uint64_t>(loaded.size()), reused);
    }
    out.frame.encoded_bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(loaded));
    out.has_frame = true;
    out.error.clear();
    out.status = "Loaded " + cand.key.name;
    return out;
  }

  out.status = "No new capture frames";
  return out;
}

PhotoLibraryProbe::PhotoLibraryProbe(std::string photo_root)
    : photo_root_(std::move(photo_root)) {}

void PhotoLibraryProbe::set_opt_in_enabled(bool enabled) {
  std::lock_guard<std::mutex> lock(mutex_);
  opt_in_enabled_ = enabled;
}

bool PhotoLibraryProbe::opt_in_enabled() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return opt_in_enabled_;
}

std::string PhotoLibraryProbe::photo_root() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return photo_root_;
}

PhotoProbeResult PhotoLibraryProbe::probe_read_only() const {
  PhotoProbeResult res;
  std::string root;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    res.opt_in_enabled = opt_in_enabled_;
    root = photo_root_;
  }
  if (!res.opt_in_enabled) {
    res.message = "Opt-in disabled; photo library was not accessed";
    return res;
  }
  res.checked = true;
  DIR* dp = opendir(root.c_str());
  if (!dp) {
    res.accessible = false;
    res.message = "Photo library is not readable in current environment";
    return res;
  }
  closedir(dp);
  res.accessible = true;
  res.message = "Photo library path is readable (read-only opt-in probe only; no files read)";
  return res;
}

VisualContextBuffer::VisualContextBuffer(ResourceManager* resources, VisualContextConfig config)
    : resources_(resources), config_(config) {}

VisualContextBuffer::~VisualContextBuffer() {
  std::lock_guard<std::mutex> lock(mutex_);
  clear_locked(false);
}

void VisualContextBuffer::attach_resource_manager(ResourceManager* resources) {
  std::lock_guard<std::mutex> lock(mutex_);
  resources_ = resources;
}

void VisualContextBuffer::enable() {
  std::lock_guard<std::mutex> lock(mutex_);
  mode_ = VisualBufferMode::Active;
}

void VisualContextBuffer::pause() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (mode_ == VisualBufferMode::Active) {
    mode_ = VisualBufferMode::Paused;
  }
}

void VisualContextBuffer::resume() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (mode_ == VisualBufferMode::Paused && !pressure_suspended_) {
    mode_ = VisualBufferMode::Active;
  }
}

void VisualContextBuffer::disable() {
  std::lock_guard<std::mutex> lock(mutex_);
  mode_ = VisualBufferMode::Disabled;
  clear_locked(true);
}

void VisualContextBuffer::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  clear_locked(true);
}

void VisualContextBuffer::release_frame_locked(VisualFrame& frame) {
  if (resources_ != nullptr && frame.vision_buffer_handle != 0) {
    resources_->release_vision_buffer(frame.vision_buffer_handle);
  }
  frame.release_payload();
}

void VisualContextBuffer::clear_locked(bool increment_counter) {
  for (auto& f : frames_) {
    release_frame_locked(f);
  }
  const bool had_frames = !frames_.empty();
  frames_.clear();
  total_bytes_ = 0;
  if (increment_counter && had_frames) {
    ++cleared_count_;
  }
  if (resources_ != nullptr) {
    resources_->purge_idle_vision_buffers();
  }
}

void VisualContextBuffer::effective_limits_locked(std::size_t& max_frames_out,
                                                  std::size_t& max_bytes_out) const {
  if (last_pressure_ == PressureLevel::Critical) {
    max_frames_out = 0;
    max_bytes_out = 0;
  } else if (last_pressure_ == PressureLevel::Elevated) {
    max_frames_out = std::min(config_.max_frames, config_.elevated_max_frames);
    max_bytes_out = std::min(config_.max_total_bytes, config_.elevated_max_bytes);
  } else {
    max_frames_out = config_.max_frames;
    max_bytes_out = config_.max_total_bytes;
  }
}

void VisualContextBuffer::trim_locked(std::size_t max_frames, std::size_t max_bytes) {
  while (!frames_.empty() &&
         (frames_.size() > max_frames || total_bytes_ > max_bytes)) {
    VisualFrame& oldest = frames_.front();
    const std::size_t sz = oldest.byte_size();
    release_frame_locked(oldest);
    frames_.pop_front();
    total_bytes_ = (sz <= total_bytes_) ? (total_bytes_ - sz) : 0;
    ++evicted_count_;
  }
}

bool VisualContextBuffer::push(VisualFrame&& frame, std::string* reason_out) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (mode_ == VisualBufferMode::Disabled) {
    release_frame_locked(frame);
    ++dropped_count_;
    if (reason_out) *reason_out = "Visual input is disabled";
    return false;
  }
  if (mode_ == VisualBufferMode::Paused) {
    release_frame_locked(frame);
    ++dropped_count_;
    if (reason_out) *reason_out = "Visual input is paused";
    return false;
  }
  if (pressure_suspended_ || last_pressure_ == PressureLevel::Critical) {
    release_frame_locked(frame);
    ++dropped_count_;
    if (reason_out) *reason_out = "Visual input suspended under critical memory pressure";
    return false;
  }

  std::size_t max_frames = 0;
  std::size_t max_bytes = 0;
  effective_limits_locked(max_frames, max_bytes);

  const std::size_t fbytes = frame.byte_size();
  if (!frame.encoded_bytes || fbytes == 0) {
    release_frame_locked(frame);
    ++dropped_count_;
    if (reason_out) *reason_out = "Frame payload is empty";
    return false;
  }
  if (max_frames == 0 || fbytes > max_bytes) {
    release_frame_locked(frame);
    ++dropped_count_;
    if (reason_out) *reason_out = "Frame exceeds effective rolling buffer byte limit";
    return false;
  }

  if (frame.id == 0) {
    frame.id = next_id_++;
  }
  if (frame.timestamp_ms == 0) {
    frame.timestamp_ms = wall_now_ms();
  }

  while (!frames_.empty() &&
         (frames_.size() >= max_frames || total_bytes_ + fbytes > max_bytes)) {
    VisualFrame& oldest = frames_.front();
    const std::size_t sz = oldest.byte_size();
    release_frame_locked(oldest);
    frames_.pop_front();
    total_bytes_ = (sz <= total_bytes_) ? (total_bytes_ - sz) : 0;
    ++evicted_count_;
  }

  last_frame_ts_ = frame.timestamp_ms;
  last_source_ = frame.source;
  total_bytes_ += fbytes;
  frames_.push_back(std::move(frame));
  ++pushed_count_;
  return true;
}

void VisualContextBuffer::on_pressure_level(PressureLevel level) {
  std::lock_guard<std::mutex> lock(mutex_);
  last_pressure_ = level;
  if (level == PressureLevel::Critical) {
    pressure_suspended_ = true;
    clear_locked(true);
    return;
  }
  pressure_suspended_ = false;
  std::size_t max_frames = 0;
  std::size_t max_bytes = 0;
  effective_limits_locked(max_frames, max_bytes);
  trim_locked(max_frames, max_bytes);
}

std::vector<VisualFrame> VisualContextBuffer::snapshot_latest(std::size_t max_count) const {
  std::lock_guard<std::mutex> lock(mutex_);
  std::vector<VisualFrame> out;
  if (max_count == 0 || frames_.empty()) return out;
  const std::size_t take = std::min(max_count, frames_.size());
  const std::size_t start = frames_.size() - take;
  out.reserve(take);
  for (std::size_t i = start; i < frames_.size(); ++i) {
    VisualFrame copy = frames_[i];
    copy.vision_buffer_handle = 0;
    out.push_back(std::move(copy));
  }
  return out;
}

VisualContextStats VisualContextBuffer::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  VisualContextStats s;
  s.mode = mode_;
  s.pressure_suspended = pressure_suspended_;
  s.last_pressure = last_pressure_;
  s.frame_count = frames_.size();
  s.total_bytes = total_bytes_;
  effective_limits_locked(s.max_frames_effective, s.max_bytes_effective);
  s.pushed_count = pushed_count_;
  s.evicted_count = evicted_count_;
  s.dropped_count = dropped_count_;
  s.cleared_count = cleared_count_;
  s.last_frame_timestamp_ms = last_frame_ts_;
  s.last_source = last_source_;
  return s;
}

VisualBufferMode VisualContextBuffer::mode() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return mode_;
}

bool VisualContextBuffer::is_pressure_suspended() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return pressure_suspended_;
}

}  // namespace orbit
