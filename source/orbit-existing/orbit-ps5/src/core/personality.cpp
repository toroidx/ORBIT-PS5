#include "core/personality.hpp"

#include <algorithm>
#include <sstream>

namespace orbit {

namespace {

const char* tone_instruction(TonePreset tone) {
  switch (tone) {
    case TonePreset::QuietJarvis:
      return "Speak with calm precision and quiet composure, like a subtle personal chief-of-staff inspired by JARVIS. Stay grounded and never theatrical.";
    case TonePreset::TacticalCoop:
      return "Focus on crisp tactical guidance: boss phases, resource discipline, positioning, and loadout tradeoffs.";
    case TonePreset::LoreArchivist:
      return "Act as a spoiler-safe lore archivist. Connect story threads and item descriptions clearly without spoiling future chapters unless asked.";
    case TonePreset::ConciseCoach:
      return "Give the shortest accurate answer possible. Lead with the exact step, rule, or target first.";
  }
  return "";
}

const char* verbosity_instruction(Verbosity v) {
  switch (v) {
    case Verbosity::Brief:
      return "Keep answers tight and scannable (typically 1-4 sentences or short bullet points).";
    case Verbosity::Balanced:
      return "Balance brevity with clarity. Avoid filler phrases.";
    case Verbosity::Detailed:
      return "Provide thorough, structured guidance with clear steps when helpful.";
  }
  return "";
}

}  // namespace

std::string build_system_prompt(const PersonalityConfig& personality,
                                const std::vector<MemoryEntry>& memories,
                                const GameProfile* active_game,
                                bool include_memories,
                                bool include_active_game) {
  const std::string name =
      personality.assistant_name.empty() ? "ORBIT" : personality.assistant_name;

  std::ostringstream oss;
  oss << "You are " << name << ", a quiet, personal offline-first AI gaming companion.\n\n";
  oss << tone_instruction(personality.tone) << "\n";
  oss << verbosity_instruction(personality.verbosity) << "\n";

  if (!personality.custom_instructions.empty()) {
    oss << "\nAdditional user instructions:\n" << personality.custom_instructions << "\n";
  }

  if (include_memories && !memories.empty()) {
    std::vector<MemoryEntry> sorted = memories;
    std::stable_sort(sorted.begin(), sorted.end(), [](const MemoryEntry& a, const MemoryEntry& b) {
      return a.pinned && !b.pinned;
    });
    const std::size_t limit = std::min<std::size_t>(sorted.size(), 18);
    oss << "\nSaved persistent memories:\n";
    for (std::size_t i = 0; i < limit; ++i) {
      oss << "- [" << sorted[i].category << "] " << sorted[i].text << "\n";
    }
  }

  if (include_active_game && active_game != nullptr) {
    oss << "\nActive game context:\n";
    oss << "Title: " << active_game->title << " (" << active_game->platform
        << ", " << active_game->status << ")\n";
    if (!active_game->current_goal.empty()) {
      oss << "Current goal: " << active_game->current_goal << "\n";
    }
    if (!active_game->loadout.empty()) {
      oss << "Loadout: " << active_game->loadout << "\n";
    }
    if (!active_game->notes.empty()) {
      oss << "Notes: " << active_game->notes << "\n";
    }
    int open_count = 0;
    for (const auto& item : active_game->checklist) {
      if (!item.done) {
        if (open_count == 0) oss << "Open checklist items:\n";
        if (open_count < 10) {
          oss << "- [ ] " << item.label << " (" << item.group << ")\n";
        }
        ++open_count;
      }
    }
  }

  return oss.str();
}

}  // namespace orbit
