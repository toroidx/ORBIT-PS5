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

inline const char* provider_mode_display_label(orbit::ProviderTargetMode mode) {
  return mode == orbit::ProviderTargetMode::RemoteLanHost ? "Android Remote Host" : "Local PS5";
}

inline const char* remote_endpoint_state_label(orbit::EndpointState state) {
  switch (state) {
    case orbit::EndpointState::Disconnected:     return "Disconnected";
    case orbit::EndpointState::Connecting:       return "Connecting";
    case orbit::EndpointState::Connected:        return "Connected";
    case orbit::EndpointState::ModelUnavailable: return "Model unavailable";
    case orbit::EndpointState::AuthFailed:       return "Authentication failed";
    case orbit::EndpointState::Busy:             return "Server busy";
    case orbit::EndpointState::ServerError:      return "Server error";
    case orbit::EndpointState::ClientError:      return "Client error";
  }
  return "Disconnected";
}

// Derives an honest UI status strictly from real llama-server / Android remote host and OrbitApp state.
// Never reports "Ready" or "Connected" when uninitialized, stopped, failed, or without a model.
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
  if (snap.active_provider_mode == orbit::ProviderTargetMode::RemoteLanHost) {
    const std::string ep = !snap.remote_endpoint_label.empty()
                               ? snap.remote_endpoint_label
                               : "not configured";
    if (snap.busy) {
      v.severity = RuntimeSeverity::active;
      v.title = core_state_label(snap.core_state, true);
      v.detail = "Streaming from Android host (" + ep + ")";
      return v;
    }
    if (snap.remote_op_in_flight || snap.remote_endpoint_state == orbit::EndpointState::Connecting) {
      v.severity = RuntimeSeverity::loading;
      v.title = "Connecting";
      v.detail = "Testing Android host (" + ep + ")";
      v.is_loading = true;
      return v;
    }
    if (!snap.remote_enabled) {
      v.severity = RuntimeSeverity::offline;
      v.title = "Disconnected";
      v.detail = "Remote host disabled in Settings -> Connectivity";
      v.is_offline = true;
      return v;
    }
    if (snap.remote_endpoint_state == orbit::EndpointState::Connected) {
      v.severity = RuntimeSeverity::ok;
      v.title = "Connected";
      v.detail = "Android remote host ready at " + ep;
      v.is_ready = true;
      return v;
    }
    if (snap.remote_endpoint_state == orbit::EndpointState::AuthFailed ||
        snap.remote_endpoint_state == orbit::EndpointState::ModelUnavailable ||
        snap.remote_endpoint_state == orbit::EndpointState::Busy ||
        snap.remote_endpoint_state == orbit::EndpointState::ServerError ||
        snap.remote_endpoint_state == orbit::EndpointState::ClientError) {
      v.severity = RuntimeSeverity::error;
      v.title = remote_endpoint_state_label(snap.remote_endpoint_state);
      v.detail = !snap.remote_last_error.empty() ? snap.remote_last_error : snap.remote_status_message;
      v.is_error = true;
      return v;
    }
    if (!snap.last_error.empty()) {
      v.severity = RuntimeSeverity::error;
      v.title = "Remote Error";
      v.detail = snap.last_error;
      v.is_error = true;
      return v;
    }
    v.severity = RuntimeSeverity::offline;
    v.title = "Disconnected";
    v.detail = !snap.remote_status_message.empty()
                   ? snap.remote_status_message
                   : "Test connection in Settings -> Connectivity";
    v.is_offline = true;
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

// ---- Phase 2.6D.4: Native Memory UI cursor & pure formatting helpers ----

enum class MemorySection : int {
  Overview = 0,
  Personal = 1,
  Episodic = 2,
  Diagnostics = 3,
};

enum class PersonalSubTab : int {
  General = 0,
  Game = 1,
};

enum class EpisodicSubTab : int {
  Active = 0,
  Archive = 1,
  Summaries = 2,
};

enum class MemoryDeleteTargetKind : std::uint8_t {
  None = 0,
  GeneralRecord,
  GameRecord,
  EpisodicSummary,
  EpisodicMessage,
  ConversationUnsupported,
};

inline constexpr int kMemorySectionCount = 4;
inline constexpr int kMemorySummaryFilterCount = 10;  // All + 9 EpisodicSummaryCategory values
inline constexpr std::size_t kDefaultMemoryPageSize = 7;

inline const char* memory_section_label(int section) {
  switch (static_cast<MemorySection>(section)) {
    case MemorySection::Overview:    return "Overview";
    case MemorySection::Personal:    return "Personal";
    case MemorySection::Episodic:    return "Episodic";
    case MemorySection::Diagnostics: return "Diagnostics";
  }
  return "Overview";
}

inline const char* personal_subtab_label(int tab) {
  return static_cast<PersonalSubTab>(tab) == PersonalSubTab::Game ? "Game" : "General";
}

inline const char* episodic_subtab_label(int tab) {
  switch (static_cast<EpisodicSubTab>(tab)) {
    case EpisodicSubTab::Active:    return "Active";
    case EpisodicSubTab::Archive:   return "Archive";
    case EpisodicSubTab::Summaries: return "Summaries";
  }
  return "Active";
}

inline const char* summary_category_filter_label(int idx) {
  switch (idx) {
    case 0: return "All";
    case 1: return "General";
    case 2: return "Event";
    case 3: return "Decision";
    case 4: return "Preference";
    case 5: return "Progress";
    case 6: return "Entity";
    case 7: return "Pending Action";
    case 8: return "Plan Change";
    case 9: return "Outcome";
    default: return "All";
  }
}

inline const char* summary_category_filter_key(int idx) {
  switch (idx) {
    case 0: return "";
    case 1: return "general";
    case 2: return "event";
    case 3: return "decision";
    case 4: return "preference";
    case 5: return "progress";
    case 6: return "entity";
    case 7: return "pending_action";
    case 8: return "plan_change";
    case 9: return "outcome";
    default: return "";
  }
}

inline const char* memory_ui_status_label(MemoryUiStatus status) {
  switch (status) {
    case MemoryUiStatus::Loading:            return "Loading";
    case MemoryUiStatus::Loaded:             return "Loaded";
    case MemoryUiStatus::Empty:              return "Empty";
    case MemoryUiStatus::SearchNoResults:    return "No results";
    case MemoryUiStatus::StorageUnavailable: return "Storage unavailable";
    case MemoryUiStatus::CorruptRecord:      return "Corrupt record";
    case MemoryUiStatus::OperationFailed:    return "Operation failed";
    case MemoryUiStatus::OperationSuccess:   return "Updated";
    case MemoryUiStatus::PressureLimited:    return "Pressure limited";
  }
  return "Unavailable";
}

inline std::string format_memory_timestamp_ms(std::int64_t ts_ms) {
  if (ts_ms <= 0) return "Unavailable";
  const std::int64_t total_sec = ts_ms / 1000;
  const std::int64_t days = total_sec / 86400;
  const int sec = static_cast<int>(total_sec % 60);
  const int min = static_cast<int>((total_sec / 60) % 60);
  const int hrs = static_cast<int>((total_sec / 3600) % 24);
  char buf[48];
  if (days >= 365 * 20) {
    // Civil date conversion (Howard Hinnant's Euclidean affine algorithm, UTC).
    std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::uint32_t doe = static_cast<std::uint32_t>(z - era * 146097);
    const std::uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
    const std::uint32_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::uint32_t mp = (5 * doy + 2) / 153;
    const std::uint32_t d = doy - (153 * mp + 2) / 5 + 1;
    const std::uint32_t m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2) ++y;
    std::snprintf(buf, sizeof(buf), "%04lld-%02u-%02u %02d:%02d",
                  static_cast<long long>(y), static_cast<unsigned>(m),
                  static_cast<unsigned>(d), hrs, min);
    return std::string(buf);
  }
  std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hrs, min, sec);
  return std::string(buf);
}

