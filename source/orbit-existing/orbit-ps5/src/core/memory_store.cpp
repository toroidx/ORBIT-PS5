#include "core/memory_store.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "core/json_min.hpp"

#ifdef ORBIT_HAVE_SQLITE3
#include <sqlite3.h>
#endif

namespace orbit {

FileMemoryStore::FileMemoryStore(std::string file_path) : file_path_(std::move(file_path)) {}

bool FileMemoryStore::open(std::string& error_out) {
  error_out.clear();
  memories_.clear();
  messages_.clear();

  std::ifstream in(file_path_, std::ios::binary);
  if (!in.is_open()) {
    // First run — start empty; file will be created on first write.
    return true;
  }

  std::ostringstream buffer;
  buffer << in.rdbuf();
  const std::string raw = buffer.str();
  if (raw.empty()) return true;

  const auto parsed = json::parse(raw);
  if (!parsed.ok || !parsed.value.is_object()) {
    error_out = "Corrupt memory store JSON: " + parsed.error;
    return false;
  }

  if (const auto* mem_arr = parsed.value.get("memories"); mem_arr && mem_arr->is_array()) {
    for (const auto& item : mem_arr->arr_val) {
      if (!item.is_object()) continue;
      MemoryEntry m;
      m.id = item.get_string("id");
      m.category = item.get_string("category", "general");
      m.text = item.get_string("text");
      if (const auto* ts = item.get("created_at_ms"); ts && ts->is_number()) {
        m.created_at_ms = static_cast<std::int64_t>(ts->num_val);
      }
      if (const auto* pin = item.get("pinned"); pin && pin->is_bool()) {
        m.pinned = pin->bool_val;
      }
      if (!m.id.empty() && !m.text.empty()) {
        memories_.push_back(std::move(m));
      }
    }
  }

  if (const auto* msg_arr = parsed.value.get("messages"); msg_arr && msg_arr->is_array()) {
    for (const auto& item : msg_arr->arr_val) {
      if (!item.is_object()) continue;
      const std::string conv_id = item.get_string("conversation_id");
      if (conv_id.empty()) continue;
      ChatMessage msg;
      msg.id = item.get_string("id");
      const std::string role_str = item.get_string("role", "user");
      if (role_str == "system") msg.role = MessageRole::System;
      else if (role_str == "assistant") msg.role = MessageRole::Assistant;
      else msg.role = MessageRole::User;
      msg.content = item.get_string("content");
      msg.provider_id = item.get_string("provider_id");
      msg.model_id = item.get_string("model_id");
      msg.fallback_reason = item.get_string("fallback_reason");
      if (const auto* fb = item.get("is_fallback"); fb && fb->is_bool()) {
        msg.is_fallback = fb->bool_val;
      }
      if (const auto* ts = item.get("timestamp_ms"); ts && ts->is_number()) {
        msg.timestamp_ms = static_cast<std::int64_t>(ts->num_val);
      }
      messages_.emplace_back(conv_id, std::move(msg));
    }
  }

  return true;
}

bool FileMemoryStore::flush_to_disk(std::string& error_out) const {
  std::vector<json::Value> mem_arr;
  mem_arr.reserve(memories_.size());
  for (const auto& m : memories_) {
    mem_arr.push_back(json::Value::make_object({
        {"id", json::Value::make_string(m.id)},
        {"category", json::Value::make_string(m.category)},
        {"text", json::Value::make_string(m.text)},
        {"created_at_ms", json::Value::make_number(static_cast<double>(m.created_at_ms))},
        {"pinned", json::Value::make_bool(m.pinned)},
    }));
  }

  std::vector<json::Value> msg_arr;
  msg_arr.reserve(messages_.size());
  for (const auto& pair : messages_) {
    const auto& msg = pair.second;
    msg_arr.push_back(json::Value::make_object({
        {"conversation_id", json::Value::make_string(pair.first)},
        {"id", json::Value::make_string(msg.id)},
        {"role", json::Value::make_string(to_string(msg.role))},
        {"content", json::Value::make_string(msg.content)},
        {"timestamp_ms", json::Value::make_number(static_cast<double>(msg.timestamp_ms))},
        {"provider_id", json::Value::make_string(msg.provider_id)},
        {"model_id", json::Value::make_string(msg.model_id)},
        {"is_fallback", json::Value::make_bool(msg.is_fallback)},
        {"fallback_reason", json::Value::make_string(msg.fallback_reason)},
    }));
  }

  const json::Value root = json::Value::make_object({
      {"version", json::Value::make_number(1)},
      {"memories", json::Value::make_array(std::move(mem_arr))},
      {"messages", json::Value::make_array(std::move(msg_arr))},
  });

  const std::string tmp_path = file_path_ + ".tmp";
  {
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      error_out = "Unable to open temp file for writing: " + tmp_path;
      return false;
    }
    const std::string serialized = json::stringify(root);
    out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
    out.flush();
    if (!out.good()) {
      error_out = "Failed writing memory store file: " + tmp_path;
      return false;
    }
  }

