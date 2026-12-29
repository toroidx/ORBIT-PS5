#pragma once

#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

class GameNotesManager {
 public:
  // Binds a JSON persistence path and loads existing games/notes if the file exists.
  // Missing file is treated as a fresh empty store (returns true).
  // Malformed JSON returns false with error_out and leaves in-memory state unchanged.
  bool open(const std::string& path, std::string& error_out);
  bool load_from_file(const std::string& path, std::string& error_out);
  bool save(std::string& error_out) const;
  bool save_to_file(const std::string& path, std::string& error_out) const;

  const std::string& storage_path() const { return storage_path_; }
  const std::string& last_error() const { return last_error_; }

  void upsert_game(const GameProfile& profile);
  bool remove_game(const std::string& id);
  bool set_active_game(const std::string& id);
  void clear_active_game();

  const GameProfile* active_game() const;
  const GameProfile* find_game(const std::string& id) const;
  const std::vector<GameProfile>& games() const { return games_; }

  bool get_notes(const std::string& game_id, std::string& notes_out) const;
  bool set_notes(const std::string& game_id, const std::string& notes);
  bool append_note(const std::string& game_id, const std::string& note);
  bool clear_notes(const std::string& game_id);

  bool toggle_checklist_item(const std::string& game_id, const std::string& item_id);
  bool add_checklist_item(const std::string& game_id, const GameChecklistItem& item);

 private:
  std::vector<GameProfile> games_;
  std::string active_game_id_;
  std::string storage_path_;
  mutable std::string last_error_;

  GameProfile* find_game_mut(const std::string& id);
  void auto_save_if_bound() const;
};

}  // namespace orbit
