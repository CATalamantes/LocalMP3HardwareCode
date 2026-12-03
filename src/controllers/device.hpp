#pragma once
#include "services/library.hpp"
#include "services/playback.hpp"
#include "services/artwork.hpp"
#include <memory>
#include <functional>
#include <mutex>
namespace cta {
class LinuxPlatform;
class Device {
  Library &library_;
  AudioEngine &audio_;
  LinuxPlatform *platform_;
  std::string id_;
  Json queue_ = Json::array();
  int index_ = -1;
  int revision_ = 0;
  uint64_t state_sequence_ = 0;
  std::mutex mutex_;
  std::unique_ptr<Artwork> artwork_;
  Json playback(bool compact = false);
  void select(int index, bool play);
  Json dispatch(const std::string &operation, const Json &payload, bool ble);

public:
  Device(Library &library, AudioEngine &audio, std::string id,
         LinuxPlatform *platform = nullptr);
  Json request(const Json &request, bool ble = false,
               std::function<void(bool)> *response_complete = nullptr);
  Json events();
  void tick();
  Json capabilities(bool ble = false);
};
} // namespace cta