inline std::string format_importance(float importance) {
  const float clamped = importance < 0.0f ? 0.0f : (importance > 1.0f ? 1.0f : importance);
  char buf[24];
  std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(clamped));
  return std::string(buf);
}

inline std::string format_memory_bytes_or_unavailable(std::uint64_t bytes, bool measured) {
  if (!measured) return "Unavailable";
  return format_storage_bytes(bytes);
}

// Pure DualSense navigation, pagination, modal, and stale-delete-guard state
// shared by Dashboard::update_memory() and host unit tests.
struct MemoryUiCursorState {
  int section = 0;            // 0=Overview, 1=Personal, 2=Episodic, 3=Diagnostics
  int personal_tab = 0;       // 0=General, 1=Game
  int episodic_tab = 0;       // 0=Active, 1=Archive, 2=Summaries
  bool in_list = false;       // false = left rail, true = right pane
  int cursor = 0;             // index within current visible page (0..page_count-1)
  std::size_t page_offset = 0;
  std::size_t page_size = kDefaultMemoryPageSize;
  int summary_filter_idx = 0; // 0=All, 1..9=EpisodicSummaryCategory
  std::string search_query;
  bool search_active = false;
  bool detail_open = false;
  bool confirm_delete = false;
  bool op_in_progress = false;

