#include "core/game_notes.hpp"

#include <algorithm>

namespace orbit {

void GameNotesManager::upsert_game(const GameProfile& profile) {
  auto it = std::find_if(games_.begin(), games_.end(),
                         [&](const GameProfile& g) { return g.id == profile.id; });
  if (it != games_.end()) {
    *it = profile;
  } else {
    games_.push_back(profile);
  }
  if (active_game_id_.empty()) {
    active_game_id_ = profile.id;
  }
}

bool GameNotesManager::remove_game(const std::string& id) {
  const std::size_t before = games_.size();
  games_.erase(std::remove_if(games_.begin(), games_.end(),
                              [&](const GameProfile& g) { return g.id == id; }),
               games_.end());
  if (active_game_id_ == id) {
    active_game_id_ = games_.empty() ? "" : games_.front().id;
  }
  return games_.size() != before;
}

bool GameNotesManager::set_active_game(const std::string& id) {
  auto it = std::find_if(games_.begin(), games_.end(),
                         [&](const GameProfile& g) { return g.id == id; });
  if (it == games_.end()) return false;
  active_game_id_ = id;
  return true;
}

const GameProfile* GameNotesManager::active_game() const {
  if (active_game_id_.empty()) return nullptr;
  auto it = std::find_if(games_.begin(), games_.end(),
                         [&](const GameProfile& g) { return g.id == active_game_id_; });
  return it == games_.end() ? nullptr : &(*it);
}

bool GameNotesManager::toggle_checklist_item(const std::string& game_id,
                                             const std::string& item_id) {
  auto git = std::find_if(games_.begin(), games_.end(),
                          [&](const GameProfile& g) { return g.id == game_id; });
  if (git == games_.end()) return false;
  auto iit = std::find_if(git->checklist.begin(), git->checklist.end(),
                          [&](const GameChecklistItem& i) { return i.id == item_id; });
  if (iit == git->checklist.end()) return false;
  iit->done = !iit->done;
  return true;
}

bool GameNotesManager::add_checklist_item(const std::string& game_id,
                                          const GameChecklistItem& item) {
  auto git = std::find_if(games_.begin(), games_.end(),
                          [&](const GameProfile& g) { return g.id == game_id; });
  if (git == games_.end()) return false;
  git->checklist.push_back(item);
  return true;
}

}  // namespace orbit
