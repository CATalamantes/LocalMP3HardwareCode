#include "device.hpp"
#include "platform/linux.hpp"
#include <algorithm>

#include <unistd.h>
namespace cta {
Device::Device(Library &l, AudioEngine &a, std::string id, LinuxPlatform *p,
               std::function<int64_t()> history_clock)
    : library_(l), audio_(a), platform_(p), id_(std::move(id)),
      history_clock_(std::move(history_clock)) {
  try {
    artwork_ = std::make_unique<Artwork>(
        library_.artwork_directory(),
        [this](const std::string &song) {
          std::lock_guard guard(mutex_);
          return library_.song(song);
        },
        [this](const std::string &id, const Json &expected,
               const Json &reference, const Json &request) {
          std::lock_guard guard(mutex_);
          Json song;
          library_.transaction([&] {
            song = library_.song(id);
            if (song["artwork_path"] != expected)
              throw Failure("invalid_input");
            library_.run("UPDATE SONG SET artwork_path=? WHERE song_id=?",
                         {reference, id});
            song["artwork_path"] = reference;
            song["file_path"] = "device:///" + id;
            if (request.contains("operation_id")) {
              Json result = {{"accepted", true}, {"song", song}};
              library_.run(
                  "INSERT INTO SYNC_RECEIPT VALUES(?,?,?)",
                  {request.at("operation_id"),
                   sha256(std::string(reference.is_null() ? "artworkRemove:"
                                                          : "artworkCommit:") +
                          request.dump()),
                   result.dump()});
            }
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
Device::~Device() {
  try {
    std::lock_guard guard(mutex_);
    account_listening(true);
  } catch (...) {
  }
}
void Device::account_listening(bool force) {
  auto sample = audio_.activity();
  auto delta = sample.elapsed_ns >= last_audio_ns_
                   ? sample.elapsed_ns - last_audio_ns_
                   : 0;
  last_audio_ns_ = sample.elapsed_ns;
  if (history_id_.empty() && delta > 0 && index_ >= 0) {
    history_id_ = identifier();
    history_song_ = queue_[index_]["song_id"].get<std::string>();
    history_start_ =
        std::max<int64_t>(0, sample.heard_at_ms - int64_t(delta / 1000000));
    listened_ns_ = 0;
    saved_listened_ms_ = -1;
    saved_counted_ = false;
  }
  if (history_id_.empty())
    return;
  listened_ns_ += delta;
  auto duration = audio_.snapshot().value("duration_ms", Json(nullptr));
  uint64_t threshold = 30000000000ULL;
  if (duration.is_number_integer() && duration.get<int64_t>() > 0 &&
      duration.get<int64_t>() < 60000)
    threshold = std::min<uint64_t>(
        threshold, uint64_t(duration.get<int64_t>()) * 500000ULL);
  bool counted = saved_counted_ || listened_ns_ >= threshold;
  int64_t milliseconds = int64_t(listened_ns_ / 1000000);
  if ((milliseconds != saved_listened_ms_ || counted != saved_counted_) &&
      (force || counted != saved_counted_ ||
       history_clock_() - last_history_write_ >= 5000)) {
    // A file may have been removed through the existing explicit deletion flow.
    if (library_
            .query("SELECT song_id FROM SONG WHERE song_id=?", {history_song_})
            .empty()) {
      history_id_.clear();
      return;
    }
    library_.run("INSERT INTO LISTENING_HISTORY VALUES(?,?,?,?,?,?) ON "
                 "CONFLICT(history_id) DO UPDATE SET "
                 "ended_at=excluded.ended_at,listened_ms=excluded.listened_ms,"
                 "counted_play=excluded.counted_play",
                 {history_id_, history_song_, history_start_,
                  std::max(history_start_, sample.heard_at_ms), milliseconds,
                  counted});
    saved_listened_ms_ = milliseconds;
    saved_counted_ = counted;
    last_history_write_ = history_clock_();
    ++history_revision_;
  }
}
void Device::finish_listening() {
  account_listening(true);
  history_id_.clear();
  history_song_.clear();
  listened_ns_ = 0;
}
Json Device::capabilities(bool ble) {
  Json names = {"revokeTrust", "status",   "capabilities", "playbackState",
                "play",        "pause",    "resume",       "stop",
                "next",        "previous", "seek",         "setVolume"};
  if (!ble)
    for (const char *n :
         {"library", "scanLibrary", "setQueue", "selectQueue", "queueInsert",
          "queueRemove", "queueMove", "removeFile", "saveSong", "savePlaylist",
          "deletePlaylist", "syncApply", "syncReceipt"})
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
      if (compact)
        current["artwork_path"] = nullptr;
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
  finish_listening();
  index_ = index;
  audio_.load(fd, play);
  last_audio_ns_ = audio_.activity().elapsed_ns;
}
Json Device::dispatch(const std::string &op, const Json &p, bool ble) {
  auto available = capabilities(ble)["operations"];
  if (std::find(available.begin(), available.end(), op) == available.end())
    throw Failure("unsupported");
  const bool boundary = op == "pause" || op == "stop" || op == "seek" ||
                        op == "setQueue" || op == "next" || op == "previous" ||
                        op == "play" || op == "selectQueue";
  account_listening(boundary);
  if (op == "status")
    return {{"device_id", id_},
            {"firmware_version", "0.1.0"},
            {"capabilities", capabilities(ble)}};
  if (op == "capabilities")
    return capabilities(ble);
  if (op == "playbackState")
    return playback(ble);
  if (op == "syncApply")
    return library_.sync_apply(p);
  if (op == "syncReceipt")
    return library_.receipt(p);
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
    finish_listening();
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
    select(target, p.value("play", audio_.snapshot()["phase"] == "playing"));
    return playback();
  }
  if (op == "play") {
    if (p.contains("song_id")) {
      auto id = p.at("song_id");
      library_.song(id);
      finish_listening();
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
    queue_.insert(queue_.begin() + target, Json{{"song_id", id},
                                                {"occurrence_id", identifier()},
                                                {"manual", true}});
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
    if (playingDeleted) {
      audio_.state("stop");
      finish_listening();
    }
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
      if (ble)
        throw Failure("unsupported");
      if (!artwork_)
        throw Failure("unavailable");
      if (req.at("payload").contains("operation_id")) {
        auto id = req.at("payload").at("operation_id").get<std::string>();
        if ((operation != "artworkCommit" && operation != "artworkRemove") ||
            id.empty() || id.size() > 128)
          throw Failure("invalid_input");
        std::lock_guard receipt_guard(mutex_);
        auto old = library_.query(
            "SELECT request_hash,result FROM SYNC_RECEIPT WHERE operation_id=?",
            Json::array({req.at("payload").at("operation_id")}));
        if (!old.empty()) {
          if (old[0]["request_hash"] !=
              sha256(operation + ":" + req.at("payload").dump()))
            throw Failure("invalid_input");
          response["result"] = Json::parse(old[0]["result"].get<std::string>());
          return response;
        }
      }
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
  return {{"device_id", id_},
          {"history_revision", history_revision_},
          {"network", network_},
          {"playback", playback()}};
}
void Device::tick() {
  std::unique_lock guard(mutex_, std::try_to_lock);
  if (!guard)
    return;
  static int64_t lastNetworkPoll = 0;
  if (platform_ && now_ms() - lastNetworkPoll > 1000) {
    lastNetworkPoll = now_ms();
    try {
      auto status = platform_->command("wifiStatus", Json::object());
      network_ = {{"available", true},
                  {"state", status.value("state", Json(nullptr))},
                  {"ssid", status.value("ssid", Json(nullptr))},
                  {"mode", status.value("mode", Json(nullptr))}};
    } catch (const Failure &) {
      network_ = {{"available", false}};
    }
  }
  bool ended = audio_.tick();
  account_listening(ended);
  if (ended && index_ >= 0 && index_ + 1 < int(queue_.size())) {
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
