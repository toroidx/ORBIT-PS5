#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit::platform {

// Abstract UI snapshot passed to any renderer (host preview, SDL2/ImGui, or libSceVideoOut).
struct UiFrameModel {
  CoreState core_state = CoreState::Idle;
  EndpointState endpoint_state = EndpointState::Disconnected;
  std::string endpoint_label;
  std::string active_model;
  std::string active_game_title;
  bool panel_expanded = false;
  std::vector<ChatMessage> visible_messages;
  std::string status_banner;
};

// Abstract actions mapped from DualSense (libScePad) or desktop keyboard.
enum class InputAction {
  None,
  NavUp,
  NavDown,
  NavLeft,
  NavRight,
  Confirm,
  Cancel,
  ToggleExpandPanel,
  ToggleVoiceInput,
  OpenKeyboard,
  SwitchTabNext,
  SwitchTabPrev,
  Quit,
};

// Dark obsidian + cyan palette constants shared by native renderers.
struct ThemeColors {
  static constexpr std::uint32_t kBackground = 0xFF07090DU;
  static constexpr std::uint32_t kSurface = 0xFF0D1118U;
  static constexpr std::uint32_t kBorder = 0x2494A3B8U;
  static constexpr std::uint32_t kTextPrimary = 0xFFE6EDF5U;
  static constexpr std::uint32_t kTextMuted = 0xFF8A98ACU;
  static constexpr std::uint32_t kAccentCyan = 0xFF22D3EEU;
  static constexpr std::uint32_t kAccentBlue = 0xFF3B82F6U;
};

class IRenderer {
 public:
  virtual ~IRenderer() = default;
  virtual bool init(std::string& error_out) = 0;
  virtual void render(const UiFrameModel& model, float elapsed_seconds) = 0;
  virtual void shutdown() = 0;
};

class IInputController {
 public:
  virtual ~IInputController() = default;
  virtual bool init(std::string& error_out) = 0;
  virtual InputAction poll_action() = 0;
  virtual void shutdown() = 0;
};

// Modular audio output (e.g., libSceAudioOut PCM playback or silent stub).
// Do NOT assume DualSense speaker routing until verified on firmware 14.42.
class IAudioOutput {
 public:
  virtual ~IAudioOutput() = default;
  virtual bool is_supported() const = 0;
  virtual bool init(std::string& error_out) = 0;
  virtual bool play_pcm16_stereo(const std::int16_t* samples,
                                 std::size_t frame_count,
                                 std::uint32_t sample_rate_hz) = 0;
  virtual void shutdown() = 0;
};

// Modular audio input (optional future libSceAudioIn or LAN voice bridge from phone).
// Do NOT assume DualSense built-in microphone access from standalone 14.42 ELF payloads.
class IAudioInput {
 public:
  virtual ~IAudioInput() = default;
  virtual bool is_supported() const = 0;
  virtual bool init(std::string& error_out) = 0;
  virtual bool start_capture(std::string& error_out) = 0;
  virtual void stop_capture() = 0;
  virtual std::size_t read_pcm16_mono(std::int16_t* out_samples, std::size_t max_frames) = 0;
  virtual void shutdown() = 0;
};

}  // namespace orbit::platform