  if (std::rename(tmp_path.c_str(), file_path_.c_str()) != 0) {
    std::remove(tmp_path.c_str());
    error_out = "Failed atomically replacing memory store file: " + file_path_;
    return false;
  }

  error_out.clear();
  return true;
}

bool FileMemoryStore::upsert_memory(const MemoryEntry& entry, std::string& error_out) {
  auto it = std::find_if(memories_.begin(), memories_.end(),
                         [&](const MemoryEntry& m) { return m.id == entry.id; });
  if (it != memories_.end()) {
    *it = entry;
  } else {
    memories_.push_back(entry);
  }
  return flush_to_disk(error_out);
}

bool FileMemoryStore::remove_memory(const std::string& id, std::string& error_out) {
  memories_.erase(std::remove_if(memories_.begin(), memories_.end(),
                                 [&](const MemoryEntry& m) { return m.id == id; }),
                  memories_.end());
  return flush_to_disk(error_out);
}

std::vector<MemoryEntry> FileMemoryStore::list_memories(std::string& error_out) const {
  error_out.clear();
  return memories_;
}

bool FileMemoryStore::append_message(const std::string& conversation_id,
                                     const ChatMessage& msg,
                                     std::string& error_out) {
  messages_.emplace_back(conversation_id, msg);
  return flush_to_disk(error_out);
}

std::vector<ChatMessage> FileMemoryStore::load_conversation(const std::string& conversation_id,
                                                            std::string& error_out) const {
  error_out.clear();
  std::vector<ChatMessage> out;
  for (const auto& pair : messages_) {
    if (pair.first == conversation_id) {
      out.push_back(pair.second);
    }
  }
  return out;
}

#ifdef ORBIT_HAVE_SQLITE3

SqliteMemoryStore::SqliteMemoryStore(std::string db_path) : db_path_(std::move(db_path)) {}

SqliteMemoryStore::~SqliteMemoryStore() {
  if (db_ != nullptr) {
    sqlite3_close(static_cast<sqlite3*>(db_));
    db_ = nullptr;
  }
}

bool SqliteMemoryStore::open(std::string& error_out) {
  sqlite3* handle = nullptr;
  if (sqlite3_open(db_path_.c_str(), &handle) != SQLITE_OK) {
    error_out = handle ? sqlite3_errmsg(handle) : "sqlite3_open failed";
    if (handle) sqlite3_close(handle);
    return false;
  }
  db_ = handle;

  const char* schema_sql =
      "CREATE TABLE IF NOT EXISTS memories ("
      "  id TEXT PRIMARY KEY,"
      "  category TEXT NOT NULL,"
      "  text TEXT NOT NULL,"
      "  created_at_ms INTEGER NOT NULL,"
      "  pinned INTEGER NOT NULL DEFAULT 0"
      ");"
      "CREATE TABLE IF NOT EXISTS messages ("
      "  seq INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  conversation_id TEXT NOT NULL,"
      "  id TEXT NOT NULL,"
      "  role TEXT NOT NULL,"
      "  content TEXT NOT NULL,"
      "  timestamp_ms INTEGER NOT NULL,"
      "  provider_id TEXT,"
      "  model_id TEXT,"
      "  is_fallback INTEGER NOT NULL DEFAULT 0,"
      "  fallback_reason TEXT"
      ");"
      "CREATE INDEX IF NOT EXISTS idx_messages_conv ON messages(conversation_id, seq);";

  char* errmsg = nullptr;
  if (sqlite3_exec(handle, schema_sql, nullptr, nullptr, &errmsg) != SQLITE_OK) {
    error_out = errmsg ? errmsg : "Failed creating SQLite schema";
    sqlite3_free(errmsg);
    return false;
  }
  error_out.clear();
  return true;
}

