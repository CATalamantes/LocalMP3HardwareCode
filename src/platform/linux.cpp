#include "linux.hpp"
#include <cstring>
#include <iostream>
namespace cta {
GVariant *dbus_call(GDBusConnection *bus, const char *service, const char *path,
                    const char *interface, const char *method, GVariant *args) {
  GError *error = nullptr;
  auto *result = g_dbus_connection_call_sync(
      bus, service, path, interface, method, args, nullptr,
      G_DBUS_CALL_FLAGS_NONE, 15000, nullptr, &error);
  if (!result) {
    std::string name = "unknown";
    if (error) {
      auto *remote = g_dbus_error_get_remote_error(error);
      name = remote ? remote : g_quark_to_string(error->domain);
      g_free(remote);
      g_error_free(error);
    }
    std::cerr << "D-Bus " << interface << "." << method << " failed: " << name
              << "\n";
    throw Failure("unavailable",
                  std::string(interface) + "." + method + " (" + name + ")");
  }
  return result;
}
GVariant *dbus_property(GDBusConnection *bus, const char *service,
                        const char *path, const char *interface,
                        const char *property) {
  auto *reply = dbus_call(bus, service, path, "org.freedesktop.DBus.Properties",
                          "Get", g_variant_new("(ss)", interface, property));
  auto *wrapped = g_variant_get_child_value(reply, 0);
  auto *result = g_variant_get_variant(wrapped);
  g_variant_unref(wrapped);
  g_variant_unref(reply);
  return result;
}
Json variant_json(GVariant *v) {
  auto type = g_variant_classify(v);
  if (type == G_VARIANT_CLASS_VARIANT) {
    auto *child = g_variant_get_variant(v);
    auto result = variant_json(child);
    g_variant_unref(child);
    return result;
  }
  if (type == G_VARIANT_CLASS_STRING || type == G_VARIANT_CLASS_OBJECT_PATH ||
      type == G_VARIANT_CLASS_SIGNATURE)
    return g_variant_get_string(v, nullptr);
  if (type == G_VARIANT_CLASS_BOOLEAN)
    return bool(g_variant_get_boolean(v));
  if (type == G_VARIANT_CLASS_BYTE)
    return int(g_variant_get_byte(v));
  if (type == G_VARIANT_CLASS_UINT16)
    return g_variant_get_uint16(v);
  if (type == G_VARIANT_CLASS_UINT32)
    return g_variant_get_uint32(v);
  if (type == G_VARIANT_CLASS_INT16)
    return g_variant_get_int16(v);
  if (type == G_VARIANT_CLASS_INT32)
    return g_variant_get_int32(v);
  if (type == G_VARIANT_CLASS_UINT64)
    return g_variant_get_uint64(v);
  if (type == G_VARIANT_CLASS_INT64)
    return g_variant_get_int64(v);
  if (type == G_VARIANT_CLASS_DOUBLE)
    return g_variant_get_double(v);
  bool dictionary = g_variant_is_of_type(v, G_VARIANT_TYPE_DICTIONARY);
  Json out = dictionary ? Json::object() : Json::array();
  if (!g_variant_is_container(v))
    return nullptr;
  for (gsize i = 0; i < g_variant_n_children(v); ++i) {
    auto *child = g_variant_get_child_value(v, i);
    if (dictionary) {
      auto *k = g_variant_get_child_value(child, 0);
      auto *val = g_variant_get_child_value(child, 1);
      out[variant_json(k).get<std::string>()] = variant_json(val);
      g_variant_unref(k);
      g_variant_unref(val);
    } else
      out.push_back(variant_json(child));
    g_variant_unref(child);
  }
  return out;
}
namespace {
constexpr auto NM = "org.freedesktop.NetworkManager";
constexpr auto NMP = "/org/freedesktop/NetworkManager";
Json call(GDBusConnection *bus, const char *service, const std::string &path,
          const char *iface, const char *method, GVariant *args = nullptr) {
  auto *r = dbus_call(bus, service, path.c_str(), iface, method, args);
  auto result = variant_json(r);
  g_variant_unref(r);
  return result;
}
Json prop(GDBusConnection *bus, const char *service, const std::string &path,
          const char *iface, const char *key) {
  auto *r = dbus_property(bus, service, path.c_str(), iface, key);
  auto result = variant_json(r);
  g_variant_unref(r);
  return result;
}
void add(GVariantBuilder &b, const char *k, GVariant *v) {
  g_variant_builder_add(&b, "{sv}", k, v);
}
void section(GVariantBuilder &all, const char *name, GVariantBuilder &fields) {
  g_variant_builder_add(&all, "{s@a{sv}}", name,
                        g_variant_builder_end(&fields));
}
Json execute(const std::vector<std::string> &args) {
  std::vector<const gchar *> argv;
  for (auto &a : args)
    argv.push_back(a.c_str());
  argv.push_back(nullptr);
  GError *error = nullptr;
  auto *process =
      g_subprocess_newv(argv.data(),
                        GSubprocessFlags(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
                                         G_SUBPROCESS_FLAGS_STDERR_SILENCE),
                        &error);
  if (!process) {
    if (error)
      g_error_free(error);
    throw Failure("unavailable");
  }
  gchar *output = nullptr;
  bool ok = g_subprocess_communicate_utf8(process, nullptr, nullptr, &output,
                                          nullptr, &error) &&
            g_subprocess_get_successful(process);
  std::string text = output ? output : "";
  g_free(output);
  g_object_unref(process);
  if (error)
    g_error_free(error);
  if (!ok)
    throw Failure("unavailable");
  return text;
}
} // namespace
LinuxPlatform::LinuxPlatform(GDBusConnection *connection) {
  GError *error = nullptr;
  bus_ = connection ? G_DBUS_CONNECTION(g_object_ref(connection))
                    : g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, &error);
  if (!bus_) {
    if (error)
      g_error_free(error);
    throw Failure("unavailable");
  }
}
bool LinuxPlatform::audio_pairing(const std::string &path) {
  std::lock_guard guard(pairing_mutex_);
  return audio_pair_ == path;
}
LinuxPlatform::~LinuxPlatform() {
  if (original_settings_)
    g_variant_unref(original_settings_);
  g_object_unref(bus_);
}
void LinuxPlatform::restore_profile() {
  if (!original_settings_)
    return;
  GVariantBuilder options;
  g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
  call(bus_, NM, original_profile_,
       "org.freedesktop.NetworkManager.Settings.Connection", "Update2",
       g_variant_new("(@a{sa{sv}}u@a{sv})", g_variant_ref(original_settings_),
                     2u, g_variant_builder_end(&options)));
  if (original_saved_)
    call(bus_, NM, original_profile_,
         "org.freedesktop.NetworkManager.Settings.Connection", "Save");
  original_saved_ = false;
  g_variant_unref(original_settings_);
  original_settings_ = nullptr;
  original_profile_.clear();
}
void LinuxPlatform::activate_hotspot() {
  auto profiles =
      call(bus_, NM, "/org/freedesktop/NetworkManager/Settings",
           "org.freedesktop.NetworkManager.Settings", "ListConnections")[0];
  for (auto &path : profiles) {
    auto settings = call(bus_, NM, path,
                         "org.freedesktop.NetworkManager.Settings.Connection",
                         "GetSettings")[0];
    if (settings["connection"].value("id", "") == "CTA-Hotspot" &&
        settings["802-11-wireless"].value("mode", "") == "ap") {
      call(bus_, NM, NMP, NM, "ActivateConnection",
           g_variant_new("(ooo)", path.get<std::string>().c_str(),
                         wifi_device().c_str(), "/"));
      network_phase_ = "restoring_hotspot";
      recovery_deadline_ = now_ms() + 30000;
      return;
    }
  }
  network_phase_ = "recovery_failed";
  network_error_ = "Existing CTA-Hotspot profile was not found";
  recovery_deadline_ = 0;
}
void LinuxPlatform::rollback() {
  bool rollback_failed = false;
  try {
    restore_profile();
  } catch (const Failure &) {
    rollback_failed = true;
    network_error_ = "Could not restore the original saved profile";
  }
  if (!checkpoint_.empty()) {
    try {
      auto result = call(bus_, NM, NMP, NM, "CheckpointRollback",
                         g_variant_new("(o)", checkpoint_.c_str()))[0];
      for (auto &[path, status] : result.items())
        if (status != 0)
          rollback_failed = true;
    } catch (const Failure &) {
      rollback_failed = true;
    }
    try {
      call(bus_, NM, NMP, NM, "CheckpointDestroy",
           g_variant_new("(o)", checkpoint_.c_str()));
    } catch (const Failure &) {
    }
  }
  pending_active_.clear();
  pending_profile_.clear();
  checkpoint_.clear();
  staged_network_ = nullptr;
  confirmation_required_ = false;
  network_phase_ = "rolling_back";
  recovery_deadline_ = now_ms() + 30000;
  if (rollback_failed && !previous_profile_.empty()) {
    try {
      call(bus_, NM, NMP, NM, "ActivateConnection",
           g_variant_new("(ooo)", previous_profile_.c_str(),
                         wifi_device().c_str(), "/"));
    } catch (const Failure &) {
    }
  }
}
Json LinuxPlatform::prepare_network(const Json &payload) {
  auto client_id = payload.value("client_operation_id", std::string());
  if (client_id.size() > 128 ||
      (payload.contains("hidden") && !payload["hidden"].is_boolean()))
    throw Failure("invalid_input");
  if (!client_id.empty() && client_id == network_client_operation_ &&
      !network_operation_.empty())
    return {{"accepted", true},
            {"operation_id", network_operation_},
            {"deadline", pending_deadline_}};
  if (!pending_active_.empty() || !checkpoint_.empty() ||
      !staged_network_.is_null() || recovery_deadline_)
    throw Failure("unavailable");
  if (payload.contains("uuid")) {
    if (!payload["uuid"].is_string() ||
        payload["uuid"].get<std::string>().empty())
      throw Failure("invalid_input");
  } else {
    auto ssid = payload.at("ssid_bytes").get<std::vector<unsigned char>>();
    auto security = payload.value("security", "wpa-psk");
    if (ssid.empty() || ssid.size() > 32 ||
        (security != "open" && security != "wpa-psk" && security != "sae"))
      throw Failure("invalid_input");
    if (security != "open") {
      auto password = payload.at("password").get<std::string>();
      if (password.size() < 8 || password.size() > 63)
        throw Failure("invalid_input");
    }
  }
  auto dev = wifi_device();
  auto active = prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device",
                     "ActiveConnection")
                    .get<std::string>();
  previous_profile_ =
      active == "/" ? ""
                    : prop(bus_, NM, active,
                           "org.freedesktop.NetworkManager.Connection.Active",
                           "Connection")
                          .get<std::string>();
  const gchar *devs[] = {dev.c_str(), nullptr};
  checkpoint_ = call(bus_, NM, NMP, NM, "CheckpointCreate",
                     g_variant_new("(^aouu)", devs, 90u, 2u))[0];
  pending_deadline_ = now_ms() + 90000;
  network_operation_ = identifier();
  network_client_operation_ = client_id;
  network_phase_ = "prepared";
  network_error_.clear();
  staged_network_ = payload;
  confirmation_required_ = true;
  return {{"accepted", true},
          {"operation_id", network_operation_},
          {"deadline", pending_deadline_}};
}
void LinuxPlatform::network_response(const std::string &operation,
                                     bool delivered) {
  if (operation != network_operation_ || staged_network_.is_null())
    return;
  if (!delivered) {
    rollback();
    return;
  }
  auto payload = std::move(staged_network_);
  staged_network_ = nullptr;
  network_phase_ = "connecting";
  try {
    command("wifiConnect", payload);
  } catch (const std::exception &) {
    network_error_ =
        "Network activation failed; restoring the previous connection";
    rollback();
  }
}
std::string LinuxPlatform::wifi_device() {
  auto devices = call(bus_, NM, NMP, NM, "GetDevices")[0];
  for (const auto &d : devices)
    if (prop(bus_, NM, d, "org.freedesktop.NetworkManager.Device",
             "DeviceType") == 2)
      return d;
  throw Failure("unavailable");
}
Json LinuxPlatform::command(const std::string &op, const Json &p) {
  if (op == "wifiScan") {
    auto dev = wifi_device();
    auto current = command("wifiStatus", Json::object());
    bool hotspot = current.value("mode", "") == "hotspot";
    GVariantBuilder empty;
    g_variant_builder_init(&empty, G_VARIANT_TYPE("a{sv}"));
    try {
      if (!hotspot)
        call(bus_, NM, dev, "org.freedesktop.NetworkManager.Device.Wireless",
             "RequestScan",
             g_variant_new("(@a{sv})", g_variant_builder_end(&empty)));
    } catch (const Failure &) { /* NM may throttle scans; return the current
                                   cached AP list. */
    }
    Json out = Json::array();
    auto access_points =
        call(bus_, NM, dev, "org.freedesktop.NetworkManager.Device.Wireless",
             "GetAllAccessPoints")[0];
    for (const auto &ap : access_points) {
      auto props =
          call(bus_, NM, ap, "org.freedesktop.DBus.Properties", "GetAll",
               g_variant_new("(s)",
                             "org.freedesktop.NetworkManager.AccessPoint"))[0];
      auto bytes = props["Ssid"];
      std::string ssid;
      for (auto &b : bytes)
        ssid += char(b.get<int>());
      auto *display = g_utf8_make_valid(ssid.data(), ssid.size());
      ssid = display;
      g_free(display);
      out.push_back({{"ssid", ssid},
                     {"ssid_bytes", bytes},
                     {"access_point", ap},
                     {"strength", props["Strength"]},
                     {"flags", props["Flags"]},
                     {"wpa_flags", props["WpaFlags"]},
                     {"rsn_flags", props["RsnFlags"]}});
    }
    return {
        {"networks", out}, {"scan_available", !hotspot}, {"cached", hotspot}};
  }
  if (op == "wifiSaved") {
    Json out = Json::array();
    auto reply_profile =
        call(bus_, NM, "/org/freedesktop/NetworkManager/Settings",
             "org.freedesktop.NetworkManager.Settings", "ListConnections")[0];
    for (const auto &profile : reply_profile) {
      auto settings = call(bus_, NM, profile,
                           "org.freedesktop.NetworkManager.Settings.Connection",
                           "GetSettings")[0];
      auto c = settings["connection"];
      if (c.value("type", "") != "802-11-wireless")
        continue;
      out.push_back(
          {{"uuid", c["uuid"]},
           {"name", c["id"]},
           {"autoconnect", c.value("autoconnect", true)},
           {"hotspot", settings["802-11-wireless"].value("mode", "") == "ap"}});
    }
    return {{"networks", out}};
  }
  if (op == "wifiStatus") {
    if (!pending_active_.empty() && now_ms() > pending_deadline_) {
      network_error_ = "The connection was not confirmed within 90 seconds; "
                       "restoring the previous network";
      rollback();
    }
    if (!pending_active_.empty()) {
      auto state =
          prop(bus_, NM, pending_active_,
               "org.freedesktop.NetworkManager.Connection.Active", "State");
      if (state == 2) {
        if (confirmation_required_)
          network_phase_ = "awaiting_confirmation";
        else {
          call(bus_, NM, pending_profile_,
               "org.freedesktop.NetworkManager.Settings.Connection", "Save");
          call(bus_, NM, NMP, NM, "CheckpointDestroy",
               g_variant_new("(o)", checkpoint_.c_str()));
          pending_active_.clear();
          checkpoint_.clear();
          if (original_settings_) {
            g_variant_unref(original_settings_);
            original_settings_ = nullptr;
          }
          original_profile_.clear();
          original_saved_ = false;
        }
      } else if (state == 4) {
        network_error_ = "The selected network did not connect; restoring the "
                         "previous network";
        rollback();
      }
    }
    auto dev = wifi_device();
    Json result = {
        {"state",
         prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device", "State")},
        {"reason", prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device",
                        "StateReason")}};
    auto ip = prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device",
                   "Ip4Config")
                  .get<std::string>();
    result["addresses"] =
        ip == "/"
            ? Json::array()
            : prop(bus_, NM, ip, "org.freedesktop.NetworkManager.IP4Config",
                   "AddressData");
    auto active = prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device",
                       "ActiveConnection")
                      .get<std::string>();
    result["mode"] = "disconnected";
    if (active != "/") {
      auto profile =
          prop(bus_, NM, active,
               "org.freedesktop.NetworkManager.Connection.Active", "Connection")
              .get<std::string>();
      auto settings = call(bus_, NM, profile,
                           "org.freedesktop.NetworkManager.Settings.Connection",
                           "GetSettings")[0];
      result["mode"] = settings["802-11-wireless"].value("mode", "") == "ap"
                           ? "hotspot"
                           : "client";
      result["profile"] = settings["connection"].value("id", "");
      result["profile_uuid"] = settings["connection"].value("uuid", "");
      auto bytes = settings["802-11-wireless"].value("ssid", Json::array());
      result["ssid_bytes"] = bytes;
      std::string ssid;
      for (auto &b : bytes)
        ssid += char(b.get<int>());
      auto *display = g_utf8_make_valid(ssid.data(), ssid.size());
      result["ssid"] = display;
      g_free(display);
    }
    if (recovery_deadline_) {
      if (result["state"] == 100) {
        network_phase_ = network_phase_ == "restoring_hotspot"
                             ? "hotspot_restored"
                             : "rolled_back";
        recovery_deadline_ = 0;
      } else if (now_ms() > recovery_deadline_) {
        if (network_phase_ == "restoring_hotspot") {
          network_phase_ = "recovery_failed";
          recovery_deadline_ = 0;
        } else {
          try {
            activate_hotspot();
          } catch (const Failure &) {
            network_phase_ = "recovery_failed";
            recovery_deadline_ = 0;
          }
        }
      }
    }
    result["operation"] = {{"id", network_operation_},
                           {"client_operation_id", network_client_operation_},
                           {"phase", network_phase_},
                           {"deadline", pending_deadline_},
                           {"error", network_error_}};
    return result;
  }
  if (op == "wifiConfirm") {
    command("wifiStatus", Json::object());
    if (p.value("operation_id", "") != network_operation_ ||
        network_phase_ != "awaiting_confirmation" ||
        now_ms() > pending_deadline_)
      throw Failure("invalid_input");
    try {
      call(bus_, NM, pending_profile_,
           "org.freedesktop.NetworkManager.Settings.Connection", "Save");
      original_saved_ = original_settings_ != nullptr;
      call(bus_, NM, NMP, NM, "CheckpointDestroy",
           g_variant_new("(o)", checkpoint_.c_str()));
    } catch (...) {
      network_error_ = "Network confirmation could not be saved; restoring "
                       "previous configuration";
      rollback();
      throw;
    }
    checkpoint_.clear();
    pending_active_.clear();
    pending_profile_.clear();
    confirmation_required_ = false;
    network_phase_ = "completed";
    if (original_settings_) {
      g_variant_unref(original_settings_);
      original_settings_ = nullptr;
    }
    original_profile_.clear();
    original_saved_ = false;
    return {{"accepted", true}};
  }
  if (op == "wifiForget" || op == "wifiConnect") {
    if (!pending_active_.empty() || !staged_network_.is_null() ||
        recovery_deadline_ || (op == "wifiForget" && !checkpoint_.empty()))
      throw Failure("unavailable");
    auto dev = wifi_device();
    std::string profile;
    auto reply_path =
        call(bus_, NM, "/org/freedesktop/NetworkManager/Settings",
             "org.freedesktop.NetworkManager.Settings", "ListConnections")[0];
    for (const auto &path : reply_path) {
      auto settings = call(bus_, NM, path,
                           "org.freedesktop.NetworkManager.Settings.Connection",
                           "GetSettings")[0];
      if (settings["connection"].value("type", "") != "802-11-wireless")
        continue;
      if (p.contains("uuid") && settings["connection"]["uuid"] == p["uuid"])
        profile = path;
      else if (!p.contains("uuid") && p.contains("ssid_bytes") &&
               settings["802-11-wireless"].value("mode", "") != "ap" &&
               settings["802-11-wireless"]["ssid"] == p["ssid_bytes"]) {
        if (p.value("security", std::string("wpa-psk")) == "open" &&
            settings.contains("802-11-wireless-security"))
          continue;
        profile = path;
      }
    }
    if (op == "wifiForget") {
      if (profile.empty())
        throw Failure("invalid_input");
      auto selected = call(bus_, NM, profile,
                           "org.freedesktop.NetworkManager.Settings.Connection",
                           "GetSettings")[0];
      if (selected["connection"].value("id", "") == "CTA-Hotspot")
        throw Failure("forbidden");
      auto active = prop(bus_, NM, dev, "org.freedesktop.NetworkManager.Device",
                         "ActiveConnection")
                        .get<std::string>();
      if (active != "/" &&
          prop(bus_, NM, active,
               "org.freedesktop.NetworkManager.Connection.Active",
               "Connection") == profile)
        throw Failure("invalid_input", "Connect another network or hotspot "
                                       "before forgetting the active profile");
      call(bus_, NM, profile,
           "org.freedesktop.NetworkManager.Settings.Connection", "Delete");
      return {{"accepted", true}};
    }
    const gchar *devs[] = {dev.c_str(), nullptr};
    if (checkpoint_.empty()) {
      checkpoint_ = call(bus_, NM, NMP, NM, "CheckpointCreate",
                         g_variant_new("(^aouu)", devs, 90u, 2u))[0];
      pending_deadline_ = now_ms() + 90000;
    }
    try {
      if (!profile.empty()) {
        if (p.contains("password")) {
          auto current =
              call(bus_, NM, profile,
                   "org.freedesktop.NetworkManager.Settings.Connection",
                   "GetSettings")[0];
          if (current["connection"].value("id", "") == "CTA-Hotspot" ||
              current["802-11-wireless"].value("mode", "") == "ap")
            throw Failure("forbidden");
          auto security = p.value("security", "wpa-psk");
          auto password = p.at("password").get<std::string>();
          if ((security != "wpa-psk" && security != "sae") ||
              password.size() < 8 || password.size() > 63)
            throw Failure("invalid_input");
          auto *reply =
              dbus_call(bus_, NM, profile.c_str(),
                        "org.freedesktop.NetworkManager.Settings.Connection",
                        "GetSettings");
          auto *settings = g_variant_get_child_value(reply, 0);
          // Native GetSettings omits secrets. Keep a temporary native-variant
          // backup so a rejected password cannot replace the working profile.
          auto *secret_reply = dbus_call(
              bus_, NM, profile.c_str(),
              "org.freedesktop.NetworkManager.Settings.Connection",
              "GetSecrets", g_variant_new("(s)", "802-11-wireless-security"));
          auto *secrets = g_variant_get_child_value(secret_reply, 0);
          GVariantBuilder backup;
          g_variant_builder_init(&backup, G_VARIANT_TYPE("a{sa{sv}}"));
          for (gsize i = 0; i < g_variant_n_children(settings); ++i) {
            auto *entry = g_variant_get_child_value(settings, i);
            auto *name = g_variant_get_child_value(entry, 0);
            auto *values = g_variant_get_child_value(entry, 1);
            const auto *key = g_variant_get_string(name, nullptr);
            auto *secret_values =
                g_variant_lookup_value(secrets, key, G_VARIANT_TYPE("a{sv}"));
            GVariantDict merged;
            g_variant_dict_init(&merged, values);
            if (secret_values) {
              GVariantIter iter;
              g_variant_iter_init(&iter, secret_values);
              const gchar *secret_key;
              GVariant *secret_value;
              while (g_variant_iter_next(&iter, "{&sv}", &secret_key,
                                         &secret_value)) {
                g_variant_dict_insert_value(&merged, secret_key, secret_value);
                g_variant_unref(secret_value);
              }
              g_variant_unref(secret_values);
            }
            g_variant_builder_add(&backup, "{s@a{sv}}", key,
                                  g_variant_dict_end(&merged));
            g_variant_unref(values);
            g_variant_unref(name);
            g_variant_unref(entry);
          }
          original_settings_ =
              g_variant_ref_sink(g_variant_builder_end(&backup));
          original_profile_ = profile;
          g_variant_unref(secrets);
          g_variant_unref(secret_reply);
          GVariantBuilder changed, credentials, options;
          g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sa{sv}}"));
          for (gsize i = 0; i < g_variant_n_children(settings); ++i) {
            auto *item = g_variant_get_child_value(settings, i);
            auto *key = g_variant_get_child_value(item, 0);
            auto section_name = std::string(g_variant_get_string(key, nullptr));
            if (section_name == "802-11-wireless" && p.contains("hidden")) {
              auto *values = g_variant_get_child_value(item, 1);
              GVariantDict wireless;
              g_variant_dict_init(&wireless, values);
              g_variant_dict_insert(&wireless, "hidden", "b",
                                    p.at("hidden").get<bool>());
              g_variant_builder_add(&changed, "{s@a{sv}}", "802-11-wireless",
                                    g_variant_dict_end(&wireless));
              g_variant_unref(values);
            } else if (section_name != "802-11-wireless-security") {
              g_variant_builder_add_value(&changed, item);
            }
            g_variant_unref(key);
            g_variant_unref(item);
          }
          g_variant_builder_init(&credentials, G_VARIANT_TYPE("a{sv}"));
          add(credentials, "key-mgmt", g_variant_new_string(security.c_str()));
          add(credentials, "psk", g_variant_new_string(password.c_str()));
          section(changed, "802-11-wireless-security", credentials);
          g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
          call(bus_, NM, profile,
               "org.freedesktop.NetworkManager.Settings.Connection", "Update2",
               g_variant_new("(@a{sa{sv}}u@a{sv})",
                             g_variant_builder_end(&changed), 2u,
                             g_variant_builder_end(&options)));
          g_variant_unref(settings);
          g_variant_unref(reply);
        }
        if (p.contains("hidden") && !p.contains("password")) {
          auto *reply =
              dbus_call(bus_, NM, profile.c_str(),
                        "org.freedesktop.NetworkManager.Settings.Connection",
                        "GetSettings", nullptr);
          auto *settings = g_variant_get_child_value(reply, 0);
          if (!original_settings_) {
            original_settings_ = g_variant_ref(settings);
            original_profile_ = profile;
          }
          GVariantBuilder changed;
          g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sa{sv}}"));
          for (gsize i = 0; i < g_variant_n_children(settings); ++i) {
            auto *item = g_variant_get_child_value(settings, i);
            auto *key = g_variant_get_child_value(item, 0);
            if (std::string(g_variant_get_string(key, nullptr)) ==
                "802-11-wireless") {
              auto *values = g_variant_get_child_value(item, 1);
              GVariantDict wireless;
              g_variant_dict_init(&wireless, values);
              g_variant_dict_insert(&wireless, "hidden", "b",
                                    p.at("hidden").get<bool>());
              g_variant_builder_add(&changed, "{s@a{sv}}", "802-11-wireless",
                                    g_variant_dict_end(&wireless));
              g_variant_unref(values);
            } else
              g_variant_builder_add_value(&changed, item);
            g_variant_unref(key);
            g_variant_unref(item);
          }
          GVariantBuilder options;
          g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
          call(bus_, NM, profile,
               "org.freedesktop.NetworkManager.Settings.Connection", "Update2",
               g_variant_new("(@a{sa{sv}}u@a{sv})",
                             g_variant_builder_end(&changed), 2u,
                             g_variant_builder_end(&options)));
          g_variant_unref(settings);
          g_variant_unref(reply);
        }
        pending_active_ =
            call(bus_, NM, NMP, NM, "ActivateConnection",
                 g_variant_new("(ooo)", profile.c_str(), dev.c_str(), "/"))[0];
        pending_profile_ = profile;
      } else {
        auto ssid = p.at("ssid_bytes").get<std::vector<unsigned char>>();
        if (ssid.empty() || ssid.size() > 32)
          throw Failure("invalid_input");
        auto security = p.value("security", "wpa-psk");
        if (security != "wpa-psk" && security != "sae" && security != "open")
          throw Failure("unsupported");
        GVariantBuilder all, fields;
        g_variant_builder_init(&all, G_VARIANT_TYPE("a{sa{sv}}"));
        g_variant_builder_init(&fields, G_VARIANT_TYPE("a{sv}"));
        add(fields, "id",
            g_variant_new_string(p.value("ssid", "CT-A2000 Wi-Fi").c_str()));
        add(fields, "type", g_variant_new_string("802-11-wireless"));
        add(fields, "autoconnect", g_variant_new_boolean(true));
        section(all, "connection", fields);
        g_variant_builder_init(&fields, G_VARIANT_TYPE("a{sv}"));
        add(fields, "ssid",
            g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, ssid.data(),
                                      ssid.size(), 1));
        add(fields, "hidden", g_variant_new_boolean(p.value("hidden", false)));
        section(all, "802-11-wireless", fields);
        if (security != "open") {
          auto password = p.at("password").get<std::string>();
          if (password.size() < 8 || password.size() > 63)
            throw Failure("invalid_input");
          g_variant_builder_init(&fields, G_VARIANT_TYPE("a{sv}"));
          add(fields, "key-mgmt", g_variant_new_string(security.c_str()));
          add(fields, "psk", g_variant_new_string(password.c_str()));
          section(all, "802-11-wireless-security", fields);
        }
        for (auto family : {"ipv4", "ipv6"}) {
          g_variant_builder_init(&fields, G_VARIANT_TYPE("a{sv}"));
          add(fields, "method", g_variant_new_string("auto"));
          section(all, family, fields);
        }
        g_variant_builder_init(&fields, G_VARIANT_TYPE("a{sv}"));
        add(fields, "persist", g_variant_new_string("memory"));
        auto reply = call(
            bus_, NM, NMP, NM, "AddAndActivateConnection2",
            g_variant_new("(@a{sa{sv}}oo@a{sv})", g_variant_builder_end(&all),
                          dev.c_str(), "/", g_variant_builder_end(&fields)));
        pending_profile_ = reply[0];
        pending_active_ = reply[1];
      }
    } catch (...) {
      rollback();
      throw;
    }
    return {{"accepted", true}};
  }
  if (op.rfind("audio", 0) == 0) {
    auto objects =
        call(bus_, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager",
             "GetManagedObjects")[0];
    if (op == "audioDevices") {
      Json out = Json::array();
      for (auto &[path, interfaces] : objects.items())
        if (interfaces.contains("org.bluez.Device1")) {
          auto d = interfaces["org.bluez.Device1"];
          auto uuids = d.value("UUIDs", Json::array());
          bool audio = false;
          for (auto &u : uuids)
            if (u == "0000110b-0000-1000-8000-00805f9b34fb" ||
                u == "00001108-0000-1000-8000-00805f9b34fb")
              audio = true;
          if (audio)
            out.push_back({{"path", path},
                           {"name", d.value("Alias", "")},
                           {"paired", d.value("Paired", false)},
                           {"connected", d.value("Connected", false)}});
        }
      return {{"devices", out}};
    }
    std::shared_ptr<void> bluetooth_lease;
    if (op == "audioScan" || op == "audioPair" || op == "audioConnect" ||
        op == "audioDisconnect") {
      bool expected = false;
      if (!bluetooth_gate->compare_exchange_strong(expected, true))
        throw Failure(
            "unavailable",
            "Bluetooth adapter transition or audio operation in progress");
      bluetooth_lease = std::shared_ptr<void>(
          nullptr, [gate = bluetooth_gate](void *) { gate->store(false); });
    }
    if (op == "audioScan") {
      for (auto &[path, interfaces] : objects.items())
        if (interfaces.contains("org.bluez.Adapter1")) {
          call(bus_, "org.bluez", path, "org.bluez.Adapter1", "StartDiscovery");
          struct Scan {
            GDBusConnection *bus;
            std::string path;
            std::shared_ptr<void> lease;
          };
          auto *context = new Scan{G_DBUS_CONNECTION(g_object_ref(bus_)), path,
                                   bluetooth_lease};
          g_timeout_add_seconds(
              15,
              [](gpointer data) -> gboolean {
                auto *ctx = static_cast<Scan *>(data);
                g_dbus_connection_call(
                    ctx->bus, "org.bluez", ctx->path.c_str(),
                    "org.bluez.Adapter1", "StopDiscovery", nullptr, nullptr,
                    G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
                    [](GObject *source, GAsyncResult *result, gpointer data) {
                      std::unique_ptr<Scan> ctx(static_cast<Scan *>(data));
                      GError *error = nullptr;
                      auto *reply = g_dbus_connection_call_finish(
                          G_DBUS_CONNECTION(source), result, &error);
                      if (reply)
                        g_variant_unref(reply);
                      if (error) {
                        std::cerr << "BlueZ audio StopDiscovery failed\n";
                        g_error_free(error);
                      }
                      g_object_unref(ctx->bus);
                    },
                    ctx);
                return G_SOURCE_REMOVE;
              },
              context);
          return {{"accepted", true}};
        }
      throw Failure("unavailable");
    }
    auto path = p.at("path").get<std::string>();
    if (!objects.contains(path) || !objects[path].contains("org.bluez.Device1"))
      throw Failure("invalid_input");
    // Audio actions cannot address the companion GATT bond.
    auto uuids =
        objects[path]["org.bluez.Device1"].value("UUIDs", Json::array());
    if (std::find(uuids.begin(), uuids.end(),
                  "0000110b-0000-1000-8000-00805f9b34fb") == uuids.end())
      throw Failure("unsupported");
    if (op == "audioPair" || op == "audioConnect" || op == "audioDisconnect") {
      if (op == "audioPair") {
        std::lock_guard guard(pairing_mutex_);
        audio_pair_ = path;
      }
      // Pair may invoke our Agent1: never block the GLib callback context.
      struct AudioOperation {
        LinuxPlatform *platform;
        std::shared_ptr<void> lease;
        std::string operation;
      };
      auto *pending = new AudioOperation{this, bluetooth_lease, op};
      g_dbus_connection_call(
          bus_, "org.bluez", path.c_str(), "org.bluez.Device1",
          op == "audioPair"      ? "Pair"
          : op == "audioConnect" ? "Connect"
                                 : "Disconnect",
          nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 15000, nullptr,
          [](GObject *source, GAsyncResult *result, gpointer data) {
            std::unique_ptr<AudioOperation> pending(
                static_cast<AudioOperation *>(data));
            GError *error = nullptr;
            auto *reply = g_dbus_connection_call_finish(
                G_DBUS_CONNECTION(source), result, &error);
            if (reply)
              g_variant_unref(reply);
            if (error) {
              auto *name = g_dbus_error_get_remote_error(error);
              std::cerr << "BlueZ " << pending->operation
                        << " failed: " << (name ? name : "D-Bus failure")
                        << "\n";
              g_free(name);
              g_error_free(error);
            }
            std::lock_guard guard(pending->platform->pairing_mutex_);
            pending->platform->audio_pair_.clear();
          },
          pending);
    } else if (op == "audioSelect") {
      auto dump = Json::parse(execute({"pw-dump"}).get<std::string>());
      auto address =
          objects[path]["org.bluez.Device1"]["Address"].get<std::string>();
      bool found = false;
      std::map<std::string, std::string> device_addresses;
      auto key = [](const Json &value) {
        return value.is_string() ? value.get<std::string>() : value.dump();
      };
      for (const auto &object : dump) {
        auto info = object.value("info", Json::object());
        auto props = info.value("props", Json::object());
        if (props.contains("api.bluez5.address"))
          device_addresses[key(object.at("id"))] =
              props["api.bluez5.address"].get<std::string>();
      }
      for (auto &object : dump) {
        auto info = object.value("info", Json::object());
        auto props = info.value("props", Json::object());
        auto device_address = props.value("api.bluez5.address", "");
        if (device_address.empty() && props.contains("device.id"))
          device_address = device_addresses[key(props["device.id"])];
        if (props.value("media.class", "") == "Audio/Sink" &&
            device_address == address) {
          execute({"wpctl", "set-default",
                   std::to_string(object["id"].get<int>())});
          found = true;
          break;
        }
      }
      if (!found)
        throw Failure("unavailable");
    } else
      throw Failure("unsupported");
    return {{"accepted", true}};
  }
  throw Failure("unsupported");
}
} // namespace cta