  // Exact bound identity for deletion confirmation (prevents stale-selection deletion).
  MemoryDeleteTargetKind confirm_kind = MemoryDeleteTargetKind::None;
  std::string confirm_target_id;
  orbit::MemoryScope confirm_scope = orbit::MemoryScope::General;
  std::string confirm_game_id;
  std::string confirm_conversation_id;
  std::string confirm_label;

  void reset_pagination() {
    page_offset = 0;
    cursor = 0;
    detail_open = false;
    clear_confirm();
  }

  void clear_confirm() {
    confirm_delete = false;
    confirm_kind = MemoryDeleteTargetKind::None;
    confirm_target_id.clear();
    confirm_scope = orbit::MemoryScope::General;
    confirm_game_id.clear();
    confirm_conversation_id.clear();
    confirm_label.clear();
  }

  void begin_confirm(MemoryDeleteTargetKind kind,
                     const std::string& id,
                     orbit::MemoryScope scope,
                     const std::string& game_id,
                     const std::string& conversation_id,
                     const std::string& label) {
    confirm_delete = true;
    confirm_kind = kind;
    confirm_target_id = id;
    confirm_scope = scope;
    confirm_game_id = game_id;
    confirm_conversation_id = conversation_id;
    confirm_label = label;
  }

  void clamp(int item_count, std::size_t total_count = 0) {
    if (page_size == 0) page_size = kDefaultMemoryPageSize;
    if (section < 0) section = 0;
    if (section >= kMemorySectionCount) section = kMemorySectionCount - 1;
    if (personal_tab < 0 || personal_tab > 1) personal_tab = 0;
    if (episodic_tab < 0 || episodic_tab > 2) episodic_tab = 0;
    if (summary_filter_idx < 0 || summary_filter_idx >= kMemorySummaryFilterCount) {
      summary_filter_idx = 0;
    }
    if (total_count > 0 && page_offset >= total_count) {
      page_offset = ((total_count - 1) / page_size) * page_size;
    } else if (total_count == 0 && item_count == 0) {
      page_offset = 0;
    }
    if (item_count <= 0) {
      cursor = 0;
      detail_open = false;
      if (!confirm_delete || confirm_kind != MemoryDeleteTargetKind::ConversationUnsupported) {
        clear_confirm();
      }
    } else {
      if (cursor < 0) cursor = 0;
      if (cursor >= item_count) cursor = item_count - 1;
    }
  }

  static int first_visible(int idx, int total, int visible_rows) {
    if (visible_rows <= 0 || total <= visible_rows) return 0;
    const int ideal = idx - visible_rows / 2;
    if (ideal < 0) return 0;
    const int max_first = total - visible_rows;
    return ideal > max_first ? max_first : ideal;
  }

  void set_section(int next_section) {
    const int clamped = next_section < 0 ? 0
                      : (next_section >= kMemorySectionCount ? kMemorySectionCount - 1 : next_section);
    if (clamped != section) {
      section = clamped;
      reset_pagination();
    }
  }

