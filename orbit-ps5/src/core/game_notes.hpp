#pragma once

#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

class GameNotesManager {
 public:
  void upsert_game(const GameProfile& profile);
  bool remove_game(const std::string& id);
  bool set_active_game(const std::string& id);

  const GameProfile* active_game() const;
  const std::vector<GameProfile>& games() const { return games_; }

  bool toggle_checklist_item(const std::string& game_id, const std::string& item_id);
  bool add_checklist_item(const std::string& game_id, const GameChecklistItem& item);

 private:
  std::vector<GameProfile> games_;
  std::string active_game_id_;
};

}  // namespace orbit
