// Pure C++17/C++20 UI state, theme constants, and honest status derivation
// for the native ORBIT PS5 Dashboard. Kept free of ps5-homebrew-ui headers so
// every helper can be unit-tested on the host without EGL or OpenGL.
//
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

#include "orbit_app.hpp"

namespace orbit::ps5::ui_state {

// ORBIT visual palette: deep obsidian background, subtle slate surfaces,
// electric cyan/blue active accents, and restrained semantic state colors.
constexpr std::uint32_t kOrbitBaseHex    = 0x07090Du;
constexpr std::uint32_t kOrbitSurfaceHex = 0x0D1118u;
constexpr std::uint32_t kOrbitRaisedHex  = 0x151D2Bu;
constexpr std::uint32_t kOrbitHairHex    = 0x222E42u;
constexpr std::uint32_t kOrbitInkHex     = 0xE6EDF5u;
constexpr std::uint32_t kOrbitInk2Hex    = 0x8A98ACu;
constexpr std::uint32_t kOrbitInk3Hex    = 0x5A677Au;
constexpr std::uint32_t kOrbitCyanHex    = 0x22D3EEu;
constexpr std::uint32_t kOrbitBlueHex    = 0x3B82F6u;
constexpr std::uint32_t kOrbitGreenHex   = 0x34D399u;
constexpr std::uint32_t kOrbitAmberHex   = 0xFBBF24u;
constexpr std::uint32_t kOrbitRedHex     = 0xEF4444u;

constexpr const char* kOrbitToneKeys[4] = {
    "quiet_jarvis",
    "tactical_coop",
    "lore_archivist",
    "concise_coach",
};

inline const char* tone_display_label(const std::string& tone_key) {
  if (tone_key == "quiet_jarvis") return "Quiet Jarvis";
  if (tone_key == "tactical_coop") return "Tactical Co-op";
  if (tone_key == "lore_archivist") return "Lore Archivist";
  if (tone_key == "concise_coach") return "Concise Coach";
  return "Quiet Jarvis";
}

inline const char* tone_description(const std::string& tone_key) {
  if (tone_key == "quiet_jarvis") return "Calm, brief, understated companion voice";
  if (tone_key == "tactical_coop") return "Crisp callouts focused on next actions";
  if (tone_key == "lore_archivist") return "Grounded story context and notes";
  if (tone_key == "concise_coach") return "Direct tips without fluff";
  return "Calm, brief, understated companion voice";
}

inline std::string next_tone_key(const std::string& current) {
  for (int i = 0; i < 4; ++i) {
    if (current == kOrbitToneKeys[i]) {
      return kOrbitToneKeys[(i + 1) % 4];
    }
  }
  return kOrbitToneKeys[0];
}

inline const char* core_state_label(orbit::CoreState state, bool busy) {
  if (busy) {
    return state == orbit::CoreState::Speaking ? "Responding" : "Thinking";
  }
  switch (state) {
    case orbit::CoreState::Listening: return "Listening";
    case orbit::CoreState::Thinking:  return "Thinking";
    case orbit::CoreState::Speaking:  return "Responding";
    case orbit::CoreState::Idle:
    default:                          return "Idle";
  }
}

enum class RuntimeSeverity {
  ok,
  active,
  loading,
  offline,
  error,
};

struct RuntimeStatusView {
  RuntimeSeverity severity = RuntimeSeverity::offline;
  std::string title;
  std::string detail;
  bool is_loading = false;
  bool is_error = false;
  bool is_offline = false;
  bool is_ready = false;
};

// Derives an honest UI status strictly from real llama-server and OrbitApp state.
// Never reports "Ready" when uninitialized, stopped, failed, or without a model.
inline RuntimeStatusView derive_runtime_status(bool server_loading,
                                               bool server_failed,
                                               bool server_serving,
                                               bool has_model,
                                               const std::string& model_label,
                                               const std::string& phase,
                                               const OrbitUiSnapshot& snap) {
  RuntimeStatusView v;
  if (!snap.initialized) {
    v.severity = RuntimeSeverity::loading;
    v.title = "Initializing";
    v.detail = snap.status_banner.empty() ? "Starting ORBIT core" : snap.status_banner;
    v.is_loading = true;
    return v;
  }
  if (server_failed) {
    v.severity = RuntimeSeverity::error;
    v.title = "Runtime Error";
    v.detail = !snap.last_error.empty() ? snap.last_error : "Local inference server stopped";
    v.is_error = true;
    return v;
  }
  if (server_loading) {
    v.severity = RuntimeSeverity::loading;
    v.title = "Loading Model";
    v.detail = !phase.empty() ? phase
                              : (!model_label.empty() ? "Preparing " + model_label : "Preparing local runtime");
    v.is_loading = true;
    return v;
  }
  if (!snap.last_error.empty() && !snap.busy) {
    v.severity = RuntimeSeverity::error;
    v.title = "Attention Needed";
    v.detail = snap.last_error;
    v.is_error = true;
    return v;
  }
  if (snap.busy) {
    v.severity = RuntimeSeverity::active;
    v.title = core_state_label(snap.core_state, true);
    v.detail = server_serving ? "Streaming from local model (" + snap.endpoint_label + ")"
                              : "Answering via offline fallback";
    v.is_offline = !server_serving;
    return v;
  }
  if (server_serving && has_model && snap.endpoint_state == orbit::EndpointState::Connected) {
    v.severity = RuntimeSeverity::ok;
    v.title = "Connected";
    v.detail = "Local runtime ready at " + snap.endpoint_label;
    v.is_ready = true;
    return v;
  }
  if (!has_model && !server_serving) {
    v.severity = RuntimeSeverity::offline;
    v.title = "No Model Loaded";
    v.detail = "Offline fallback active; load a model in Models";
    v.is_offline = true;
    return v;
  }
  v.severity = RuntimeSeverity::offline;
  v.title = "Offline Fallback";
  v.detail = !snap.status_banner.empty() ? snap.status_banner : "Waiting for local inference endpoint";
  v.is_offline = true;
  return v;
}

inline std::string format_message_badge(const orbit::ChatMessage& msg) {
  if (msg.role == orbit::MessageRole::User) return "You";
  if (msg.role == orbit::MessageRole::System) return "System";
  if (msg.is_fallback) return "ORBIT  \xC2\xB7  OFFLINE";
  if (!msg.model_id.empty()) return "ORBIT  \xC2\xB7  " + msg.model_id;
  return "ORBIT";
}

inline std::string single_line_preview(const std::string& text, std::size_t max_chars) {
  std::string out;
  out.reserve(text.size() < max_chars ? text.size() : max_chars + 3);
  for (char c : text) {
    const char clean = (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
    if (clean == ' ' && !out.empty() && out.back() == ' ') continue;
    if (out.size() >= max_chars) {
      out += "...";
      break;
    }
    out.push_back(clean);
  }
  return out;
}

struct VisualStatusView {
  std::string badge;
  std::string state_label;
  bool is_active = false;
  bool is_warning = false;
  bool is_error = false;
};

// Formats an epoch millisecond timestamp concisely for the native PS5 UI.
inline std::string format_observation_timestamp(std::int64_t timestamp_ms) {
  if (timestamp_ms <= 0) return "none";
  const std::int64_t total_sec = timestamp_ms / 1000;
  const int sec = static_cast<int>(total_sec % 60);
  const int min = static_cast<int>((total_sec / 60) % 60);
  const int hrs = static_cast<int>((total_sec / 3600) % 24);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hrs, min, sec);
  return std::string(buf);
}

// Derives an honest compact observation indicator strictly from OrbitUiSnapshot.
inline VisualStatusView derive_visual_status(const OrbitUiSnapshot& snap) {
  VisualStatusView v;
  v.state_label = orbit::to_string(snap.observation_state);
  if (snap.observation_memory_limited || snap.visual_pressure_suspended ||
      snap.observation_state == orbit::ObservationState::MemoryLimited) {
    v.badge = "Observe: Low mem";
    v.state_label = "Memory Limited";
    v.is_warning = true;
    return v;
  }
  switch (snap.observation_state) {
    case orbit::ObservationState::Processing:
      v.badge = "Observe: Processing";
      v.is_active = true;
      return v;
    case orbit::ObservationState::Observing:
      v.badge = snap.observation_elevated_pressure ? "Observe: Active (reduced)" : "Observe: Active";
      v.is_active = true;
      v.is_warning = snap.observation_elevated_pressure;
      return v;
    case orbit::ObservationState::Paused:
      v.badge = "Observe: Paused";
      v.is_warning = true;
      return v;
    case orbit::ObservationState::Unavailable:
      v.badge = "Observe: Unavailable";
      v.is_error = true;
      return v;
    case orbit::ObservationState::Disabled:
    default:
      break;
  }
  if (snap.visual_mode == orbit::VisualBufferMode::Disabled) {
    v.badge = "Observe: Off";
    return v;
  }
  if (snap.visual_mode == orbit::VisualBufferMode::Paused) {
    v.badge = "Observe: Paused";
    v.is_warning = true;
    return v;
  }
  if (!snap.server_serving) {
    v.badge = "Observe: No model";
    v.is_warning = true;
    return v;
  }
  if (!snap.vision_model_ready) {
    v.badge = "Observe: Text-only";
    v.is_warning = true;
    return v;
  }
  v.badge = "Observe: Active";
  v.is_active = true;
  return v;
}

struct KnowledgeStatusView {
  std::string badge;
  std::string chat_line;  // Unobtrusive indicator for the Chat page (Phase 2.5F).
  bool has_pack = false;
  bool is_warning = false;
  std::size_t retrieved_refs = 0;
};

// Derives a compact honest status label for active-game offline knowledge retrieval.
inline KnowledgeStatusView derive_knowledge_status(const OrbitUiSnapshot& snap) {
  KnowledgeStatusView v;
  v.retrieved_refs = snap.last_retrieved_refs;
  if (snap.active_game_knowledge_status == "ready") {
    v.has_pack = true;
    if (snap.last_retrieval_skipped) {
      v.badge = "KB: Skipped";
      v.chat_line = !snap.last_retrieval_reason.empty()
                        ? "Knowledge skipped (" + snap.last_retrieval_reason + ")"
                        : "Knowledge retrieval skipped";
      v.is_warning = true;
    } else if (snap.last_retrieved_refs > 0) {
      v.badge = "KB: " + std::to_string(snap.last_retrieved_refs) +
                (snap.last_retrieved_refs == 1 ? " ref" : " refs");
      v.chat_line = std::to_string(snap.last_retrieved_refs) +
                    (snap.last_retrieved_refs == 1 ? " reference retrieved" : " references retrieved");
    } else if (!snap.last_retrieval_reason.empty() &&
               (snap.last_retrieval_reason.find("No relevant") != std::string::npos ||
                snap.last_retrieval_reason.find("no matching") != std::string::npos ||
                snap.last_retrieval_reason.find("No matching") != std::string::npos ||
                snap.last_retrieval_reason == "no_results")) {
      v.badge = "KB: Ready (" + std::to_string(snap.knowledge_entry_count) + ")";
      v.chat_line = "No relevant references found";
    } else {
      v.badge = "KB: Ready (" + std::to_string(snap.knowledge_entry_count) + ")";
      v.chat_line = "Game knowledge available";
    }
    return v;
  }
  if (snap.active_game_knowledge_status == "skipped") {
    v.badge = "KB: Skipped";
    v.chat_line = "Knowledge retrieval skipped";
    v.is_warning = true;
    return v;
  }
  if (snap.active_game_knowledge_status == "unavailable") {
    v.badge = "KB: Unavailable";
    v.chat_line = "Knowledge retrieval unavailable";
    v.is_warning = true;
    return v;
  }
  if (snap.active_game_knowledge_status == "empty") {
    v.badge = "KB: Empty";
    v.chat_line = "Game knowledge pack empty";
    return v;
  }
  v.badge = "KB: None";
  v.chat_line = "";
  return v;
}

// Phase 2.5F spoiler filter display helpers (honest about metadata dependence).
inline const char* spoiler_display_label(orbit::SpoilerLevel level) {
  switch (level) {
    case orbit::SpoilerLevel::None: return "No spoilers";
    case orbit::SpoilerLevel::Mid:  return "Mid-game spoilers";
    case orbit::SpoilerLevel::Late: return "Late-game spoilers";
  }
  return "No spoilers";
}

inline const char* spoiler_description(orbit::SpoilerLevel level) {
  switch (level) {
    case orbit::SpoilerLevel::None:
      return "Early-game only. Depends on pack spoiler metadata; not guaranteed complete";
    case orbit::SpoilerLevel::Mid:
      return "Includes mid-game zones and bosses. Depends on pack spoiler metadata";
    case orbit::SpoilerLevel::Late:
      return "Allows late-game and ending entries supplied by installed packs";
  }
  return "Early-game only. Depends on pack spoiler metadata; not guaranteed complete";
}

inline orbit::SpoilerLevel next_spoiler_level(orbit::SpoilerLevel current) {
  switch (current) {
    case orbit::SpoilerLevel::None: return orbit::SpoilerLevel::Mid;
    case orbit::SpoilerLevel::Mid:  return orbit::SpoilerLevel::Late;
    case orbit::SpoilerLevel::Late: return orbit::SpoilerLevel::None;
  }
  return orbit::SpoilerLevel::None;
}

inline std::string format_storage_bytes(std::uint64_t bytes) {
  char buf[48];
  if (bytes < 1024ull) {
    std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
  } else if (bytes < 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
  } else if (bytes < 1024ull * 1024ull * 1024ull) {
    std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
  } else {
    std::snprintf(buf, sizeof(buf), "%.2f GB",
                  static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
  }
  return std::string(buf);
}

inline const char* index_status_label(const std::string& status) {
  if (status == "ready") return "Indexed";
  if (status == "stale") return "Stale";
  if (status == "unavailable") return "Unavailable";
  return "Not indexed";
}

inline const char* inbox_status_label(InboxPackStatus status) {
  switch (status) {
    case InboxPackStatus::Available:         return "Available";
    case InboxPackStatus::UnsupportedFormat: return "Unsupported format";
    case InboxPackStatus::Valid:             return "Valid pack";
    case InboxPackStatus::Invalid:           return "Invalid pack";
    case InboxPackStatus::DuplicatePack:     return "Duplicate pack";
    case InboxPackStatus::UpdateAvailable:   return "Update available";
  }
  return "Available";
}

inline const char* import_phase_label(KnowledgeImportUiPhase phase) {
  switch (phase) {
    case KnowledgeImportUiPhase::Idle:       return "Idle";
    case KnowledgeImportUiPhase::Validating: return "Validating";
    case KnowledgeImportUiPhase::Importing:  return "Import in progress";
    case KnowledgeImportUiPhase::Cancelling: return "Cancelling";
    case KnowledgeImportUiPhase::Completed:  return "Imported";
    case KnowledgeImportUiPhase::Cancelled:  return "Cancelled";
    case KnowledgeImportUiPhase::Failed:     return "Failed";
  }
  return "Idle";
}

// Pure scrollable cursor/focus state helper shared by Dashboard Game Library and host tests.
struct LibraryCursorState {
  int section = 0;       // 0 = Games, 1 = Inbox
  bool in_list = false;  // false = section rail, true = right list
  int game_cursor = 0;
  int inbox_cursor = 0;
  bool detail_open = false;
  bool confirm_delete = false;
  bool confirm_import = false;
  bool confirm_update = false;

  void clamp(int game_count, int inbox_count) {
    game_cursor = game_count <= 0 ? 0 : (game_cursor < 0 ? 0 : (game_cursor >= game_count ? game_count - 1 : game_cursor));
    inbox_cursor = inbox_count <= 0 ? 0 : (inbox_cursor < 0 ? 0 : (inbox_cursor >= inbox_count ? inbox_count - 1 : inbox_cursor));
    if (game_count <= 0) {
      detail_open = false;
      confirm_delete = false;
    }
    if (inbox_count <= 0) {
      confirm_import = false;
      confirm_update = false;
    }
  }

  static int first_visible(int cursor, int total, int visible_rows) {
    if (visible_rows <= 0 || total <= visible_rows) return 0;
    const int ideal = cursor - visible_rows / 2;
    if (ideal < 0) return 0;
    const int max_first = total - visible_rows;
    return ideal > max_first ? max_first : ideal;
  }

  void move_up(int game_count, int inbox_count) {
    if (confirm_delete || confirm_import || confirm_update || detail_open) return;
    if (!in_list) {
      if (section > 0) --section;
      return;
    }
    if (section == 0 && game_count > 0 && game_cursor > 0) --game_cursor;
    else if (section == 1 && inbox_count > 0 && inbox_cursor > 0) --inbox_cursor;
  }

  void move_down(int game_count, int inbox_count) {
    if (confirm_delete || confirm_import || confirm_update || detail_open) return;
    if (!in_list) {
      if (section < 1) ++section;
      return;
    }
    if (section == 0 && game_cursor + 1 < game_count) ++game_cursor;
    else if (section == 1 && inbox_cursor + 1 < inbox_count) ++inbox_cursor;
  }

  // Returns true if Circle closed an inner modal/view/list, false if already at section rail.
  bool go_back() {
    if (confirm_delete) { confirm_delete = false; return true; }
    if (confirm_import) { confirm_import = false; return true; }
    if (confirm_update) { confirm_update = false; return true; }
    if (detail_open) { detail_open = false; return true; }
    if (in_list) { in_list = false; return true; }
    return false;
  }
};

}  // namespace orbit::ps5::ui_state
