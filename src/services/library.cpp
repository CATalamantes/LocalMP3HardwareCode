#include "library.hpp"
#include <fcntl.h>
#include <fstream>
#include <iomanip>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
namespace cta {
std::string identifier() {
  unsigned char bytes[16];
  if (RAND_bytes(bytes, sizeof bytes) != 1)
    throw Failure("unavailable");
  std::ostringstream s;
  for (auto b : bytes)
    s << std::hex << std::setw(2) << std::setfill('0') << int(b);
  return s.str();
}
std::string sha256(const std::string &bytes) {
  unsigned char digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size(),
         digest);
  std::ostringstream s;
  for (auto b : digest)
    s << std::hex << std::setw(2) << std::setfill('0') << int(b);
  return s.str();
}
std::string read_private(const fs::path &path) {
  struct stat st{};
  if (lstat(path.c_str(), &st) || !S_ISREG(st.st_mode) || (st.st_mode & 0077) ||
      st.st_uid != getuid())
    throw Failure("forbidden");
  std::ifstream f(path);
  return {std::istreambuf_iterator<char>(f), {}};
}
void write_private(const fs::path &path, const std::string &value) {
  auto temp = path.string() + "." + identifier() + ".tmp";
  int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0)
    throw Failure("unavailable");
  size_t offset = 0;
  while (offset < value.size()) {
    auto n = write(fd, value.data() + offset, value.size() - offset);
    if (n <= 0) {
      close(fd);
      unlink(temp.c_str());
      throw Failure("unavailable");
    }
    offset += n;
  }
  if (fsync(fd)) {
    close(fd);
    unlink(temp.c_str());
    throw Failure("unavailable");
  }
  close(fd);
  if (rename(temp.c_str(), path.c_str()))
    throw Failure("unavailable");
}
namespace {
struct Statement {
  sqlite3_stmt *p = nullptr;
  Statement(sqlite3 *db, const std::string &sql, const Json &args) {
    if (!args.is_array())
      throw Failure("invalid_input");
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &p, nullptr) != SQLITE_OK)
      throw Failure("unavailable");
    for (size_t i = 0; i < args.size(); ++i) {
      const auto &v = args[i];
      int result = SQLITE_ERROR;
      if (v.is_null())
        result = sqlite3_bind_null(p, int(i + 1));
      else if (v.is_boolean())
        result = sqlite3_bind_int(p, int(i + 1), v.get<bool>());
      else if (v.is_number_integer())
        result = sqlite3_bind_int64(p, int(i + 1), v.get<int64_t>());
      else if (v.is_string()) {
        auto str = v.get<std::string>();
        result =
            sqlite3_bind_text(p, int(i + 1), str.c_str(), -1, SQLITE_TRANSIENT);
      }
      if (result != SQLITE_OK) {
        sqlite3_finalize(p);
        p = nullptr;
        throw Failure("invalid_input");
      }
    }
  }
  ~Statement() { sqlite3_finalize(p); }
};
// Walk every directory component without following symlinks. The returned fd
// pins the actual parent directory, avoiding canonicalize/open races.
int parent_fd(int root, const fs::path &relative) {
  if (relative.empty() || relative.is_absolute())
    throw Failure("forbidden");
  int fd = dup(root);
  if (fd < 0)
    throw Failure("unavailable");
  for (const auto &component : relative.parent_path()) {
    if (component == ".." || component == "." || component == ".cta-delete") {
      close(fd);
      throw Failure("forbidden");
    }
    int next =
        openat(fd, component.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    close(fd);
    fd = next;
    if (fd < 0)
      throw Failure("forbidden");
  }
  auto name = relative.filename().string();
  if (name.empty() || name == "." || name == "..") {
    close(fd);
    throw Failure("forbidden");
  }
  return fd;
}
} // namespace
void Library::exec(const std::string &sql) {
  if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, nullptr) != SQLITE_OK)
    throw Failure("unavailable");
}
Library::Library(const fs::path &database, const fs::path &root)
    : root_(fs::canonical(root)),
      artwork_directory_(fs::absolute(database).parent_path() / "artwork") {
  root_fd_ = open(root_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (root_fd_ < 0)
    throw Failure("forbidden");
  if (mkdirat(root_fd_, ".cta-delete", 0700) && errno != EEXIST)
    throw Failure("unavailable");
  staging_fd_ =
      openat(root_fd_, ".cta-delete", O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (staging_fd_ < 0)
    throw Failure("forbidden");
  if (sqlite3_open(database.c_str(), &db_) != SQLITE_OK)
    throw Failure("unavailable");
  sqlite3_busy_timeout(db_, 5000);
  exec("PRAGMA foreign_keys=ON; PRAGMA journal_mode=WAL; PRAGMA "
       "synchronous=FULL;");
  auto version = query("PRAGMA user_version")[0]["user_version"].get<int>();
  if (version > 2)
    throw Failure("unsupported");
  if (version == 0) {
    std::ifstream input(CTA_SCHEMA_PATH);
    if (!input)
      input.open("/usr/local/share/cta2000/schema.sql");
    if (!input)
      throw Failure("unavailable");
    std::string schema{std::istreambuf_iterator<char>(input), {}};
    transaction([&] {
      exec(schema);
      exec("PRAGMA user_version=1;");
    });
  }
  if (version < 2)
    transaction([&] {
      exec("CREATE TABLE IF NOT EXISTS SYNC_RECEIPT (operation_id TEXT PRIMARY "
           "KEY NOT NULL, request_hash TEXT NOT NULL, result TEXT NOT NULL)");
      exec("PRAGMA user_version=2");
    });
  recover();
}
Library::~Library() {
  if (db_)
    sqlite3_close(db_);
  if (root_fd_ >= 0)
    close(root_fd_);
  if (staging_fd_ >= 0)
    close(staging_fd_);
}
Json Library::query(const std::string &sql, const Json &args) {
  Statement s(db_, sql, args);
  Json rows = Json::array();
  int rc;
  while ((rc = sqlite3_step(s.p)) == SQLITE_ROW) {
    Json row = Json::object();
    for (int c = 0; c < sqlite3_column_count(s.p); ++c) {
      auto key = sqlite3_column_name(s.p, c);
      switch (sqlite3_column_type(s.p, c)) {
      case SQLITE_NULL:
        row[key] = nullptr;
        break;
      case SQLITE_INTEGER:
        row[key] = sqlite3_column_int64(s.p, c);
        break;
      default:
        row[key] = reinterpret_cast<const char *>(sqlite3_column_text(s.p, c));
      }
    }
    rows.push_back(row);
  }
  if (rc != SQLITE_DONE)
    throw Failure("unavailable");
  return rows;
}
void Library::run(const std::string &sql, const Json &args) {
  Statement s(db_, sql, args);
  if (sqlite3_step(s.p) != SQLITE_DONE)
    throw Failure("unavailable");
}
void Library::transaction(const std::function<void()> &action) {
  exec("BEGIN IMMEDIATE");
  try {
    action();
    exec("COMMIT");
  } catch (...) {
    sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    throw;
  }
}
Json Library::song(const std::string &id) {
  auto rows = query("SELECT * FROM SONG WHERE song_id=?", {id});
  if (rows.empty())
    throw Failure("unavailable");
  return rows[0];
}
fs::path Library::path(const std::string &id) {
  return song(id)["file_path"].get<std::string>();
}
int Library::open_song(const std::string &id) {
  auto relative = path(id).lexically_relative(root_);
  int parent = parent_fd(root_fd_, relative);
  int fd = openat(parent, relative.filename().c_str(), O_RDONLY | O_NOFOLLOW);
  close(parent);
  struct stat st{};
  if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
    if (fd >= 0)
      close(fd);
    throw Failure("unavailable");
  }
  return fd;
}
void Library::scan() {
  transaction([&] {
    for (auto it = fs::recursive_directory_iterator(root_);
         it != fs::recursive_directory_iterator(); ++it) {
      if (it->path().filename() == ".cta-delete") {
        it.disable_recursion_pending();
        continue;
      }
      if (it->is_symlink()) {
        it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file())
        continue;
      auto ext = it->path().extension().string();
      std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
      if (ext != ".mp3" && ext != ".wav")
        continue;
      auto file = it->path().string();
      if (!query("SELECT song_id FROM SONG WHERE file_path=?", {file}).empty())
        continue;
      run("INSERT INTO "
          "SONG(song_id,title,artist_name,duration_ms,audio_format,file_path,"
          "date_added) VALUES(?,?,?,?,?,?,?)",
          {identifier(), it->path().stem().string(), "", 0, ext.substr(1), file,
           now_ms()});
    }
    auto rows = query("SELECT song_id,file_path FROM SONG");
    for (const auto &row : rows) {
      try {
        int fd = open_song(row["song_id"]);
        close(fd);
      } catch (const Failure &) {
        run("DELETE FROM SONG WHERE song_id=?", {row["song_id"]});
      }
    }
    for (const auto &row : query("SELECT playlist_id FROM PLAYLIST"))
      normalize(row["playlist_id"]);
  });
}
void Library::recover() {
  for (const auto &entry : fs::directory_iterator(root_ / ".cta-delete")) {
    auto id = entry.path().filename().string();
    auto rows = query("SELECT file_path FROM SONG WHERE song_id=?", {id});
    if (rows.empty()) {
      if (unlinkat(staging_fd_, id.c_str(), 0))
        throw Failure("unavailable");
    } else {
      auto relative = fs::path(rows[0]["file_path"].get<std::string>())
                          .lexically_relative(root_);
      int fd = parent_fd(root_fd_, relative);
      struct stat st{};
      if (fstatat(fd, relative.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW) ==
          0) {
        close(fd);
        throw Failure("unavailable");
      }
      int rc =
          renameat(staging_fd_, id.c_str(), fd, relative.filename().c_str());
      fsync(fd);
      close(fd);
      if (rc)
        throw Failure("unavailable");
    }
  }
  fsync(staging_fd_);
}
Json Library::snapshot() {
  Json result;
  transaction([&] {
    for (const auto *table :
         {"SONG", "PLAYLIST", "PLAYLIST_ENTRY", "LISTENING_HISTORY"})
      result[table] = query(std::string("SELECT * FROM ") + table);
  });
  for (auto &row : result["SONG"])
    row["file_path"] = "device:///" + row["song_id"].get<std::string>();
  return result;
}
void Library::normalize(const std::string &playlist) {
  auto entries = query("SELECT entry_id FROM PLAYLIST_ENTRY WHERE "
                       "playlist_id=? ORDER BY position,entry_id",
                       {playlist});
  int i = 0;
  for (auto &row : entries)
    run("UPDATE PLAYLIST_ENTRY SET position=? WHERE entry_id=?",
        {i++, row["entry_id"]});
  run("UPDATE PLAYLIST SET updated_at=? WHERE playlist_id=?",
      {now_ms(), playlist});
}
Json Library::remove(const std::string &id) {
  if (id.find_first_not_of("0123456789abcdef") != std::string::npos ||
      id.size() != 32)
    throw Failure("invalid_input");
  auto rows = query("SELECT * FROM SONG WHERE song_id=?", {id});
  if (rows.empty()) {
    if (unlinkat(staging_fd_, id.c_str(), 0) && errno != ENOENT)
      throw Failure("cleanup_pending");
    return {{"accepted", true}};
  }
  auto relative = fs::path(rows[0]["file_path"].get<std::string>())
                      .lexically_relative(root_);
  int fd = parent_fd(root_fd_, relative);
  struct stat st{};
  bool exists =
      fstatat(fd, relative.filename().c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
  if (exists && !S_ISREG(st.st_mode)) {
    close(fd);
    throw Failure("forbidden");
  }
  if (!exists && errno != ENOENT) {
    close(fd);
    throw Failure("unavailable");
  }
  if (exists &&
      renameat(fd, relative.filename().c_str(), staging_fd_, id.c_str())) {
    close(fd);
    throw Failure("unavailable");
  }
  fsync(fd);
  fsync(staging_fd_);
  try {
    transaction([&] {
      auto lists = query(
          "SELECT DISTINCT playlist_id FROM PLAYLIST_ENTRY WHERE song_id=?",
          {id});
      run("DELETE FROM SONG WHERE song_id=?", {id});
      for (const auto &p : lists)
        normalize(p["playlist_id"]);
    });
  } catch (...) {
    if (exists &&
        renameat(staging_fd_, id.c_str(), fd, relative.filename().c_str())) {
      close(fd);
      throw Failure("recovery_required");
    }
    fsync(fd);
    fsync(staging_fd_);
    close(fd);
    throw;
  }
  close(fd);
  if (exists && unlinkat(staging_fd_, id.c_str(), 0))
    throw Failure("cleanup_pending");
  fsync(staging_fd_);
  return {{"accepted", true}};
}
Json Library::mutate(const std::string &op, const Json &p) {
  transaction([&] {
    if (op == "saveSong") {
      auto id = p.at("song_id").get<std::string>();
      song(id);
      for (const auto *key : {"title", "artist_name", "lyrics_text"})
        if (p.contains(key)) {
          if (!p[key].is_string() &&
              !(std::string(key) == "lyrics_text" && p[key].is_null()))
            throw Failure("invalid_input");
          if (std::string(key) == "title" && p[key].get<std::string>().empty())
            throw Failure("invalid_input");
          run(std::string("UPDATE SONG SET ") + key + "=? WHERE song_id=?",
              {p[key], id});
        }
    } else if (op == "savePlaylist") {
      auto id = p.value("playlist_id", identifier());
      auto name = p.at("name").get<std::string>();
      if (name.empty() || name.size() > 512)
        throw Failure("invalid_input");
      run("INSERT INTO PLAYLIST VALUES(?,?,?,?,?) ON CONFLICT(playlist_id) DO "
          "UPDATE SET "
          "name=excluded.name,description=excluded.description,updated_at="
          "excluded.updated_at",
          {id, name, p.value("description", Json(nullptr)), now_ms(),
           now_ms()});
      if (p.contains("entries")) {
        auto entries = p["entries"];
        if (!entries.is_array() || entries.size() > 10000)
          throw Failure("invalid_input");
        run("DELETE FROM PLAYLIST_ENTRY WHERE playlist_id=?", {id});
        int i = 0;
        for (const auto &e : entries)
          run("INSERT INTO PLAYLIST_ENTRY VALUES(?,?,?,?,?)",
              {e.at("entry_id"), id, e.at("song_id"), i++,
               e.value("added_at", now_ms())});
      }
    } else if (op == "deletePlaylist")
      run("DELETE FROM PLAYLIST WHERE playlist_id=?",
          Json::array({p.at("playlist_id")}));
    else
      throw Failure("unsupported");
  });
  return {{"accepted", true}};
}

Json Library::editable(const std::string &kind, const std::string &id) {
  if (kind == "song") {
    auto rows = query("SELECT title,artist_name,lyrics_text,artwork_path FROM "
                      "SONG WHERE song_id=?",
                      {id});
    return rows.empty() ? Json(nullptr) : rows[0];
  }
  if (kind != "playlist")
    throw Failure("invalid_input");
  auto rows =
      query("SELECT name,description FROM PLAYLIST WHERE playlist_id=?", {id});
  if (rows.empty())
    return nullptr;
  rows[0]["entries"] = query("SELECT * FROM PLAYLIST_ENTRY WHERE playlist_id=? "
                             "ORDER BY position,entry_id",
                             {id});
  return rows[0];
}
Json Library::receipt(const Json &p) {
  auto rows = query("SELECT result FROM SYNC_RECEIPT WHERE operation_id=?",
                    Json::array({p.at("operation_id")}));
  return rows.empty()
             ? Json{{"found", false}}
             : Json{{"found", true},
                    {"result",
                     Json::parse(rows[0]["result"].get<std::string>())}};
}
Json Library::sync_apply(const Json &p) {
  Json result;
  transaction([&] {
    auto op = p.at("operation_id").get<std::string>();
    if (op.empty() || op.size() > 128)
      throw Failure("invalid_input");
    auto hash = sha256(p.dump());
    auto prior = query(
        "SELECT request_hash,result FROM SYNC_RECEIPT WHERE operation_id=?",
        {op});
    if (!prior.empty()) {
      if (prior[0]["request_hash"] != hash)
        throw Failure("invalid_input");
      result = Json::parse(prior[0]["result"].get<std::string>());
      return;
    }
    auto kind = p.at("kind").get<std::string>(),
         id = p.at("entity_id").get<std::string>();
    auto current = editable(kind, id);
    if (current != p.at("expected")) {
      result = {{"accepted", false}, {"conflict", true}};
      return;
    }
    auto desired = p.at("desired");
    if (kind == "song") {
      if (current.is_null() || !desired.is_object())
        throw Failure("invalid_input");
      for (const char *key : {"title", "artist_name", "lyrics_text"}) {
        auto value = desired.at(key);
        if ((!value.is_string() &&
             !(std::string(key) == "lyrics_text" && value.is_null())) ||
            (std::string(key) == "title" && value.get<std::string>().empty()))
          throw Failure("invalid_input");
        run(std::string("UPDATE SONG SET ") + key + "=? WHERE song_id=?",
            {value, id});
      }
      if (desired.at("artwork_path") != current.at("artwork_path"))
        throw Failure("invalid_input");
    } else if (desired.is_null()) {
      run("DELETE FROM PLAYLIST WHERE playlist_id=?", {id});
    } else {
      auto name = desired.at("name").get<std::string>();
      auto entries = desired.at("entries");
      if (name.empty() || name.size() > 512 || !entries.is_array() ||
          entries.size() > 10000)
        throw Failure("invalid_input");
      run("INSERT INTO PLAYLIST VALUES(?,?,?,?,?) ON CONFLICT(playlist_id) DO "
          "UPDATE SET "
          "name=excluded.name,description=excluded.description,updated_at="
          "excluded.updated_at",
          {id, name, desired.at("description"), now_ms(), now_ms()});
      run("DELETE FROM PLAYLIST_ENTRY WHERE playlist_id=?", {id});
      int position = 0;
      for (auto entry : entries) {
        song(entry.at("song_id"));
        run("INSERT INTO PLAYLIST_ENTRY VALUES(?,?,?,?,?)",
            {entry.at("entry_id"), id, entry.at("song_id"), position++,
             entry.at("added_at")});
      }
    }
    result = {{"accepted", true}, {"entity", editable(kind, id)}};
    run("INSERT INTO SYNC_RECEIPT VALUES(?,?,?)", {op, hash, result.dump()});
  });
  return result;
}
} // namespace cta