  bool cycle_subtab(int delta) {
    if (confirm_delete || detail_open || op_in_progress || delta == 0) return false;
    if (section == static_cast<int>(MemorySection::Personal)) {
      const int next = (personal_tab + (delta > 0 ? 1 : 1)) % 2;
      if (next != personal_tab) {
        personal_tab = next;
        reset_pagination();
        return true;
      }
    } else if (section == static_cast<int>(MemorySection::Episodic)) {
      const int next = (episodic_tab + (delta > 0 ? 1 : 2)) % 3;
      if (next != episodic_tab) {
        episodic_tab = next;
        reset_pagination();
        return true;
      }
    }
    return false;
  }

  bool cycle_summary_filter(int delta) {
    if (confirm_delete || op_in_progress || delta == 0) return false;
    if (section != static_cast<int>(MemorySection::Episodic) ||
        episodic_tab != static_cast<int>(EpisodicSubTab::Summaries)) {
      return false;
    }
    const int step = delta > 0 ? 1 : (kMemorySummaryFilterCount - 1);
    summary_filter_idx = (summary_filter_idx + step) % kMemorySummaryFilterCount;
    reset_pagination();
    return true;
  }

  bool next_page(std::size_t total_count) {
    if (confirm_delete || detail_open || op_in_progress || page_size == 0) return false;
    if (page_offset + page_size < total_count) {
      page_offset += page_size;
      cursor = 0;
      clear_confirm();
      return true;
    }
    return false;
  }

  bool prev_page() {
    if (confirm_delete || detail_open || op_in_progress || page_size == 0) return false;
    if (page_offset > 0) {
      page_offset = page_offset >= page_size ? (page_offset - page_size) : 0;
      cursor = 0;
      clear_confirm();
      return true;
    }
    return false;
  }

  void move_up(int item_count) {
    if (confirm_delete || detail_open || op_in_progress) return;
    if (!in_list) {
      if (section > 0) set_section(section - 1);
      return;
    }
    if (item_count > 0 && cursor > 0) --cursor;
  }

  void move_down(int item_count) {
    if (confirm_delete || detail_open || op_in_progress) return;
    if (!in_list) {
      if (section + 1 < kMemorySectionCount) set_section(section + 1);
      return;
    }
    if (cursor + 1 < item_count) ++cursor;
  }

  // Returns true if Circle consumed the press (closed modal/detail/search/list).
  bool go_back() {
    if (confirm_delete) { clear_confirm(); return true; }
    if (detail_open) { detail_open = false; return true; }
    if (search_active) { search_active = false; search_query.clear(); reset_pagination(); return true; }
    if (in_list) { in_list = false; return true; }
    return false;
  }

  bool matches_confirm(MemoryDeleteTargetKind kind,
                       const std::string& id,
                       orbit::MemoryScope scope,
                       const std::string& game_id,
                       const std::string& conversation_id) const {
    return confirm_delete && confirm_kind == kind && confirm_target_id == id &&
           confirm_scope == scope && confirm_game_id == game_id &&
           confirm_conversation_id == conversation_id;
  }
};

// ---- Phase 2.6E: 4-tab navigation, Circle UX, sound policy, keyboard seam ----

enum class PrimaryTab : int {
  Home = 0,
  Chat = 1,
  Models = 2,
  Settings = 3,
};

constexpr int kPrimaryTabCount = 4;

inline const char* primary_tab_label(int tab) {
  switch (static_cast<PrimaryTab>(tab)) {
    case PrimaryTab::Home:     return "Home";
    case PrimaryTab::Chat:     return "Chat";
    case PrimaryTab::Models:   return "Models";
    case PrimaryTab::Settings: return "Settings";
    default:                   return "Home";
  }
}

enum class ChatSubView : int {
  Conversation = 0,
  Memory = 1,
};

enum class ModelsSection : int {
  Local = 0,
  Suggested = 1,
  Search = 2,
  Downloads = 3,
  GameLibrary = 4,
};

constexpr int kModelsSectionCount = 5;

enum class SettingsCategoryId : int {
  General = 0,
  Observation = 1,
  Model = 2,
  Storage = 3,
  Connectivity = 4,
  Advanced = 5,
};