bool SqliteMemoryStore::upsert_memory(const MemoryEntry& entry, std::string& error_out) {
  auto* handle = static_cast<sqlite3*>(db_);
  const char* sql =
      "INSERT INTO memories (id, category, text, created_at_ms, pinned) "
      "VALUES (?1, ?2, ?3, ?4, ?5) "
      "ON CONFLICT(id) DO UPDATE SET category=excluded.category, text=excluded.text, "
      "created_at_ms=excluded.created_at_ms, pinned=excluded.pinned;";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(handle, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  sqlite3_bind_text(stmt, 1, entry.id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, entry.category.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, entry.text.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 4, entry.created_at_ms);
  sqlite3_bind_int(stmt, 5, entry.pinned ? 1 : 0);

  const int rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  error_out.clear();
  return true;
}

bool SqliteMemoryStore::remove_memory(const std::string& id, std::string& error_out) {
  auto* handle = static_cast<sqlite3*>(db_);
  const char* sql = "DELETE FROM memories WHERE id = ?1;";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(handle, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  sqlite3_bind_text(stmt, 1, id.c_str(), -1, SQLITE_TRANSIENT);
  const int rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  error_out.clear();
  return true;
}

std::vector<MemoryEntry> SqliteMemoryStore::list_memories(std::string& error_out) const {
  std::vector<MemoryEntry> out;
  auto* handle = static_cast<sqlite3*>(db_);
  const char* sql =
      "SELECT id, category, text, created_at_ms, pinned "
      "FROM memories ORDER BY pinned DESC, created_at_ms DESC;";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(handle, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    error_out = sqlite3_errmsg(handle);
    return out;
  }
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    MemoryEntry m;
    const auto* id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    const auto* cat = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
    const auto* txt = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
    m.id = id ? id : "";
    m.category = cat ? cat : "general";
    m.text = txt ? txt : "";
    m.created_at_ms = sqlite3_column_int64(stmt, 3);
    m.pinned = sqlite3_column_int(stmt, 4) != 0;
    out.push_back(std::move(m));
  }
  sqlite3_finalize(stmt);
  error_out.clear();
  return out;
}

bool SqliteMemoryStore::append_message(const std::string& conversation_id,
                                       const ChatMessage& msg,
                                       std::string& error_out) {
  auto* handle = static_cast<sqlite3*>(db_);
  const char* sql =
      "INSERT INTO messages (conversation_id, id, role, content, timestamp_ms, provider_id, model_id, is_fallback, fallback_reason) "
      "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9);";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(handle, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  sqlite3_bind_text(stmt, 1, conversation_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 2, msg.id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 3, to_string(msg.role), -1, SQLITE_STATIC);
  sqlite3_bind_text(stmt, 4, msg.content.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(stmt, 5, msg.timestamp_ms);
  sqlite3_bind_text(stmt, 6, msg.provider_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_text(stmt, 7, msg.model_id.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int(stmt, 8, msg.is_fallback ? 1 : 0);
  sqlite3_bind_text(stmt, 9, msg.fallback_reason.c_str(), -1, SQLITE_TRANSIENT);

  const int rc = sqlite3_step(stmt);
  sqlite3_finalize(stmt);
  if (rc != SQLITE_DONE) {
    error_out = sqlite3_errmsg(handle);
    return false;
  }
  error_out.clear();
  return true;
}

std::vector<ChatMessage> SqliteMemoryStore::load_conversation(const std::string& conversation_id,
                                                              std::string& error_out) const {
  std::vector<ChatMessage> out;
  auto* handle = static_cast<sqlite3*>(db_);
  const char* sql =
      "SELECT id, role, content, timestamp_ms, provider_id, model_id, is_fallback, fallback_reason "
      "FROM messages WHERE conversation_id = ?1 ORDER BY seq ASC;";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(handle, sql, -1, &stmt, nullptr) != SQLITE_OK) {
    error_out = sqlite3_errmsg(handle);
    return out;
  }
  sqlite3_bind_text(stmt, 1, conversation_id.c_str(), -1, SQLITE_TRANSIENT);
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    ChatMessage msg;
    const auto* id = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
    const auto* role = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
    const auto* content = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2));
    const auto* prov = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 4));
    const auto* model = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 5));
    const auto* reason = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 7));

    msg.id = id ? id : "";
    const std::string role_str = role ? role : "user";
    if (role_str == "system") msg.role = MessageRole::System;
    else if (role_str == "assistant") msg.role = MessageRole::Assistant;
    else msg.role = MessageRole::User;
    msg.content = content ? content : "";
    msg.timestamp_ms = sqlite3_column_int64(stmt, 3);
    msg.provider_id = prov ? prov : "";
    msg.model_id = model ? model : "";
    msg.is_fallback = sqlite3_column_int(stmt, 6) != 0;
    msg.fallback_reason = reason ? reason : "";
    out.push_back(std::move(msg));
  }
  sqlite3_finalize(stmt);
  error_out.clear();
  return out;
}

#endif  // ORBIT_HAVE_SQLITE3

}  // namespace orbit
