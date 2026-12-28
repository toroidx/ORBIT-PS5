// ORBIT Phase 2.4B visual-input abstraction, strict binary image validation,
// replaceable local capture adapter, bounded rolling visual context buffer,
// and explicit opt-in read-only photo-library probe.
//
// Zero speculative framebuffer capture: this module only accepts validated
// image files/bytes from explicitly permitted sources (/data/ORBIT/captures/,
// authenticated LAN uploads, or an opt-in read-only probe).
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "core/resource_manager.hpp"

namespace orbit {

enum class ImageFormat {
  Unknown,
  Jpeg,
  Png,
};

const char* to_string(ImageFormat fmt);
const char* mime_type_for(ImageFormat fmt);
const char* extension_for(ImageFormat fmt);
ImageFormat parse_image_mime_type(const std::string& content_type);

enum class VisualSource {
  None,
  LocalCaptureDir,
  LanUpload,
  PhotoLibraryOptIn,
};

const char* to_string(VisualSource source);

enum class VisualBufferMode {
  Disabled,
  Paused,
  Active,
};

const char* to_string(VisualBufferMode mode);

struct VisualValidationConfig {
  std::size_t max_file_bytes = 4u * 1024u * 1024u;  // 4 MiB compressed payload cap
  std::uint32_t min_width = 1;
  std::uint32_t min_height = 1;
  std::uint32_t max_width = 3840;
  std::uint32_t max_height = 2160;
  std::uint64_t max_pixels = 3840ull * 2160ull;          // 8.29 MP cap
  std::uint64_t max_decoded_bytes = 36ull * 1024ull * 1024ull;  // 36 MiB decompression bomb cap
};

struct ImageMetadata {
  ImageFormat format = ImageFormat::Unknown;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::size_t size_bytes = 0;
  std::uint64_t decoded_byte_estimate = 0;
  std::string mime_type;
  std::string extension;
};

struct ImageValidationResult {
  bool ok = false;
  // True when full DEFLATE/zlib stream (PNG) or stb_image pixel decode completed.
  bool full_stream_verified = false;
  bool full_pixel_decode = false;
  std::string validator_name;
  ImageMetadata metadata;
  std::string error;
};

// Validates binary magic bytes, header structure, dimensions, terminator marker,
// and size limits without decoding full pixel arrays or copying the payload.
ImageValidationResult validate_image_bytes(const std::uint8_t* data,
                                           std::size_t size,
                                           const VisualValidationConfig& cfg = {});

inline ImageValidationResult validate_image_bytes(const std::vector<std::uint8_t>& bytes,
                                                  const VisualValidationConfig& cfg = {}) {
  return validate_image_bytes(bytes.data(), bytes.size(), cfg);
}

// Validates a regular (non-symlink) file on disk. Checks size before reading.
// If load_bytes_out is non-null, reads accepted bytes into a single buffer.
ImageValidationResult validate_image_file(const std::string& path,
                                          const VisualValidationConfig& cfg,
                                          std::vector<std::uint8_t>* load_bytes_out = nullptr);

// RFC 4648 base64 encoding for OpenAI-compatible multimodal image_url data URIs.
std::string base64_encode(const std::uint8_t* data, std::size_t size);

inline std::string base64_encode(const std::vector<std::uint8_t>& bytes) {
  return base64_encode(bytes.data(), bytes.size());
}

// Returns true if child_name is a single safe basename with no path separators or "..".
bool is_safe_basename(const std::string& child_name);

// Immutable shared image frame moving through adapter -> buffer -> prompt builder
// without redundant full-image copies.
struct VisualFrame {
  std::uint64_t id = 0;
  VisualSource source = VisualSource::None;
  std::int64_t timestamp_ms = 0;
  ImageMetadata metadata;
  std::string label;  // Safe basename/tag only (never secrets or full private paths).
  std::shared_ptr<const std::vector<std::uint8_t>> encoded_bytes;
  std::uint64_t vision_buffer_handle = 0;  // Optional ResourceManager accounting handle.

  std::size_t byte_size() const {
    return encoded_bytes ? encoded_bytes->size() : metadata.size_bytes;
  }

  void release_payload() {
    encoded_bytes.reset();
    vision_buffer_handle = 0;
  }
};

struct VisualPollResult {
  bool has_frame = false;
  bool source_available = false;
  VisualFrame frame;
  std::string status;
  std::string error;
};

// Replaceable visual-input abstraction.
class IVisualInputAdapter {
 public:
  virtual ~IVisualInputAdapter() = default;

  virtual VisualSource source() const = 0;
  virtual const char* name() const = 0;
  virtual bool is_available() const = 0;
  virtual VisualPollResult poll_next_frame(ResourceManager* resources) = 0;
  virtual std::string status_message() const = 0;
};

// Honest default adapter when no visual source is configured.
class NullVisualInputAdapter : public IVisualInputAdapter {
 public:
  VisualSource source() const override { return VisualSource::None; }
  const char* name() const override { return "none"; }
  bool is_available() const override { return false; }
  VisualPollResult poll_next_frame(ResourceManager* resources) override;
  std::string status_message() const override { return "No visual input source configured"; }
};

// Local capture-directory adapter targeting /data/ORBIT/captures/ (or test path).
// Rejects symlinks, dotfiles, unsafe names, malformed images, and oversized files.
class DirectoryVisualCaptureAdapter : public IVisualInputAdapter {
 public:
  DirectoryVisualCaptureAdapter(std::string capture_dir,
                                VisualValidationConfig validation = {});

