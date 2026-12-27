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
    std::transform(query.begin(), query.end(), query.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    std::ostringstream oss;
    if (query.find("memory") != std::string::npos || query.find("remember") != std::string::npos) {
      if (request.memories.empty()) {
        oss << "No persistent memories saved yet. Use '/remember <fact>' to store one locally.";
      } else {
        oss << "Stored local memories (" << request.memories.size() << "):\n";
        for (const auto& m : request.memories) {
          oss << "- [" << m.category << "] " << m.text << "\n";
        }
      }
    } else if (request.active_game != nullptr &&
               (query.find("checklist") != std::string::npos ||
                query.find("goal") != std::string::npos ||
                query.find("next") != std::string::npos ||
                query.find("loadout") != std::string::npos)) {
      const auto& g = *request.active_game;
      oss << g.title << " (" << g.platform << ")\n";
      if (!g.current_goal.empty()) oss << "Goal: " << g.current_goal << "\n";
      if (!g.loadout.empty()) oss << "Loadout: " << g.loadout << "\n";
      for (const auto& item : g.checklist) {
        if (!item.done) oss << "- [ ] " << item.label << " (" << item.group << ")\n";
      }
    } else {
      oss << "Offline Engine active (no LAN LLM reachable). "
          << "I can recall your saved memories, active game goal, loadout, and checklist offline.";
    }

    resp.text = oss.str();
    resp.ok = true;
    if (request.on_delta) request.on_delta(resp.text);
    return resp;
  }
};

}  // namespace orbit
