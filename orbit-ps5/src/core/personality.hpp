#pragma once

#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

enum class TonePreset {
  QuietJarvis,
  TacticalCoop,
  LoreArchivist,
  ConciseCoach,
};

enum class Verbosity {
  Brief,
  Balanced,
  Detailed,
};

struct PersonalityConfig {
  std::string assistant_name = "ORBIT";
  TonePreset tone = TonePreset::QuietJarvis;
  Verbosity verbosity = Verbosity::Brief;
  std::string custom_instructions =
      "Never claim to read live PS5 gameplay frames or DualSense hardware unless a verified platform module provides them.";
};

// Builds a strictly static provider-independent system prompt.
// Phase 2.6C: dynamic personal memories and active-game notes are never injected
// into the system prompt so KV prefix caching (0104-sys-cache-mtmd) stays intact
// and untrusted data cannot spoof instructions. Trailing parameters are retained
// only for source compatibility and are intentionally ignored.
std::string build_system_prompt(const PersonalityConfig& personality,
                                const std::vector<MemoryEntry>& memories = {},
                                const GameProfile* active_game = nullptr,
                                bool include_memories = false,
                                bool include_active_game = false);

}  // namespace orbit
