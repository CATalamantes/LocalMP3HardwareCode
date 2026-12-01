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
LinuxPlatform::~LinuxPlatform() { g_object_unref(bus_); }
void LinuxPlatform::rollback() {
  if (!checkpoint_.empty()) {
    try {
      call(bus_, NM, NMP, NM, "CheckpointRollback",
           g_variant_new("(o)", checkpoint_.c_str()));
    } catch (const Failure &) {
    }
    try {
      call(bus_, NM, NMP, NM, "CheckpointDestroy",
           g_variant_new("(o)", checkpoint_.c_str()));
    } catch (const Failure &) {
    }
  }
  pending_active_.clear();
  checkpoint_.clear();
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
    GVariantBuilder empty;
    g_variant_builder_init(&empty, G_VARIANT_TYPE("a{sv}"));
    try {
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
    return {{"networks", out}};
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
      out.push_back({{"uuid", c["uuid"]},
                     {"name", c["id"]},
                     {"autoconnect", c.value("autoconnect", true)}});
    }
    return {{"networks", out}};
  }
  if (op == "wifiStatus") {
    if (!pending_active_.empty() && now_ms() > pending_deadline_) {
      rollback();
    }
    if (!pending_active_.empty()) {
      auto state =
          prop(bus_, NM, pending_active_,
               "org.freedesktop.NetworkManager.Connection.Active", "State");
      if (state == 2) {
        call(bus_, NM, pending_profile_,
             "org.freedesktop.NetworkManager.Settings.Connection", "Save");
        call(bus_, NM, NMP, NM, "CheckpointDestroy",
             g_variant_new("(o)", checkpoint_.c_str()));
        pending_active_.clear();
        checkpoint_.clear();
      } else if (state == 4) {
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
    return result;
  }
  if (op == "wifiForget" || op == "wifiConnect") {
    if (!pending_active_.empty())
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
               settings["802-11-wireless"]["ssid"] == p["ssid_bytes"])
        profile = path;
    }
    if (op == "wifiForget") {
      if (profile.empty())
        throw Failure("invalid_input");
      call(bus_, NM, profile,
           "org.freedesktop.NetworkManager.Settings.Connection", "Delete");
      return {{"accepted", true}};
    }
    const gchar *devs[] = {dev.c_str(), nullptr};
    checkpoint_ = call(bus_, NM, NMP, NM, "CheckpointCreate",
                       g_variant_new("(^aouu)", devs, 90u, 2u))[0];
    pending_deadline_ = now_ms() + 90000;
    try {
      if (!profile.empty()) {
        if (p.contains("password")) {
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
          GVariantBuilder changed, credentials, options;
          g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sa{sv}}"));
          for (gsize i = 0; i < g_variant_n_children(settings); ++i) {
            auto *item = g_variant_get_child_value(settings, i);
            auto *key = g_variant_get_child_value(item, 0);
            if (std::string(g_variant_get_string(key, nullptr)) !=
                "802-11-wireless-security")
              g_variant_builder_add_value(&changed, item);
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
      try {
        call(bus_, NM, NMP, NM, "CheckpointRollback",
             g_variant_new("(o)", checkpoint_.c_str()));
      } catch (...) {
      }
      checkpoint_.clear();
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
