#pragma once
#include "models/types.hpp"
#include <atomic>
#include <gio/gio.h>
#include <memory>
#include <mutex>
namespace cta {
// Linux owns all profiles, passwords, bonds and audio routing. No mirrored DB.
class LinuxPlatform {
  GDBusConnection *bus_;
  std::string wifi_device();
  void rollback();
  std::mutex pairing_mutex_;
  std::string audio_pair_;
  int64_t pending_deadline_ = 0;
  std::string pending_profile_, pending_active_, checkpoint_;

public:
  // Shared lease: adapter transitions and explicit audio scans/pairing must not
  // overlap.
  std::shared_ptr<std::atomic_bool> bluetooth_gate =
      std::make_shared<std::atomic_bool>(false);
  explicit LinuxPlatform(GDBusConnection *connection = nullptr);
  ~LinuxPlatform();
  Json command(const std::string &operation, const Json &payload);
  bool audio_pairing(const std::string &path);
  GDBusConnection *bus() { return bus_; }
};
GVariant *dbus_call(GDBusConnection *, const char *service, const char *path,
                    const char *interface, const char *method,
                    GVariant *args = nullptr);
GVariant *dbus_property(GDBusConnection *, const char *service,
                        const char *path, const char *interface,
                        const char *property);
Json variant_json(GVariant *value);
} // namespace cta
