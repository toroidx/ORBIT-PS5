#pragma once

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>

#include "providers/inference_provider.hpp"

namespace orbit {

// Deterministic offline companion fallback used when the LAN AI server is unreachable.
// Never pretends to be a neural LLM; reads strictly from persistent memories and game notes.
class OfflineFallbackProvider : public IInferenceProvider {
 public:
  const char* id() const override { return "offline-fallback"; }
  const char* display_name() const override { return "Built-in Offline Engine"; }

  EndpointStatus probe() override {
    EndpointStatus s;
    s.state = EndpointState::Connected;
    s.active_model = "orbit-offline-recall";
    s.message = "Built-in offline recall ready (no network required)";
    return s;
  }

  InferenceResponse complete(const InferenceRequest& request) override {
    InferenceResponse resp;
    resp.provider_id = id();
    resp.model_id = "orbit-offline-recall";
    resp.status = probe();

    std::string query;
    for (auto it = request.messages.rbegin(); it != request.messages.rend(); ++it) {
      if (it->role == MessageRole::User) {
        query = it->content;
        break;
      }
    }
    // Match fallback keywords strictly against the user's own question, not injected reference text.
    const std::string marker = "\n\nUser question:\n";
    const std::size_t qpos = query.rfind(marker);
    if (qpos != std::string::npos) {
      query = query.substr(qpos + marker.size());
    }
    std::transform(query.begin(), query.end(), query.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::ostringstream oss;
    const bool wants_memory =
        (query.find("memory") != std::string::npos || query.find("remember") != std::string::npos);
    const bool wants_game_notes =
        (request.active_game != nullptr &&
         (query.find("checklist") != std::string::npos ||
          query.find("goal") != std::string::npos ||
          query.find("next") != std::string::npos ||
          query.find("loadout") != std::string::npos));

    if (!request.knowledge_references.empty()) {
      oss << "Offline Game Reference Excerpts "
          << "(no local AI model active — raw retrieved passages, not a generated answer):\n";
      for (std::size_t i = 0; i < request.knowledge_references.size(); ++i) {
        const auto& ref = request.knowledge_references[i];
        oss << "\n[" << (i + 1) << "] " << ref.title
            << " — Source: " << ref.source
            << " (" << ref.category << ", spoiler: " << ref.spoiler_level
            << ", id=" << ref.id << ")\n"
            << ref.excerpt << "\n";
      }
      oss << "\nGeneral Offline Fallback: No language model generated this reply.";
      if (wants_memory && (!request.memory_references.empty() || !request.memories.empty())) {
        if (!request.memory_references.empty()) {
          oss << "\nSaved personal memories (" << request.memory_references.size() << "):\n";
          for (const auto& m : request.memory_references) {
            oss << "- (" << m.scope;
            if (!m.game_id.empty()) oss << ": " << m.game_id;
            if (m.pinned) oss << ", pinned";
            oss << ") " << m.text << "\n";
          }
        } else {
          oss << "\nSaved local memories (" << request.memories.size() << "):\n";
          for (const auto& m : request.memories) {
            oss << "- [" << m.category << "] " << m.text << "\n";
          }
        }
      } else if (wants_game_notes) {
        const auto& g = *request.active_game;
        oss << "\nActive game notes — " << g.title << " (" << g.platform << ")\n";
        if (!g.current_goal.empty()) oss << "Goal: " << g.current_goal << "\n";
        if (!g.loadout.empty()) oss << "Loadout: " << g.loadout << "\n";
      }
    } else if (wants_memory) {
      if (!request.memory_references.empty()) {
        oss << "Saved personal memories (" << request.memory_references.size() << "):\n";
        for (const auto& m : request.memory_references) {
          oss << "- (" << m.scope;
          if (!m.game_id.empty()) oss << ": " << m.game_id;
          if (m.pinned) oss << ", pinned";
          oss << ") " << m.text << "\n";
        }
      } else if (request.memories.empty()) {
        oss << "No persistent memories saved yet. Use '/remember <fact>' to store one locally.";
      } else {
        oss << "Stored local memories (" << request.memories.size() << "):\n";
        for (const auto& m : request.memories) {
          oss << "- [" << m.category << "] " << m.text << "\n";
        }
      }
    } else if (wants_game_notes) {
      const auto& g = *request.active_game;
      oss << g.title << " (" << g.platform << ")\n";
      if (!g.current_goal.empty()) oss << "Goal: " << g.current_goal << "\n";
      if (!g.loadout.empty()) oss << "Loadout: " << g.loadout << "\n";
      for (const auto& item : g.checklist) {
        if (!item.done) oss << "- [ ] " << item.label << " (" << item.group << ")\n";
      }
    } else {
      oss << "Offline Engine active (no local AI model reachable). "
          << "I can recall your saved memories, active game goal, loadout, checklist, "
          << "and imported local game reference excerpts offline.";
      if (!request.knowledge_status_note.empty()) {
        oss << "\nGame reference unavailable: " << request.knowledge_status_note;
      }
    }

    resp.text = oss.str();
    resp.ok = true;
    if (request.on_delta) request.on_delta(resp.text);
    return resp;
  }
};

}  // namespace orbit