constexpr int kSettingsCategoryCount = 6;

inline const char* settings_category_label(int idx) {
  switch (static_cast<SettingsCategoryId>(idx)) {
    case SettingsCategoryId::General:      return "General";
    case SettingsCategoryId::Observation:  return "Observation";
    case SettingsCategoryId::Model:        return "Model";
    case SettingsCategoryId::Storage:      return "Storage";
    case SettingsCategoryId::Connectivity: return "Connectivity";
    case SettingsCategoryId::Advanced:     return "Advanced";
    default:                               return "General";
  }
}

enum class SettingsSubView : int {
  None = 0,
  Diagnostics = 1,
  ConsoleMonitor = 2,
  ApiReference = 3,
};

// Sound policy (Phase 2.6E): interface/navigation sounds are always disabled.
// Only non-navigation event cues (model ready, download complete) may play if
// the user explicitly enables Settings::sounds (OFF by default).
struct SoundPolicy {
  static constexpr bool default_sounds_enabled() { return false; }
  static constexpr bool allow_navigation_cue() { return false; }
  static constexpr bool allow_event_cue(bool user_sounds_enabled) { return user_sounds_enabled; }
};

enum class CircleAction : int {
  None = 0,
  ConsumedByKeyboard = 1,
  BackToParent = 2,
  ArmDoublePress = 3,
  GoHome = 4,
  RequestExit = 5,
};

struct CircleContext {
  int primary_tab = static_cast<int>(PrimaryTab::Home);
  bool keyboard_active = false;
  bool busy = false;
  bool has_nested_context = false;  // modal, dialog, picker, detail, secondary view, or list focus
};

// Deterministic Circle-button back / Home / exit state machine.
// - While keyboard owns input: Circle is ignored (pending state cleared).
// - While busy: Circle is ignored (pending state cleared).
// - Nested screen / modal / detail / list: single press returns BackToParent.
// - Top-level non-Home tab: double press within window returns GoHome.
// - Top-level Home tab: single press is harmless; double press requests exit.
class CircleBackController {
 public:
  static constexpr std::uint64_t kDefaultDoublePressWindowMs = 350;

  explicit CircleBackController(std::uint64_t window_ms = kDefaultDoublePressWindowMs)
      : window_ms_(window_ms > 0 ? window_ms : kDefaultDoublePressWindowMs) {}

  std::uint64_t window_ms() const { return window_ms_; }
  void set_window_ms(std::uint64_t window_ms) {
    window_ms_ = window_ms > 0 ? window_ms : kDefaultDoublePressWindowMs;
  }

  bool has_pending() const { return pending_; }
  int pending_tab() const { return pending_tab_; }

  void clear_pending() {
    pending_ = false;
    pending_tab_ = -1;
    pending_at_ms_ = 0;
  }

  // Expires stale double-press state if the timing window elapsed.
  void tick(std::uint64_t now_ms) {
    if (pending_ && (now_ms < pending_at_ms_ || (now_ms - pending_at_ms_) > window_ms_)) {
      clear_pending();
    }
  }

  CircleAction on_circle_press(const CircleContext& ctx, std::uint64_t now_ms) {
    if (ctx.keyboard_active) {
      clear_pending();
      return CircleAction::ConsumedByKeyboard;
    }
    if (ctx.busy) {
      clear_pending();
      return CircleAction::None;
    }
    if (ctx.has_nested_context) {
      clear_pending();
      return CircleAction::BackToParent;
    }
    const bool within_window = pending_ &&
                               pending_tab_ == ctx.primary_tab &&
                               now_ms >= pending_at_ms_ &&
                               (now_ms - pending_at_ms_) <= window_ms_;
    if (within_window) {
      clear_pending();
      return (ctx.primary_tab == static_cast<int>(PrimaryTab::Home))
                 ? CircleAction::RequestExit
                 : CircleAction::GoHome;
    }
    pending_ = true;
    pending_tab_ = ctx.primary_tab;
    pending_at_ms_ = now_ms;
    return CircleAction::ArmDoublePress;
  }

