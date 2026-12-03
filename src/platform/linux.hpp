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
  std::string network_client_operation_;
  std::string network_operation_, network_phase_ = "idle", network_error_,
                                  previous_profile_;
  Json staged_network_;
  bool confirmation_required_ = false, original_saved_ = false;
  GVariant *original_settings_ = nullptr;
  std::string original_profile_;
  int64_t recovery_deadline_ = 0;
  void restore_profile();
  void activate_hotspot();

public:
  // Shared lease: adapter transitions and explicit audio scans/pairing must not
  // overlap.
  std::shared_ptr<std::atomic_bool> bluetooth_gate =
      std::make_shared<std::atomic_bool>(false);
  explicit LinuxPlatform(GDBusConnection *connection = nullptr);
  ~LinuxPlatform();
  Json command(const std::string &operation, const Json &payload);
  Json prepare_network(const Json &payload);
  void network_response(const std::string &operation, bool delivered);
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
