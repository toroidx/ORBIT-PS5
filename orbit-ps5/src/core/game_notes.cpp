#include "core/game_notes.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#include "core/json_min.hpp"

namespace orbit {

namespace {

json::Value serialize_game(const GameProfile& g) {
  std::vector<json::Value> checklist_arr;
  checklist_arr.reserve(g.checklist.size());
  for (const auto& item : g.checklist) {
    checklist_arr.push_back(json::Value::make_object({
        {"id", json::Value::make_string(item.id)},
        {"label", json::Value::make_string(item.label)},
        {"group", json::Value::make_string(item.group)},
        {"done", json::Value::make_bool(item.done)},
    }));
  }

  std::vector<json::Value> guides_arr;
  guides_arr.reserve(g.guides.size());
  for (const auto& guide : g.guides) {
    guides_arr.push_back(json::Value::make_object({
        {"title", json::Value::make_string(guide.title)},
        {"category", json::Value::make_string(guide.category)},
        {"content", json::Value::make_string(guide.content)},
    }));
  }

  return json::Value::make_object({
      {"id", json::Value::make_string(g.id)},
      {"title", json::Value::make_string(g.title)},
      {"platform", json::Value::make_string(g.platform)},
      {"status", json::Value::make_string(g.status)},
      {"current_goal", json::Value::make_string(g.current_goal)},
      {"loadout", json::Value::make_string(g.loadout)},
      {"notes", json::Value::make_string(g.notes)},
      {"checklist", json::Value::make_array(std::move(checklist_arr))},
      {"guides", json::Value::make_array(std::move(guides_arr))},
  });
}

bool deserialize_game(const json::Value& v, GameProfile& out) {
  if (!v.is_object()) return false;
  const std::string id = v.get_string("id");
  if (id.empty()) return false;

  GameProfile g;
  g.id = id;
  g.title = v.get_string("title");
  g.platform = v.get_string("platform");
  g.status = v.get_string("status", "Playing");
  g.current_goal = v.get_string("current_goal");
  g.loadout = v.get_string("loadout");
  g.notes = v.get_string("notes");

  if (const auto* cl = v.get("checklist"); cl && cl->is_array()) {
    for (const auto& entry : cl->arr_val) {
      if (!entry.is_object()) continue;
      GameChecklistItem item;
      item.id = entry.get_string("id");
      item.label = entry.get_string("label");
      item.group = entry.get_string("group");
      if (const auto* done_v = entry.get("done"); done_v && done_v->is_bool()) {
        item.done = done_v->bool_val;
      }
      if (!item.id.empty() || !item.label.empty()) {
        g.checklist.push_back(std::move(item));
      }
    }
  }

  if (const auto* gd = v.get("guides"); gd && gd->is_array()) {
    for (const auto& entry : gd->arr_val) {
      if (!entry.is_object()) continue;
      GameGuide guide;
      guide.title = entry.get_string("title");
      guide.category = entry.get_string("category");
      guide.content = entry.get_string("content");
      if (!guide.title.empty() || !guide.content.empty()) {
        g.guides.push_back(std::move(guide));
      }
    }
  }

  out = std::move(g);
  return true;
}

}  // namespace

GameProfile* GameNotesManager::find_game_mut(const std::string& id) {
  auto it = std::find_if(games_.begin(), games_.end(),
                         [&](const GameProfile& g) { return g.id == id; });
  return it == games_.end() ? nullptr : &(*it);
}

const GameProfile* GameNotesManager::find_game(const std::string& id) const {
  auto it = std::find_if(games_.begin(), games_.end(),
                         [&](const GameProfile& g) { return g.id == id; });
  return it == games_.end() ? nullptr : &(*it);
}

void GameNotesManager::auto_save_if_bound() const {
  if (storage_path_.empty()) return;
  std::string err;
  save_to_file(storage_path_, err);
}

bool GameNotesManager::open(const std::string& path, std::string& error_out) {
  error_out.clear();
  last_error_.clear();
  if (path.empty()) {
    error_out = "Game notes storage path cannot be empty";
    last_error_ = error_out;
    return false;
  }

  if (!load_from_file(path, error_out)) {
    return false;
  }
  storage_path_ = path;
  return true;
}

bool GameNotesManager::load_from_file(const std::string& path, std::string& error_out) {
  error_out.clear();
  last_error_.clear();

  errno = 0;
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (errno == ENOENT) {
      // Missing file is normal on first run: leave existing in-memory state as-is.
      return true;
    }
    error_out = "Unable to open game notes file: " + path + " (" + std::strerror(errno) + ")";
    last_error_ = error_out;
    return false;
  }

  std::ostringstream ss;
  ss << in.rdbuf();
  const auto parsed = json::parse(ss.str());
  if (!parsed.ok || !parsed.value.is_object()) {
    error_out = "Malformed game notes JSON in " + path + ": " + parsed.error;
    last_error_ = error_out;
    return false;
  }

  const auto* games_val = parsed.value.get("games");
  if (!games_val || !games_val->is_array()) {
    error_out = "Invalid game notes schema in " + path + ": missing 'games' array";
    last_error_ = error_out;
    return false;
  }