  void set_capture_dir(const std::string& capture_dir);
  std::string capture_dir() const;

  void reset_seen();

  VisualSource source() const override { return VisualSource::LocalCaptureDir; }
  const char* name() const override { return "capture-dir"; }
  bool is_available() const override;
  VisualPollResult poll_next_frame(ResourceManager* resources) override;
  std::string status_message() const override;

  std::uint64_t accepted_count() const;
  std::uint64_t rejected_count() const;

 private:
  struct SeenKey {
    std::string name;
    std::uint64_t size = 0;
    std::int64_t mtime_sec = 0;

    bool operator<(const SeenKey& o) const {
      if (name != o.name) return name < o.name;
      if (size != o.size) return size < o.size;
      return mtime_sec < o.mtime_sec;
    }
  };

  mutable std::mutex mutex_;
  std::string capture_dir_;
  VisualValidationConfig validation_;
  std::set<SeenKey> seen_;
  std::uint64_t accepted_ = 0;
  std::uint64_t rejected_ = 0;
  std::uint64_t next_frame_id_ = 1;
  std::string last_status_ = "Capture directory not yet polled";
};

// Explicitly opt-in, strictly read-only probe for PS5 Create-button photos
// (/user/av_contents/photo/). Never accesses the directory unless enabled by
// the user. Never copies, uploads, or deletes any private photo.
struct PhotoProbeResult {
  bool opt_in_enabled = false;
  bool accessible = false;
  bool checked = false;
  std::string message;
};

class PhotoLibraryProbe {
 public:
  explicit PhotoLibraryProbe(std::string photo_root = "/user/av_contents/photo");

  void set_opt_in_enabled(bool enabled);
  bool opt_in_enabled() const;

  PhotoProbeResult probe_read_only() const;
  std::string photo_root() const;

 private:
  mutable std::mutex mutex_;
  std::string photo_root_;
  bool opt_in_enabled_ = false;
};

struct VisualContextConfig {
  std::size_t max_frames = 4;
  std::size_t max_total_bytes = 8u * 1024u * 1024u;  // 8 MiB rolling cap
  std::size_t elevated_max_frames = 2;
  std::size_t elevated_max_bytes = 4u * 1024u * 1024u;  // 4 MiB under Elevated pressure
};

struct VisualContextStats {
  VisualBufferMode mode = VisualBufferMode::Disabled;
  bool pressure_suspended = false;
  PressureLevel last_pressure = PressureLevel::Unknown;
  std::size_t frame_count = 0;
  std::size_t total_bytes = 0;
  std::size_t max_frames_effective = 4;
  std::size_t max_bytes_effective = 8u * 1024u * 1024u;
  std::uint64_t pushed_count = 0;
  std::uint64_t evicted_count = 0;
  std::uint64_t dropped_count = 0;
  std::uint64_t cleared_count = 0;
  std::int64_t last_frame_timestamp_ms = 0;
  VisualSource last_source = VisualSource::None;
};

// Bounded rolling visual context history integrated with ResourceManager.
// Releases ResourceManager vision buffer handles promptly on eviction, clear,
// disable, or critical memory pressure.
class VisualContextBuffer {
 public:
  explicit VisualContextBuffer(ResourceManager* resources = nullptr,
                               VisualContextConfig config = {});
  ~VisualContextBuffer();

  VisualContextBuffer(const VisualContextBuffer&) = delete;
  VisualContextBuffer& operator=(const VisualContextBuffer&) = delete;

  void attach_resource_manager(ResourceManager* resources);

  void enable();
  void pause();
  void resume();
  void disable();  // Stops acceptance and clears all buffered frames immediately.
  void clear();    // Releases all buffered frames immediately while keeping mode.

  // Accepts a frame by move (no redundant byte copy). Returns false when paused,
  // disabled, pressure-suspended, empty, or exceeding effective byte cap.
  bool push(VisualFrame&& frame, std::string* reason_out = nullptr);

  // Updates effective limits from ResourceManager pressure level. Critical
  // pressure suspends background visual context and releases all buffered frames.
  void on_pressure_level(PressureLevel level);

  // Returns up to max_count newest frames in chronological order (oldest -> newest).
  std::vector<VisualFrame> snapshot_latest(std::size_t max_count) const;

  VisualContextStats stats() const;
  VisualBufferMode mode() const;
  bool is_pressure_suspended() const;

 private:
  void clear_locked(bool increment_counter);
  void release_frame_locked(VisualFrame& frame);
  void trim_locked(std::size_t max_frames, std::size_t max_bytes);
  void effective_limits_locked(std::size_t& max_frames_out, std::size_t& max_bytes_out) const;

  mutable std::mutex mutex_;
  ResourceManager* resources_ = nullptr;
  VisualContextConfig config_;
  VisualBufferMode mode_ = VisualBufferMode::Disabled;
  bool pressure_suspended_ = false;
  PressureLevel last_pressure_ = PressureLevel::Unknown;
  std::deque<VisualFrame> frames_;
  std::size_t total_bytes_ = 0;
  std::uint64_t next_id_ = 1;
  std::uint64_t pushed_count_ = 0;
  std::uint64_t evicted_count_ = 0;
  std::uint64_t dropped_count_ = 0;
  std::uint64_t cleared_count_ = 0;
  std::int64_t last_frame_ts_ = 0;
  VisualSource last_source_ = VisualSource::None;
};

}  // namespace orbit