 private:
  std::uint64_t window_ms_ = kDefaultDoublePressWindowMs;
  bool pending_ = false;
  int pending_tab_ = -1;
  std::uint64_t pending_at_ms_ = 0;
};

// Native PS5 IME keyboard status (Phase 2.6E strict SDK honesty).
// No verified SceIme / SceImeDialog headers or link flags exist in the
// repository workspace (submodules are fetched only in CI), so ORBIT must not
// invent unverified SceIme symbols.
enum class KeyboardBackendStatus : int {
  NativeImeApiUnavailableInWorkspace = 0,
  HostFallbackPrompt = 1,
};

inline bool is_valid_utf8(const std::string& s) {
  std::size_t i = 0;
  const std::size_t n = s.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      ++i;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      if ((c1 & 0xC0) != 0x80 || c < 0xC2) return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80) return false;
      if (c == 0xE0 && c1 < 0xA0) return false;
      if (c == 0xED && c1 >= 0xA0) return false;  // UTF-16 surrogates
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= n) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80) return false;
      if (c == 0xF0 && c1 < 0x90) return false;
      if (c > 0xF4 || (c == 0xF4 && c1 >= 0x90)) return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

inline std::size_t utf8_codepoint_count(const std::string& s) {
  std::size_t count = 0;
  for (unsigned char c : s) {
    if ((c & 0xC0) != 0x80) ++count;
  }
  return count;
}

struct TextValidationResult {
  bool ok = false;
  std::string text;
  std::string error;
};

inline TextValidationResult validate_text_entry(const std::string& raw,
                                                std::size_t max_chars = 400,
                                                bool allow_empty = false,
                                                bool trim = true) {
  TextValidationResult res;
  if (!is_valid_utf8(raw)) {
    res.error = "Invalid UTF-8 text input";
    return res;
  }
  std::string out = raw;
  if (trim) {
    std::size_t start = 0;
    while (start < out.size() &&
           (out[start] == ' ' || out[start] == '\t' || out[start] == '\r' || out[start] == '\n')) {
      ++start;
    }
    std::size_t end = out.size();
    while (end > start &&
           (out[end - 1] == ' ' || out[end - 1] == '\t' || out[end - 1] == '\r' || out[end - 1] == '\n')) {
      --end;
    }
    out = out.substr(start, end - start);
  }
  if (out.empty() && !allow_empty) {
    res.error = "Text cannot be empty";
    return res;
  }
  if (max_chars > 0 && utf8_codepoint_count(out) > max_chars) {
    res.error = "Text exceeds maximum length";
    return res;
  }
  res.ok = true;
  res.text = std::move(out);
  return res;
}

// Single-instance keyboard host state tracking ownership across text prompts.
struct KeyboardHostState {
  bool open = false;
  int target = 0;
  std::size_t max_length = 400;
  bool allow_empty = false;
  KeyboardBackendStatus backend = KeyboardBackendStatus::NativeImeApiUnavailableInWorkspace;

  bool owns_circle_input() const { return open; }

  bool begin(int target_id, std::size_t max_len = 400, bool allow_empty_val = false) {
    if (open) return false;  // Prevent duplicate concurrent keyboard instances.
    open = true;
    target = target_id;
    max_length = max_len;
    allow_empty = allow_empty_val;
    return true;
  }

  TextValidationResult confirm(const std::string& raw) {
    if (!open) {
      return { false, "", "No active text prompt" };
    }
    const TextValidationResult res = validate_text_entry(raw, max_length, allow_empty, true);
    if (res.ok) {
      open = false;
      target = 0;
    }
    return res;
  }

  void cancel() {
    open = false;
    target = 0;
  }
};

// ---- Phase 2.7F: Voice UI & Push-to-Talk pure status helpers ----

enum class VoiceUiTone : std::uint8_t {
  neutral = 0,
  active,
  review,
  warning,
  error,
};

struct VoiceStatusView {
  VoiceUiTone tone = VoiceUiTone::neutral;
  std::string badge;
  std::string detail;
  std::string tts_badge;
  bool is_active = false;
  bool can_start_ptt = false;
  bool can_release_ptt = false;
  bool can_cancel = false;
  bool can_review = false;
  bool can_stop_tts = false;
};

