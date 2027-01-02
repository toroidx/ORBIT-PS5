// Real PS5 platform adapter implementing ORBIT's portable platform interfaces
// on top of the forked PS5LM native runtime.
//
// Deliberately decoupled from ps5-homebrew-ui headers so both the PS5 cross-build
// and host C++17 unit tests compile this adapter cleanly.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>

#include "core/types.hpp"
#include "platform/platform_interfaces.hpp"

namespace orbit::ps5 {

// Resolved per-title writable file locations under the active PS5 data root
// (/data/ORBIT when full storage is open, or /download0/ORBIT in app storage).
struct Ps5StoragePaths {
  std::string root;
  std::string config_file;
  std::string memory_file;
  std::string game_notes_file;
  std::string status_file;
  std::string capture_dir;
  std::string ingest_token_file;
  std::string remote_token_file;

  // Persistent offline game knowledge directory (<root>/knowledge).
  // Kept strictly separate from replaceable /app0 and from memory/game notes files.
  std::string knowledge_root() const;

  // Staging inbox directory for offline knowledge pack imports (<root>/knowledge/inbox).
  std::string knowledge_inbox_dir() const;

  // Persistent memory v2 directory (<root>/memory).
  // Kept strictly separate from replaceable /app0 and from KnowledgeStore packs.
  std::string memory_root() const;

  static Ps5StoragePaths from_root(const std::string& data_root);
};

// Plain snapshot of controller/USB navigation edges pushed from main.cpp.
struct PadInputSnapshot {
  bool connected = false;
  bool nav_up = false;
  bool nav_down = false;
  bool nav_left = false;
  bool nav_right = false;
  bool confirm = false;
  bool cancel = false;
  bool north = false;      // Triangle
  bool west = false;       // Square
  bool page_prev = false;  // L1
  bool page_next = false;  // R1
  bool jump_prev = false;  // L2
  bool jump_next = false;  // R2
};

// Host callbacks wired by main.cpp to PS5LM's logging, notification, and restart paths.
struct Ps5HostCallbacks {
  std::function<void(const std::string&)> log;
  std::function<void(const std::string&)> notify;
  std::function<void(orbit::CoreState)> play_state_cue;
  std::function<void(const std::string&)> request_restart;
};

// Honest audio output adapter.
// Raw PCM16 TTS playback (including DualSense speaker routing) is unverified on
// PS5 firmware 14.42 standalone titles, so is_supported() intentionally returns
// false. State-change SFX cues route through PS5LM's existing Mixer/SoundBank
// when wired via Ps5HostCallbacks::play_state_cue.
class Ps5AudioOutput : public orbit::platform::IAudioOutput {
 public:
  void set_cue_callback(std::function<void(orbit::CoreState)> cb);

  bool is_supported() const override { return false; }
  bool init(std::string& error_out) override;
  bool play_pcm16_stereo(const std::int16_t* samples,
                         std::size_t frame_count,
                         std::uint32_t sample_rate_hz) override;
  void shutdown() override;

  void emit_state_cue(orbit::CoreState state);

 private:
  mutable std::mutex mutex_;
  std::function<void(orbit::CoreState)> cue_cb_;
  bool initialized_ = false;
};

// Honest audio input placeholder.
// DualSense built-in microphone capture is NOT implemented or verified on
// PS5 firmware 14.42 standalone homebrew titles.
class Ps5AudioInput : public orbit::platform::IAudioInput {
 public:
  bool is_supported() const override { return false; }
  bool init(std::string& error_out) override;
  bool start_capture(std::string& error_out) override;
  void stop_capture() override;
  std::size_t read_pcm16_mono(std::int16_t* out_samples, std::size_t max_frames) override;
  void shutdown() override;
};

// Thread-safe controller/USB action adapter feeding orbit::platform::InputAction.
class Ps5InputAdapter : public orbit::platform::IInputController {
 public:
  bool init(std::string& error_out) override;
  void push_snapshot(const PadInputSnapshot& snapshot);
  void push_action(orbit::platform::InputAction action);
  orbit::platform::InputAction poll_action() override;
  void shutdown() override;

 private:
  static constexpr std::size_t kMaxQueuedActions = 32;
  std::mutex mutex_;
  std::deque<orbit::platform::InputAction> queue_;
  bool initialized_ = false;
};

// Aggregates PS5 platform services owned by OrbitApp.
class Ps5PlatformBridge {
 public:
  Ps5PlatformBridge() = default;

  void configure(const std::string& data_root, Ps5HostCallbacks callbacks);

  const Ps5StoragePaths& paths() const { return paths_; }
  Ps5AudioOutput& audio_output() { return audio_out_; }
  Ps5AudioInput& audio_input() { return audio_in_; }
  Ps5InputAdapter& input() { return input_; }

  void log(const std::string& message) const;
  void notify(const std::string& message) const;
  void request_restart(const std::string& reason) const;

 private:
  Ps5StoragePaths paths_;
  Ps5HostCallbacks callbacks_;
  Ps5AudioOutput audio_out_;
  Ps5AudioInput audio_in_;
  Ps5InputAdapter input_;
};

}  // namespace orbit::ps5
