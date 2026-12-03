#pragma once
#include "services/artwork.hpp"
#include "services/library.hpp"
#include "services/playback.hpp"
#include <functional>
#include <memory>
#include <mutex>
namespace cta {
class LinuxPlatform;
class Device {
  Library &library_;
  AudioEngine &audio_;
  LinuxPlatform *platform_;
  std::string id_;
  Json queue_ = Json::array();
  Json network_ = Json::object();
  int index_ = -1;
  int revision_ = 0;
  uint64_t state_sequence_ = 0;
  std::mutex mutex_;
  std::unique_ptr<Artwork> artwork_;
  std::function<int64_t()> history_clock_;
  std::string history_id_, history_song_;
  uint64_t last_audio_ns_ = 0, listened_ns_ = 0, history_revision_ = 0;
  int64_t history_start_ = 0, last_history_write_ = 0;
  int64_t saved_listened_ms_ = -1;
  bool saved_counted_ = false;
  void account_listening(bool force = false);
  void finish_listening();
  Json playback(bool compact = false);
  void select(int index, bool play);
  Json dispatch(const std::string &operation, const Json &payload, bool ble);

public:
  Device(Library &library, AudioEngine &audio, std::string id,
         LinuxPlatform *platform = nullptr,
         std::function<int64_t()> history_clock = now_ms);
  ~Device();
  Json request(const Json &request, bool ble = false,
               std::function<void(bool)> *response_complete = nullptr);
  Json events();
  void tick();
  Json capabilities(bool ble = false);
};
} // namespace cta
