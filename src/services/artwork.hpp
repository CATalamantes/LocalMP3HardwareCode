#pragma once
#include "models/types.hpp"
#include <functional>
#include <map>
#include <mutex>
namespace cta {
// This lock protects only artwork. Slow image validation never holds Device's
// playback/database lock; the callbacks take that lock for short SQL work.
class Artwork {
  struct Upload {
    std::string song, hash;
    Json expected;
    size_t size = 0, offset = 0;
    int64_t deadline = 0;
  };
  fs::path directory_;
  int directory_fd_ = -1;
  std::mutex mutex_;
  std::map<std::string, Upload> uploads_;
  std::function<Json(const std::string &)> song_;
  std::function<Json(const std::string &, const Json &, const Json &, const Json &)> update_;
  std::function<bool(const std::string &)> referenced_;
  std::function<int64_t()> clock_;
  void cleanup(bool startup, bool collect = false);
  void validate(const std::string &id, const std::string &bytes);

public:
  static constexpr size_t max_size = 5 * 1024 * 1024, chunk_size = 64 * 1024;
  Artwork(fs::path directory, std::function<Json(const std::string &)> song,
          std::function<Json(const std::string &, const Json &, const Json &, const Json &)>
              update,
          std::function<bool(const std::string &)> referenced,
          std::function<int64_t()> clock = now_ms);
  ~Artwork();
  static bool operation(const std::string &op);
  Json request(const std::string &op, const Json &payload);
};
} // namespace cta