inline bool has_voice_nested_context(const orbit::voice::VoiceUiSnapshot& v) {
  return v.state == orbit::voice::VoiceUiState::Listening ||
         v.state == orbit::voice::VoiceUiState::Processing ||
         v.state == orbit::voice::VoiceUiState::ReviewTranscription ||
         v.state == orbit::voice::VoiceUiState::Speaking;
}

inline VoiceStatusView derive_voice_status(const OrbitUiSnapshot& snap) {
  const auto& v = snap.voice;
  VoiceStatusView out;

  if (!v.voice_output_enabled) {
    out.tts_badge = "TTS: Off";
  } else if (!v.output_supported) {
    out.tts_badge = "TTS: On (Output unavailable)";
  } else if (!v.tts_available) {
    out.tts_badge = "TTS: On (Engine unavailable)";
  } else if (v.state == orbit::voice::VoiceUiState::Speaking) {
    out.tts_badge = "TTS: Speaking";
  } else {
    out.tts_badge = "TTS: Ready";
  }

  switch (v.state) {
    case orbit::voice::VoiceUiState::Listening:
      out.tone = VoiceUiTone::active;
      out.badge = "Listening";
      out.detail = !v.detail_message.empty() ? v.detail_message
                                             : "Listening — release to transcribe";
      out.is_active = true;
      out.can_release_ptt = true;
      out.can_cancel = true;
      return out;
    case orbit::voice::VoiceUiState::Processing:
      out.tone = VoiceUiTone::active;
      out.badge = "Processing";
      out.detail = !v.detail_message.empty() ? v.detail_message : "Transcribing locally...";
      out.is_active = true;
      out.can_cancel = true;
      return out;
    case orbit::voice::VoiceUiState::ReviewTranscription:
      out.tone = VoiceUiTone::review;
      out.badge = "Review transcription";
      out.detail = !v.detail_message.empty()
                       ? v.detail_message
                       : "Review text before sending";
      out.can_review = true;
      out.can_cancel = true;
      return out;
    case orbit::voice::VoiceUiState::Speaking:
      out.tone = VoiceUiTone::active;
      out.badge = "Speaking";
      out.detail = !v.detail_message.empty() ? v.detail_message : "Speaking response...";
      out.is_active = true;
      out.can_cancel = true;
      out.can_stop_tts = true;
      return out;
    case orbit::voice::VoiceUiState::Cancelled:
      out.tone = VoiceUiTone::warning;
      out.badge = "Cancelled";
      out.detail = !v.detail_message.empty() ? v.detail_message : "Voice cancelled";
      out.can_start_ptt = true;
      return out;
    case orbit::voice::VoiceUiState::Unsupported:
      out.tone = VoiceUiTone::warning;
      out.badge = "Unsupported";
      out.detail = !v.detail_message.empty()
                       ? v.detail_message
                       : "PS5 microphone input unsupported (AudioIn unavailable)";
      out.can_start_ptt = true;
      return out;
    case orbit::voice::VoiceUiState::Error:
      out.tone = VoiceUiTone::error;
      out.badge = "Error";
      out.detail = !v.last_error.empty()
                       ? v.last_error
                       : (!v.detail_message.empty() ? v.detail_message : "Voice error");
      out.can_start_ptt = true;
      return out;
    case orbit::voice::VoiceUiState::Idle:
    default:
      out.tone = v.input_supported ? VoiceUiTone::neutral : VoiceUiTone::warning;
      out.badge = "Idle";
      if (!v.input_supported) {
        out.detail = "Mic unsupported on PS5 (AudioIn unavailable)";
      } else if (!v.stt_available) {
        out.detail = "Ready (offline STT engine unavailable)";
      } else if (v.pressure_limited) {
        out.detail = "Ready (reduced buffer under memory pressure)";
      } else {
        out.detail = "Press R2 for Push-to-Talk";
      }
      out.can_start_ptt = true;
      return out;
  }
}

}  // namespace orbit::ps5::ui_state
