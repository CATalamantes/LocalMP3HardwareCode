#include "device.hpp"
#include "platform/linux.hpp"
#include <algorithm>

#include <unistd.h>
namespace cta {
Device::Device(Library &l, AudioEngine &a, std::string id, LinuxPlatform *p)
    : library_(l), audio_(a), platform_(p), id_(std::move(id)) {
  try {
    artwork_ = std::make_unique<Artwork>(
        library_.artwork_directory(),
        [this](const std::string &song) {
          std::lock_guard guard(mutex_);
          return library_.song(song);
        },
        [this](const std::string &id, const Json &expected,
               const Json &reference) {
          std::lock_guard guard(mutex_);
          Json song;
          library_.transaction([&] {
            song = library_.song(id);
            if (song["artwork_path"] != expected)
              throw Failure("invalid_input");
            library_.run("UPDATE SONG SET artwork_path=? WHERE song_id=?",
                         {reference, id});
            song["artwork_path"] = reference;
          });
          song["file_path"] = "device:///" + id;
          return song;
        },
        [this](const std::string &reference) {
          std::lock_guard guard(mutex_);
          return !library_
                      .query("SELECT song_id FROM SONG WHERE artwork_path=? "
                             "LIMIT 1",
                             {reference})
                      .empty();
        });
  } catch (const std::exception &) {
    // An unavailable artwork directory must not prevent existing audio use.
    // Artwork capabilities stay absent until storage is repaired and restarted.
  }
}
Json Device::capabilities(bool ble) {
  Json names = {"revokeTrust", "status",   "capabilities", "playbackState",
                "play",        "pause",    "resume",       "stop",
                "next",        "previous", "seek",         "setVolume"};
  if (!ble)
    for (const char *n :
         {"library", "scanLibrary", "setQueue", "selectQueue", "queueInsert",
          "queueRemove", "queueMove", "removeFile", "saveSong", "savePlaylist",
          "deletePlaylist"})
      names.push_back(n);
  if (!ble && artwork_)
    for (const char *n : {"artworkBegin", "artworkChunk", "artworkCommit",
                          "artworkAbort", "artworkRead", "artworkRemove"})
      names.push_back(n);
  if (platform_)
    for (const char *n :
         {"wifiScan", "wifiSaved", "wifiStatus", "wifiConnect", "wifiForget",
          "wifiConfirm", "audioScan", "audioDevices", "audioPair",
          "audioConnect", "audioDisconnect", "audioSelect"})
      names.push_back(n);
  return {{"operations", names}};
}
Json Device::playback(bool compact) {
  auto state = audio_.snapshot();
  state["song_id"] = index_ < 0 ? Json(nullptr) : queue_[index_]["song_id"];
  state["queue"] =
      compact && index_ >= 0 ? Json::array({queue_[index_]}) : queue_;
  state["queue_count"] = queue_.size();
  state["queue_read_only"] = compact;
  state["queue_truncated"] = compact && queue_.size() > 1;
  if (index_ >= 0) {
    auto rows = library_.query("SELECT * FROM SONG WHERE song_id=?",
                               Json::array({queue_[index_]["song_id"]}));
    if (!rows.empty()) {
      auto current = rows[0];
      current["file_path"] =
          "device:///" + current["song_id"].get<std::string>();
      current["lyrics_text"] = nullptr;
      if (compact) current["artwork_path"] = nullptr;
      state["current_song"] = current;
    }
  }

  state["queue_index"] =
      index_ < 0 ? Json(nullptr) : Json(compact ? 0 : index_);
  state["queue_revision"] = revision_;
  state["state_sequence"] = ++state_sequence_;
  return state;
}
void Device::select(int index, bool play) {
  if (index < 0 || index >= int(queue_.size()))
    throw Failure("invalid_input");
  auto id = queue_[index]["song_id"].get<std::string>();
  int fd = library_.open_song(id);
  index_ = index;
  audio_.load(fd, play);
}
Json Device::dispatch(const std::string &op, const Json &p, bool ble) {
  auto available = capabilities(ble)["operations"];
  if (std::find(available.begin(), available.end(), op) == available.end())
    throw Failure("unsupported");
  if (op == "status")
    return {{"device_id", id_},
            {"firmware_version", "0.1.0"},
            {"capabilities", capabilities(ble)}};
  if (op == "capabilities")
    return capabilities(ble);
  if (op == "playbackState")
    return playback(ble);
  if (op == "library")
    return library_.snapshot();
  if (op == "scanLibrary") {
    library_.scan();
    return library_.snapshot();
  }
  if (op == "setQueue") {
    auto ids = p.at("song_ids");
    auto selected = p.value("index", 0);
    if (!ids.is_array() || ids.size() > 10000 || selected < 0 ||
        (!ids.empty() && selected >= int(ids.size())))
      throw Failure("invalid_input");
    Json replacement = Json::array();
    for (const auto &id : ids) {
      library_.song(id);
      replacement.push_back({{"song_id", id},
                             {"occurrence_id", identifier()},
                             {"manual", false}});
    }
    audio_.state("stop");
    queue_ = replacement;
    index_ = -1;
    ++revision_;
    if (!queue_.empty())
      select(selected, p.value("play", false));
    return playback();
  }
  if (op == "selectQueue") {
    int target = -1;
    if (p.contains("occurrence_id")) {
      if (p.at("revision") != revision_)
        throw Failure("invalid_input");
      for (int i = 0; i < int(queue_.size()); ++i)
        if (queue_[i]["occurrence_id"] == p.at("occurrence_id"))
          target = i;
      if (target <= index_)
        throw Failure("invalid_input");
    } else {
      target = p.at("index");
    }
    select(target,
           p.value("play", audio_.snapshot()["phase"] == "playing"));
    return playback();
  }
  if (op == "play") {
    if (p.contains("song_id")) {
      auto id = p.at("song_id");
      library_.song(id);
      queue_ = Json::array({{{"song_id", id},
                             {"occurrence_id", identifier()},
                             {"manual", false}}});
      ++revision_;
      select(0, true);
    } else if (index_ >= 0) {
      auto phase = audio_.snapshot()["phase"];
      if (phase == "idle" || phase == "completed" || phase == "error")
        select(index_, true);
      else
        audio_.state("resume");
    } else
      throw Failure("invalid_input");
  } else if (op == "pause" || op == "resume" || op == "stop")
    audio_.state(op);
  else if (op == "next" || op == "previous") {
    if (queue_.empty())
      throw Failure("invalid_input");
    bool play = audio_.snapshot()["phase"] == "playing";
    int target = (index_ + (op == "next" ? 1 : -1) + int(queue_.size())) %
                 int(queue_.size());
    select(target, play);
  } else if (op == "seek")
    audio_.seek(p.at("position_ms"));
  else if (op == "setVolume")
    audio_.volume(p.at("volume"));
  else if (op == "queueInsert") {
    auto id = p.at("song_id");
    library_.song(id);
    int target = index_ + 1;
    if (!p.value("next", false))
      target = int(queue_.size());
    queue_.insert(
        queue_.begin() + target,
        Json{{"song_id", id}, {"occurrence_id", identifier()}, {"manual", true}});
    ++revision_;
    if (index_ < 0)
      select(0, false);
    return playback();
  } else if (op == "queueRemove" || op == "queueMove") {
    if (p.at("revision") != revision_)
      throw Failure("invalid_input");
    int old = -1;
    for (int i = 0; i < int(queue_.size()); ++i)
      if (queue_[i]["occurrence_id"] == p.at("occurrence_id"))
        old = i;
    if (old <= index_)
      throw Failure("invalid_input");
    int target = p.value("index", old);
    if (target <= index_ || target >= int(queue_.size()))
      throw Failure("invalid_input");
    auto item = queue_[old];
    queue_.erase(queue_.begin() + old);
    if (op == "queueMove")
      queue_.insert(queue_.begin() + target, item);
    ++revision_;
    return playback();
  } else if (op == "removeFile") {
    auto id = p.at("file_id").get<std::string>();
    std::string selected =
        index_ < 0 ? "" : queue_[index_]["occurrence_id"].get<std::string>();
    bool playingDeleted = index_ >= 0 && queue_[index_]["song_id"] == id;
    if (playingDeleted)
      audio_.state("stop");
    Json result;
    try {
      result = library_.remove(id);
    } catch (...) {
      auto rows =
          library_.query("SELECT song_id FROM SONG WHERE song_id=?", {id});
      if (!rows.empty())
        throw;
      result = {{"accepted", false}, {"cleanup_pending", true}};
    }
    for (auto it = queue_.begin(); it != queue_.end();)
      if ((*it)["song_id"] == id)
        it = queue_.erase(it);
      else
        ++it;
    index_ = -1;
    for (int i = 0; i < int(queue_.size()); ++i)
      if (queue_[i]["occurrence_id"] == selected)
        index_ = i;
    if (playingDeleted && !queue_.empty())
      select(0, false);
    ++revision_;
    return result;
  } else if (op == "saveSong" || op == "savePlaylist" || op == "deletePlaylist")
    return library_.mutate(op, p);
  else if (platform_)
    return platform_->command(op, p);
  return {{"accepted", true}};
}
Json Device::request(const Json &req, bool ble,
                     std::function<void(bool)> *response_complete) {
  std::unique_lock guard(mutex_, std::defer_lock);
  Json response = {{"protocol_version", 1},
                   {"request_id", req.is_object()
                                      ? req.value("request_id", Json(nullptr))
                                      : Json(nullptr)}};
  try {
    if (!req.is_object() || req.at("protocol_version") != 1 ||
        !req.at("request_id").is_string() ||
        req["request_id"].get<std::string>().empty() ||
        !req.at("payload").is_object())
      throw Failure("invalid_input");
    const auto operation = req.at("operation").get<std::string>();
    if (Artwork::operation(operation)) {
      if (ble) throw Failure("unsupported");
      if (!artwork_) throw Failure("unavailable");
      response["result"] = artwork_->request(operation, req.at("payload"));
      return response;
    }
    guard.lock();
    if (response_complete && platform_ &&
        req.at("operation") == "wifiConnect") {
      response["result"] = platform_->prepare_network(req.at("payload"));
      auto id = response["result"].at("operation_id").get<std::string>();
      *response_complete = [this, id](bool delivered) {
        std::lock_guard guard(mutex_);
        platform_->network_response(id, delivered);
      };
    } else
      response["result"] =
          dispatch(req.at("operation"), req.at("payload"), ble);
  } catch (const Failure &e) {
    response["error"] = {{"code", e.code}};
  } catch (const Json::exception &) {
    response["error"] = {{"code", "invalid_input"}};
  } catch (const std::exception &) {
    response["error"] = {{"code", "unavailable"}};
  }
  return response;
}
Json Device::events() {
  std::lock_guard guard(mutex_);
  return {{"device_id", id_}, {"playback", playback()}};
}
void Device::tick() {
  std::unique_lock guard(mutex_, std::try_to_lock);
  if (!guard)
    return;
  static int64_t lastNetworkPoll = 0;
  if (platform_ && now_ms() - lastNetworkPoll > 1000) {
    lastNetworkPoll = now_ms();
    try {
      platform_->command("wifiStatus", Json::object());
    } catch (const Failure &) {
    }
  }
  if (audio_.tick() && index_ >= 0 && index_ + 1 < int(queue_.size())) {
    try {
      select(index_ + 1, true);
    } catch (const Failure &) {
      audio_.state("stop");
    }
  }
  auto s = audio_.snapshot();
  if (index_ >= 0 && !s["duration_ms"].is_null())
    library_.run(
        "UPDATE SONG SET duration_ms=? WHERE song_id=? AND duration_ms<>?",
        {s["duration_ms"], queue_[index_]["song_id"], s["duration_ms"]});
}
} // namespace cta
