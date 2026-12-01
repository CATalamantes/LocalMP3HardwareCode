#pragma once
#include "controllers/device.hpp"
#include <atomic>
#include <functional>
namespace cta {
class Trust {
  fs::path path_;
  mutable std::mutex mutex_;
  Json data_ = Json::object();

public:
  explicit Trust(fs::path path);
  bool authenticate(const std::string &token) const;
  bool companion(const std::string &address) const;
  Json enroll(const std::string &address, const std::string &certificate,
              const std::string &device_id, const std::string &endpoint);
  bool occupied() const;
  static Json open_wifi_enrollment(const Json &config);
  Json enroll_wifi(const Json &request, const Json &config);
  void revoke();
};
void serve(Device &device, Trust &trust, const Json &config,
           std::atomic_bool &running);
void run_ble(Device &device, Trust &trust, class LinuxPlatform &platform,
             const Json &config);
} // namespace cta