  std::vector<GameProfile> loaded_games;
  loaded_games.reserve(games_val->arr_val.size());
  for (const auto& entry : games_val->arr_val) {
    GameProfile g;
    if (!deserialize_game(entry, g)) {
      error_out = "Invalid game entry in " + path + ": expected object with non-empty 'id'";
      last_error_ = error_out;
      return false;
    }
    auto dup = std::find_if(loaded_games.begin(), loaded_games.end(),
                            [&](const GameProfile& existing) { return existing.id == g.id; });
    if (dup != loaded_games.end()) {
      *dup = std::move(g);
    } else {
      loaded_games.push_back(std::move(g));
    }
  }

  std::string loaded_active = parsed.value.get_string("active_game_id");
  if (!loaded_active.empty()) {
    const bool exists = std::any_of(loaded_games.begin(), loaded_games.end(),
                                    [&](const GameProfile& g) { return g.id == loaded_active; });
    if (!exists) loaded_active = loaded_games.empty() ? "" : loaded_games.front().id;
  } else if (!loaded_games.empty()) {
    loaded_active = loaded_games.front().id;
  }

  games_ = std::move(loaded_games);
  active_game_id_ = std::move(loaded_active);
  return true;
}

bool GameNotesManager::save(std::string& error_out) const {
  if (storage_path_.empty()) {
    error_out = "No storage path bound for GameNotesManager";
    last_error_ = error_out;
    return false;
  }
  return save_to_file(storage_path_, error_out);
}

bool GameNotesManager::save_to_file(const std::string& path, std::string& error_out) const {
  error_out.clear();
  last_error_.clear();

  std::vector<json::Value> games_arr;
  games_arr.reserve(games_.size());
  for (const auto& g : games_) {
    games_arr.push_back(serialize_game(g));
  }

  const auto root = json::Value::make_object({
      {"version", json::Value::make_number(1)},
      {"active_game_id", json::Value::make_string(active_game_id_)},
      {"games", json::Value::make_array(std::move(games_arr))},
  });

  const std::string payload = json::stringify(root);
  const std::string tmp_path = path + ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      error_out = "Unable to open temporary game notes file: " + tmp_path;
      last_error_ = error_out;
      return false;
    }
    out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    out.flush();
    if (!out.good()) {
      std::remove(tmp_path.c_str());
      error_out = "Failed writing game notes payload: " + tmp_path;
      last_error_ = error_out;
      return false;
    }
  }

  if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
    error_out = "Failed renaming temporary game notes file into place: " + path +
                " (" + std::strerror(errno) + ")";
    std::remove(tmp_path.c_str());
    last_error_ = error_out;
    return false;
  }

  return true;
}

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
  auto_save_if_bound();
}

bool GameNotesManager::remove_game(const std::string& id) {
  const std::size_t before = games_.size();
  games_.erase(std::remove_if(games_.begin(), games_.end(),
                              [&](const GameProfile& g) { return g.id == id; }),
               games_.end());
  if (active_game_id_ == id) {
    active_game_id_ = games_.empty() ? "" : games_.front().id;
  }
  if (games_.size() != before) {
    auto_save_if_bound();
    return true;
  }
  return false;
}

bool GameNotesManager::set_active_game(const std::string& id) {
  if (!find_game(id)) return false;
  active_game_id_ = id;
  auto_save_if_bound();
  return true;
}

void GameNotesManager::clear_active_game() {
  if (active_game_id_.empty()) return;
  active_game_id_.clear();
  auto_save_if_bound();
}

const GameProfile* GameNotesManager::active_game() const {
  if (active_game_id_.empty()) return nullptr;
  return find_game(active_game_id_);
}

bool GameNotesManager::get_notes(const std::string& game_id, std::string& notes_out) const {
  const GameProfile* g = find_game(game_id);
  if (!g) return false;
  notes_out = g->notes;
  return true;
}

bool GameNotesManager::set_notes(const std::string& game_id, const std::string& notes) {
  GameProfile* g = find_game_mut(game_id);
  if (!g) return false;
  g->notes = notes;
  auto_save_if_bound();
  return true;
}

bool GameNotesManager::append_note(const std::string& game_id, const std::string& note) {
  if (note.empty()) return false;
  GameProfile* g = find_game_mut(game_id);
  if (!g) return false;
  if (!g->notes.empty()) g->notes.push_back('\n');
  g->notes.append(note);
  auto_save_if_bound();
  return true;
}

bool GameNotesManager::clear_notes(const std::string& game_id) {
  GameProfile* g = find_game_mut(game_id);
  if (!g) return false;
  g->notes.clear();
  auto_save_if_bound();
  return true;
}

bool GameNotesManager::toggle_checklist_item(const std::string& game_id,
                                             const std::string& item_id) {
  GameProfile* g = find_game_mut(game_id);
  if (!g) return false;
  auto iit = std::find_if(g->checklist.begin(), g->checklist.end(),
                          [&](const GameChecklistItem& i) { return i.id == item_id; });
  if (iit == g->checklist.end()) return false;
  iit->done = !iit->done;
  auto_save_if_bound();
  return true;
}

bool GameNotesManager::add_checklist_item(const std::string& game_id,
                                          const GameChecklistItem& item) {
  GameProfile* g = find_game_mut(game_id);
  if (!g) return false;
  g->checklist.push_back(item);
  auto_save_if_bound();
  return true;
}

}  // namespace orbit
