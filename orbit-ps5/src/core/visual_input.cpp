// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/visual_input.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <utility>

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

bool check_dimensions(std::uint32_t w,
                      std::uint32_t h,
                      const VisualValidationConfig& cfg,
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
  const std::uint64_t pixels = static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h);
  if (pixels > cfg.max_pixels) {
    err = "Image pixel count exceeds maximum allowed";
    return false;
  }
  return true;
}

bool is_jpeg_sof_marker(std::uint8_t marker) {
  switch (marker) {
    case 0xC0:  // SOF0 Baseline DCT
    case 0xC1:  // SOF1 Extended sequential DCT
    case 0xC2:  // SOF2 Progressive DCT
    case 0xC3:  // SOF3 Lossless
    case 0xC5:
    case 0xC6:
    case 0xC7:
    case 0xC9:
    case 0xCA:
    case 0xCB:
    case 0xCD:
    case 0xCE:
    case 0xCF:
      return true;
    default:
      return false;
  }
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
    // Standalone markers without length field (TEM / RST0..RST7).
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

    if (is_jpeg_sof_marker(marker)) {
      if (seg_len < 8) {
        res.error = "Truncated JPEG SOF segment";
        return res;
      }
      const std::uint8_t precision = data[pos + 2];
      height = read_be16(data + pos + 3);
      width = read_be16(data + pos + 5);
      const std::uint8_t components = data[pos + 7];
      if (precision == 0 || components == 0 || seg_len < static_cast<std::size_t>(8 + components * 3)) {
        res.error = "Invalid JPEG SOF metadata";
        return res;
      }
      found_sof = true;
    } else if (marker == 0xDA) {
      // Start of Scan: verify EOI marker (FF D9) exists at tail of payload.
      found_sos = true;
      if (size >= pos + seg_len + 2 && data[size - 2] == 0xFF && data[size - 1] == 0xD9) {
        found_eoi = true;
      }
      break;
    }
    pos += seg_len;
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
  if (!check_dimensions(width, height, cfg, res.error)) {
    return res;
  }

  res.ok = true;
  res.metadata.format = ImageFormat::Jpeg;
  res.metadata.width = width;
  res.metadata.height = height;
  res.metadata.size_bytes = size;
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
  bool seen_iend = false;
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  while (pos + 12 <= size) {
    const std::uint32_t chunk_len = read_be32(data + pos);
    const std::uint8_t* type = data + pos + 4;
    if (static_cast<std::uint64_t>(pos) + 12ull + static_cast<std::uint64_t>(chunk_len) > size) {
      res.error = "Truncated PNG chunk";
      return res;
    }

    if (!seen_ihdr) {
      if (std::memcmp(type, "IHDR", 4) != 0 || chunk_len != 13) {
        res.error = "PNG missing valid leading IHDR chunk";
        return res;
      }
      width = read_be32(data + pos + 8);
      height = read_be32(data + pos + 12);
      const std::uint8_t bit_depth = data[pos + 16];
      const std::uint8_t color_type = data[pos + 17];
      const std::uint8_t compression = data[pos + 18];
      const std::uint8_t filter = data[pos + 19];
      const std::uint8_t interlace = data[pos + 20];
      if (bit_depth == 0 || compression != 0 || filter != 0 || interlace > 1 ||
          (color_type != 0 && color_type != 2 && color_type != 3 &&
           color_type != 4 && color_type != 6)) {
        res.error = "Invalid PNG IHDR parameters";
        return res;
      }
      seen_ihdr = true;
    } else if (std::memcmp(type, "IEND", 4) == 0) {
      if (chunk_len != 0) {
        res.error = "Invalid PNG IEND chunk length";
        return res;
      }
      seen_iend = true;
      pos += 12u + chunk_len;
      break;
    }

    pos += 12u + chunk_len;
  }

  if (!seen_ihdr) {
    res.error = "PNG missing IHDR chunk";
    return res;
  }
  if (!seen_iend) {
    res.error = "Truncated PNG: missing IEND chunk";
    return res;
  }
  if (!check_dimensions(width, height, cfg, res.error)) {
    return res;
  }

  res.ok = true;
  res.metadata.format = ImageFormat::Png;
  res.metadata.width = width;
  res.metadata.height = height;
  res.metadata.size_bytes = size;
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
  return stat(capture_dir_.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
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
    {
      std::lock_guard<std::mutex> lock(mutex_);
      seen_.insert(cand.key);
      if (!val.ok) {
        ++rejected_;
        last_status_ = "Rejected " + cand.key.name + ": " + val.error;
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
    // Single ownership transfer: move loaded bytes straight into shared_ptr (no copy).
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
  // Strictly read-only directory existence/open check: does NOT enumerate, copy,
  // upload, or modify any user photos.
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

  // Reserve room before pushing new frame.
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
    copy.vision_buffer_handle = 0;  // Ownership stays inside VisualContextBuffer.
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
