#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/types.hpp"

namespace orbit {

class IMemoryStore {
 public:
  virtual ~IMemoryStore() = default;

  virtual bool open(std::string& error_out) = 0;
  virtual bool upsert_memory(const MemoryEntry& entry, std::string& error_out) = 0;
  virtual bool remove_memory(const std::string& id, std::string& error_out) = 0;
  virtual std::vector<MemoryEntry> list_memories(std::string& error_out) const = 0;

  virtual bool append_message(const std::string& conversation_id,
                              const ChatMessage& msg,
                              std::string& error_out) = 0;
  virtual std::vector<ChatMessage> load_conversation(const std::string& conversation_id,
                                                     std::string& error_out) const = 0;

  virtual const char* backend_name() const = 0;
};

// Zero-dependency JSON file store with atomic temp-file writes.
// Works on Linux, macOS, and PS5 writable paths without linking SQLite.
class FileMemoryStore : public IMemoryStore {
 public:
  explicit FileMemoryStore(std::string file_path);

  bool open(std::string& error_out) override;
  bool upsert_memory(const MemoryEntry& entry, std::string& error_out) override;
  bool remove_memory(const std::string& id, std::string& error_out) override;
  std::vector<MemoryEntry> list_memories(std::string& error_out) const override;

  bool append_message(const std::string& conversation_id,
                      const ChatMessage& msg,
                      std::string& error_out) override;
  std::vector<ChatMessage> load_conversation(const std::string& conversation_id,
                                             std::string& error_out) const override;

  const char* backend_name() const override { return "json-file"; }

 private:
  std::string file_path_;
  std::vector<MemoryEntry> memories_;
  std::vector<std::pair<std::string, ChatMessage>> messages_;

  bool flush_to_disk(std::string& error_out) const;
};

#ifdef ORBIT_HAVE_SQLITE3
// Parameterized SQLite3 store (used when cross-compiled with libsqlite3.a or host SQLite3).
class SqliteMemoryStore : public IMemoryStore {
 public:
  explicit SqliteMemoryStore(std::string db_path);
  ~SqliteMemoryStore() override;

  bool open(std::string& error_out) override;
  bool upsert_memory(const MemoryEntry& entry, std::string& error_out) override;
  bool remove_memory(const std::string& id, std::string& error_out) override;
  std::vector<MemoryEntry> list_memories(std::string& error_out) const override;

  bool append_message(const std::string& conversation_id,
                      const ChatMessage& msg,
                      std::string& error_out) override;
  std::vector<ChatMessage> load_conversation(const std::string& conversation_id,
                                             std::string& error_out) const override;

  const char* backend_name() const override { return "sqlite3"; }

 private:
  std::string db_path_;
  void* db_ = nullptr;  // sqlite3* held opaquely to keep header dependency-free
};
#endif

}  // namespace orbit
