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

// Builds a provider-independent system prompt combining personality, memories, and active game notes.
std::string build_system_prompt(const PersonalityConfig& personality,
                                const std::vector<MemoryEntry>& memories,
                                const GameProfile* active_game,
                                bool include_memories = true,
                                bool include_active_game = true);

}  // namespace orbit
