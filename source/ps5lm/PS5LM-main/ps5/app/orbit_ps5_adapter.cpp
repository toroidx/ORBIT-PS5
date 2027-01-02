// SPDX-License-Identifier: GPL-3.0-or-later
#include "orbit_ps5_adapter.hpp"

#include <utility>

namespace orbit::ps5 {

namespace {

std::string join_path(const std::string& root, const char* leaf) {
  if (root.empty()) return leaf;
  if (root.back() == '/') return root + leaf;
  return root + "/" + leaf;
}

}  // namespace

Ps5StoragePaths Ps5StoragePaths::from_root(const std::string& data_root) {
  Ps5StoragePaths p;
  p.root = data_root;
  p.config_file = join_path(data_root, "orbit_config.json");
  p.memory_file = join_path(data_root, "orbit_memory.json");
  p.game_notes_file = join_path(data_root, "orbit_game_notes.json");
  p.status_file = join_path(data_root, "orbit_runtime_status.txt");
  p.capture_dir = join_path(data_root, "captures");
  p.ingest_token_file = join_path(data_root, "orbit_ingest_token");
  p.remote_token_file = join_path(data_root, "orbit_remote_token");
  return p;
}

std::string Ps5StoragePaths::knowledge_root() const {
  return join_path(root, "knowledge");
}

std::string Ps5StoragePaths::knowledge_inbox_dir() const {
  return join_path(knowledge_root(), "inbox");
}

std::string Ps5StoragePaths::memory_root() const {
  return join_path(root, "memory");
}

void Ps5AudioOutput::set_cue_callback(std::function<void(orbit::CoreState)> cb) {
  std::lock_guard<std::mutex> lock(mutex_);
  cue_cb_ = std::move(cb);
}

bool Ps5AudioOutput::init(std::string& error_out) {
  initialized_ = true;
  error_out = "Raw PCM16 TTS audio output is not verified on PS5 FW 14.42; SFX cues only";
  return false;
}

bool Ps5AudioOutput::play_pcm16_stereo(const std::int16_t* samples,
                                       std::size_t frame_count,
                                       std::uint32_t sample_rate_hz) {
  (void)samples;
  (void)frame_count;
  (void)sample_rate_hz;
  return false;
}

void Ps5AudioOutput::shutdown() {
  std::lock_guard<std::mutex> lock(mutex_);
  cue_cb_ = nullptr;
  initialized_ = false;
}

void Ps5AudioOutput::emit_state_cue(orbit::CoreState state) {
  std::function<void(orbit::CoreState)> cb;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    cb = cue_cb_;
  }
  if (cb) {
    cb(state);
  }
}

bool Ps5AudioInput::init(std::string& error_out) {
  error_out = "DualSense microphone capture is unavailable/unverified on PS5 FW 14.42";
  return false;
}

bool Ps5AudioInput::start_capture(std::string& error_out) {
  error_out = "Microphone capture is not supported in Phase 2.1B";
  return false;
}

void Ps5AudioInput::stop_capture() {}

std::size_t Ps5AudioInput::read_pcm16_mono(std::int16_t* out_samples, std::size_t max_frames) {
  (void)out_samples;
  (void)max_frames;
  return 0;
}

void Ps5AudioInput::shutdown() {}

bool Ps5InputAdapter::init(std::string& error_out) {
  error_out.clear();
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.clear();
  initialized_ = true;
  return true;
}

void Ps5InputAdapter::push_snapshot(const PadInputSnapshot& s) {
  using orbit::platform::InputAction;
  if (!s.connected) return;
  if (s.nav_up) push_action(InputAction::NavUp);
  if (s.nav_down) push_action(InputAction::NavDown);
  if (s.nav_left) push_action(InputAction::NavLeft);
  if (s.nav_right) push_action(InputAction::NavRight);
  if (s.confirm) push_action(InputAction::Confirm);
  if (s.cancel) push_action(InputAction::Cancel);
  if (s.north) push_action(InputAction::ToggleExpandPanel);
  if (s.west) push_action(InputAction::OpenKeyboard);
  if (s.page_prev) push_action(InputAction::SwitchTabPrev);
  if (s.page_next) push_action(InputAction::SwitchTabNext);
}

void Ps5InputAdapter::push_action(orbit::platform::InputAction action) {
  if (action == orbit::platform::InputAction::None) return;
  std::lock_guard<std::mutex> lock(mutex_);
  if (!initialized_) return;
  if (queue_.size() >= kMaxQueuedActions) {
    queue_.pop_front();
  }
  queue_.push_back(action);
}

orbit::platform::InputAction Ps5InputAdapter::poll_action() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (queue_.empty()) return orbit::platform::InputAction::None;
  const auto action = queue_.front();
  queue_.pop_front();
  return action;
}

void Ps5InputAdapter::shutdown() {
  std::lock_guard<std::mutex> lock(mutex_);
  queue_.clear();
  initialized_ = false;
}

void Ps5PlatformBridge::configure(const std::string& data_root, Ps5HostCallbacks callbacks) {
  paths_ = Ps5StoragePaths::from_root(data_root);
  callbacks_ = std::move(callbacks);
  audio_out_.set_cue_callback(callbacks_.play_state_cue);
}

void Ps5PlatformBridge::log(const std::string& message) const {
  if (callbacks_.log) {
    callbacks_.log(message);
  }
}

void Ps5PlatformBridge::notify(const std::string& message) const {
  if (callbacks_.notify) {
    callbacks_.notify(message);
  }
}

void Ps5PlatformBridge::request_restart(const std::string& reason) const {
  if (callbacks_.request_restart) {
    callbacks_.request_restart(reason);
  }
}

}  // namespace orbit::ps5
