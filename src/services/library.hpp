#pragma once
#include "models/types.hpp"
#include <functional>
#include <sqlite3.h>
namespace cta {
class Library {
  sqlite3 *db_ = nullptr;
  fs::path root_;
  fs::path artwork_directory_;
  int root_fd_ = -1, staging_fd_ = -1;
  void exec(const std::string &sql);
  void recover();

public:
  Library(const fs::path &database, const fs::path &root);
  ~Library();
  Library(const Library &) = delete;
  Json query(const std::string &sql, const Json &args = Json::array());
  void run(const std::string &sql, const Json &args = Json::array());
  void transaction(const std::function<void()> &action);
  void scan();
  Json snapshot();
  Json song(const std::string &id);
  fs::path path(const std::string &id);
  int open_song(const std::string &id);
  Json remove(const std::string &id);
  Json mutate(const std::string &operation, const Json &payload);
  Json editable(const std::string &kind, const std::string &id);
  Json sync_apply(const Json &payload);
  Json receipt(const Json &payload);
  void normalize(const std::string &playlist);
  const fs::path &artwork_directory() const { return artwork_directory_; }
};
} // namespace cta
