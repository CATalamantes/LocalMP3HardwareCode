#include "linux.hpp"
#include "networking/server.hpp"
#include <fstream>
#include <iostream>
#include <map>
namespace cta {
namespace {
constexpr auto ROOT = "/com/cta2000";
constexpr auto SERVICE = "/com/cta2000/service0";
constexpr auto COMMAND = "/com/cta2000/service0/command";
constexpr auto RESPONSE = "/com/cta2000/service0/response";
constexpr auto ENROLL = "/com/cta2000/service0/enroll";
const char *xml = R"(<node>
<interface name='org.freedesktop.DBus.ObjectManager'><method name='GetManagedObjects'><arg type='a{oa{sa{sv}}}' direction='out'/></method></interface>
<interface name='org.bluez.GattService1'><property name='UUID' type='s' access='read'/><property name='Primary' type='b' access='read'/></interface>
<interface name='org.bluez.GattCharacteristic1'><method name='ReadValue'><arg type='a{sv}' direction='in'/><arg type='ay' direction='out'/></method><method name='WriteValue'><arg type='ay' direction='in'/><arg type='a{sv}' direction='in'/></method><property name='UUID' type='s' access='read'/><property name='Service' type='o' access='read'/><property name='Flags' type='as' access='read'/></interface>
<interface name='org.bluez.LEAdvertisement1'><method name='Release'/><property name='Type' type='s' access='read'/><property name='ServiceUUIDs' type='as' access='read'/><property name='LocalName' type='s' access='read'/></interface>
<interface name='org.bluez.Agent1'><method name='Release'/><method name='Cancel'/><method name='DisplayPasskey'><arg type='o' direction='in'/><arg type='u' direction='in'/><arg type='q' direction='in'/></method><method name='RequestConfirmation'><arg type='o' direction='in'/><arg type='u' direction='in'/></method><method name='RequestAuthorization'><arg type='o' direction='in'/></method><method name='AuthorizeService'><arg type='o' direction='in'/><arg type='s' direction='in'/></method><method name='RequestPinCode'><arg type='o' direction='in'/><arg type='s' direction='out'/></method><method name='RequestPasskey'><arg type='o' direction='in'/><arg type='u' direction='out'/></method></interface>
</node>)";
struct Ble {
  Device &device;
  Trust &trust;
  LinuxPlatform &platform;
  Json config;
  GDBusNodeInfo *info;
  std::string adapter, candidate, bluez_owner;
  std::map<std::string, std::string> incoming, responses, enrollment;
  std::map<std::string, size_t> cursor;
  bool enrollment_active = false;
  std::string session;
  void status(const std::string &phase) {
    write_private(config.at("enrollment_file").get<std::string>() + ".status",
                  Json({{"session", session}, {"phase", phase}}).dump());
    std::cerr << "BLE enrollment: " << phase << "\n";
  }
  void set_adapter(const char *property, GVariant *value) {
    auto *r = dbus_call(
        platform.bus(), "org.bluez", adapter.c_str(),
        "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.bluez.Adapter1", property, value));
    g_variant_unref(r);
  }
  bool refreshing = false, advertisement_dirty = false;
  void refresh_advertisement() {
    if (refreshing || !advertisement_dirty)
      return;
    refreshing = true;
    advertisement_dirty = false;
    g_dbus_connection_call(
        platform.bus(), "org.bluez", adapter.c_str(),
        "org.bluez.LEAdvertisingManager1", "UnregisterAdvertisement",
        g_variant_new("(o)", "/com/cta2000/advertisement"), nullptr,
        G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        [](GObject *source, GAsyncResult *result, gpointer data) {
          auto *b = static_cast<Ble *>(data);
          GError *error = nullptr;
          auto *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                      result, &error);
          if (reply)
            g_variant_unref(reply);
          if (error) {
            auto *name = g_dbus_error_get_remote_error(error);
            std::cerr << "BLE advertisement unregister: "
                      << (name ? name : "D-Bus failure") << "\n";
            g_free(name);
            g_error_free(error);
          }
          GVariantBuilder options;
          g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
          g_dbus_connection_call(
              b->platform.bus(), "org.bluez", b->adapter.c_str(),
              "org.bluez.LEAdvertisingManager1", "RegisterAdvertisement",
              g_variant_new("(o@a{sv})", "/com/cta2000/advertisement",
                            g_variant_builder_end(&options)),
              nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
              [](GObject *object, GAsyncResult *result, gpointer data) {
                auto *b = static_cast<Ble *>(data);
                GError *error = nullptr;
                auto *reply = g_dbus_connection_call_finish(
                    G_DBUS_CONNECTION(object), result, &error);
                if (reply)
                  g_variant_unref(reply);
                b->refreshing = false;
                if (error) {
                  auto *name = g_dbus_error_get_remote_error(error);
                  std::cerr << "BLE advertisement refresh failed: "
                            << (name ? name : "D-Bus failure") << "\n";
                  g_free(name);
                  g_error_free(error);
                  b->advertisement_dirty = true;
                } else
                  std::cerr << "BLE advertisement refreshed\n";
              },
              b);
        },
        this);
  }
  void sync_window() {
    bool open = window();
    if (open == enrollment_active) {
      refresh_advertisement();
      return;
    }
    set_adapter("DiscoverableTimeout", g_variant_new_uint32(open ? 120 : 0));
    set_adapter("PairableTimeout", g_variant_new_uint32(open ? 120 : 0));
    set_adapter("Pairable", g_variant_new_boolean(open));
    set_adapter("Discoverable", g_variant_new_boolean(open));
    advertisement_dirty = true;
    refresh_advertisement();
    enrollment_active = open;
    std::cerr << "BLE discoverability=" << (open ? "on" : "off")
              << ", pairability=" << (open ? "on" : "off") << "\n";
  }
  bool window() {
    try {
      auto request = Json::parse(read_private(config.at("enrollment_file")));
      bool open = request.value("expires", int64_t(0)) > now_ms();
      if (open) {
        auto id = request.value(
            "session", std::to_string(request.value("expires", int64_t(0))));
        if (id != session) {
          session = id;
          candidate.clear();
          enrollment.clear();
          status("window_open");
        }
      }
      return open;
    } catch (...) {
      return false;
    }
  }
  std::string address(const std::string &path) {
    auto *value = dbus_property(platform.bus(), "org.bluez", path.c_str(),
                                "org.bluez.Device1", "Address");
    auto result = variant_json(value).get<std::string>();
    g_variant_unref(value);
    return result;
  }
  void close_window() {
    write_private(config.at("enrollment_file"), "{}");
    candidate.clear();
    sync_window();
  }
  GVariant *property(const char *path, const char *iface, const char *name) {
    if (!strcmp(iface, "org.bluez.GattService1")) {
      if (!strcmp(name, "UUID"))
        return g_variant_new_string("672ba7a0-28b1-4ab8-b94f-0551354fce00");
      if (!strcmp(name, "Primary"))
        return g_variant_new_boolean(true);
    }
    if (!strcmp(iface, "org.bluez.GattCharacteristic1")) {
      if (!strcmp(name, "UUID"))
        return g_variant_new_string(
            !strcmp(path, COMMAND)    ? "672ba7a0-28b1-4ab8-b94f-0551354fce01"
            : !strcmp(path, RESPONSE) ? "672ba7a0-28b1-4ab8-b94f-0551354fce02"
                                      : "672ba7a0-28b1-4ab8-b94f-0551354fce03");
      if (!strcmp(name, "Service"))
        return g_variant_new_object_path(SERVICE);
      if (!strcmp(name, "Flags")) {
        if (!strcmp(path, ENROLL)) {
          const gchar *flags[] = {"read", "write", "secure-read",
                                  "secure-write", nullptr};
          return g_variant_new_strv(flags, -1);
        }
        const gchar *flags[] = {
            !strcmp(path, COMMAND) ? "write" : "read",
            !strcmp(path, COMMAND) ? "secure-write" : "secure-read", nullptr};
        return g_variant_new_strv(flags, -1);
      }
    }
    if (!strcmp(iface, "org.bluez.LEAdvertisement1")) {
      if (!strcmp(name, "Type"))
        return g_variant_new_string("peripheral");
      if (!strcmp(name, "LocalName"))
        return g_variant_new_string("CT-A2000");
      if (!strcmp(name, "ServiceUUIDs")) {
        const gchar *values[] = {"672ba7a0-28b1-4ab8-b94f-0551354fce00",
                                 nullptr};
        return g_variant_new_strv(values, -1);
      }
    }
    return nullptr;
  }
  void reply_page(const std::string &addr, std::string &result,
                  GDBusMethodInvocation *invocation) {
    auto &position = cursor[addr];
    if (result.empty() || position >= result.size())
      throw Failure("unavailable");
    size_t count = std::min<size_t>(19, result.size() - position);
    std::vector<unsigned char> bytes;
    bytes.push_back(position + count == result.size() ? 1 : 0);
    bytes.insert(bytes.end(), result.begin() + position,
                 result.begin() + position + count);
    position += count;
    auto *value = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, bytes.data(),
                                            bytes.size(), 1);
    g_dbus_method_invocation_return_value(invocation,
                                          g_variant_new("(@ay)", value));
  }
  void method(const char *path, const char *iface, const char *method,
              GVariant *parameters, GDBusMethodInvocation *invocation) {
    if (!strcmp(iface, "org.freedesktop.DBus.ObjectManager")) {
      GVariantBuilder objects;
      g_variant_builder_init(&objects, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
      for (const char *node : {SERVICE, COMMAND, RESPONSE, ENROLL}) {
        bool service = !strcmp(node, SERVICE);
        auto *interface = service ? "org.bluez.GattService1"
                                  : "org.bluez.GattCharacteristic1";
        GVariantBuilder interfaces, props;
        g_variant_builder_init(&interfaces, G_VARIANT_TYPE("a{sa{sv}}"));
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        for (auto name :
             service ? std::vector<const char *>{"UUID", "Primary"}
                     : std::vector<const char *>{"UUID", "Service", "Flags"})
          g_variant_builder_add(&props, "{sv}", name,
                                property(node, interface, name));
        g_variant_builder_add(&interfaces, "{s@a{sv}}", interface,
                              g_variant_builder_end(&props));
        g_variant_builder_add(&objects, "{o@a{sa{sv}}}", node,
                              g_variant_builder_end(&interfaces));
      }
      g_dbus_method_invocation_return_value(
          invocation,
          g_variant_new("(@a{oa{sa{sv}}})", g_variant_builder_end(&objects)));
      return;
    }
    if (!strcmp(iface, "org.bluez.LEAdvertisement1")) {
      g_dbus_method_invocation_return_value(invocation, nullptr);
      return;
    }
    if (!strcmp(iface, "org.bluez.Agent1")) {
      if (!strcmp(method, "Cancel") || !strcmp(method, "Release")) {
        // BlueZ also cancels passkey display after a successful pairing.
        // Enrollment still requires the secure-read permission and Paired.
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
      auto *peerValue = g_variant_get_child_value(parameters, 0);
      std::string peer = g_variant_get_string(peerValue, nullptr);
      g_variant_unref(peerValue);
      auto addr = address(peer);
      std::cerr << "BlueZ agent callback: " << method << "\n";
      if (!strcmp(method, "DisplayPasskey") && window()) {
        auto *value = g_variant_get_child_value(parameters, 1);
        auto passkey = g_variant_get_uint32(value);
        g_variant_unref(value);
        char text[7];
        snprintf(text, sizeof text, "%06u", passkey);
        candidate = addr;
        status("passkey_available");
        write_private(config.at("passkey_file"), text);
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
      if ((!strcmp(method, "AuthorizeService") && trust.companion(addr)) ||
          ((!strcmp(method, "RequestAuthorization") ||
            !strcmp(method, "AuthorizeService")) &&
           platform.audio_pairing(peer))) {
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
      // Classic audio pairing is handled by an explicit audioPair operation;
      // it never authorizes GATT enrollment. No anonymous companion pairing.
      throw Failure("forbidden");
    }
    bool writing = !strcmp(method, "WriteValue");
    auto *opts = g_variant_get_child_value(parameters, writing ? 1 : 0);
    const gchar *peer = nullptr;
    g_variant_lookup(opts, "device", "&o", &peer);
    guint16 offset = 0;
    g_variant_lookup(opts, "offset", "q", &offset);
    std::string peerPath = peer ? peer : "";
    g_variant_unref(opts);
    if (peerPath.empty())
      throw Failure("forbidden");
    auto addr = address(peerPath);
    if (!strcmp(path, ENROLL)) {
      if (writing) {
        auto *bytes = g_variant_get_child_value(parameters, 0);
        gsize size = 0;
        auto *value = static_cast<const unsigned char *>(
            g_variant_get_fixed_array(bytes, &size, 1));
        bool valid = size == 1 && value[0] == 0 && offset == 0;
        g_variant_unref(bytes);
        if (!valid || (!window() && !trust.companion(addr)))
          throw Failure("forbidden");
        if (!trust.companion(addr) && addr != candidate)
          throw Failure("forbidden");
        if (enrollment.count(addr) &&
            !trust.authenticate(Json::parse(enrollment[addr])
                                    .at("credential")
                                    .get<std::string>()))
          enrollment.erase(addr);
        cursor[addr] = 0;
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
      if (!enrollment.count(addr)) {
        if (offset != 0 ||
            (!trust.companion(addr) && (!window() || addr != candidate)))
          throw Failure("forbidden");
        auto *paired =
            dbus_property(platform.bus(), "org.bluez", peerPath.c_str(),
                          "org.bluez.Device1", "Paired");
        bool ok = g_variant_get_boolean(paired);
        g_variant_unref(paired);
        if (!ok)
          throw Failure("forbidden");
        std::ifstream file(config.at("certificate").get<std::string>());
        std::string cert{std::istreambuf_iterator<char>(file), {}};
        enrollment[addr] = trust
                               .enroll(addr, cert, config.at("device_id"),
                                       config.at("base_uri"))
                               .dump();
        cursor[addr] = 0;
        status("transferring_credentials");
      }
      auto &result = enrollment[addr];
      reply_page(addr, result, invocation);
      if (cursor[addr] >= result.size()) {
        status("credentials_delivered");
        close_window();
      }
      return;
    }
    if (!trust.companion(addr) && (writing || !responses.count(addr)))
      throw Failure("forbidden");
    if (writing) {
      if (strcmp(path, COMMAND))
        throw Failure("forbidden");
      auto *bytes = g_variant_get_child_value(parameters, 0);
      gsize length = 0;
      auto *data = static_cast<const char *>(
          g_variant_get_fixed_array(bytes, &length, 1));
      auto &buffer = incoming[addr];
      // Each fragment begins with 0=start or 1=continuation, then
      // 0=more/1=last.
      if (length < 2 || data[0] < 0 || data[0] > 1 || data[1] < 0 ||
          data[1] > 1) {
        g_variant_unref(bytes);
        throw Failure("invalid_input");
      }
      if (data[0] == 0)
        buffer.clear();
      if (buffer.size() + length - 2 > 16384) {
        buffer.clear();
        g_variant_unref(bytes);
        throw Failure("invalid_input");
      }
      buffer.append(data + 2, length - 2);
      if (data[1] == 1) {
        try {
          auto request = Json::parse(buffer);
          if (request.value("operation", "") == "revokeTrust") {
            trust.revoke();
            responses[addr] = Json({{"protocol_version", 1},
                                    {"request_id", request.at("request_id")},
                                    {"result", {{"accepted", true}}}})
                                  .dump();
          } else
            responses[addr] = device.request(request, true).dump();
          cursor[addr] = 0;
        } catch (...) {
          buffer.clear();
          g_variant_unref(bytes);
          throw Failure("invalid_input");
        }
        buffer.clear();
      }
      g_variant_unref(bytes);
      g_dbus_method_invocation_return_value(invocation, nullptr);
    } else {
      auto &result = responses[addr];
      reply_page(addr, result, invocation);
    }
  }
};
} // namespace
void run_ble(Device &device, Trust &trust, LinuxPlatform &platform,
             const Json &config) {
  // Lifetime is the process lifetime, matching BlueZ registrations.
  auto *ble = new Ble{device, trust, platform, config,
                      g_dbus_node_info_new_for_xml(xml, nullptr)};
  auto *owner = dbus_call(platform.bus(), "org.freedesktop.DBus",
                          "/org/freedesktop/DBus", "org.freedesktop.DBus",
                          "GetNameOwner", g_variant_new("(s)", "org.bluez"));
  ble->bluez_owner = variant_json(owner)[0].get<std::string>();
  g_variant_unref(owner);
  static const GDBusInterfaceVTable vtable = {
      [](GDBusConnection *, const gchar *sender, const gchar *path,
         const gchar *iface, const gchar *method, GVariant *args,
         GDBusMethodInvocation *invocation, gpointer p) {
        try {
          if (!sender || static_cast<Ble *>(p)->bluez_owner != sender)
            throw Failure("forbidden");
          static_cast<Ble *>(p)->method(path, iface, method, args, invocation);
        } catch (const std::exception &error) {
          const auto *failure = dynamic_cast<const Failure *>(&error);
          std::cerr << "BLE " << iface << "." << method << " failed: "
                    << (failure ? failure->what()
                                : "invalid or unexpected request")
                    << "\n";
          g_dbus_method_invocation_return_dbus_error(
              invocation, "org.bluez.Error.NotAuthorized",
              "Operation unavailable or unauthorized");
        }
      },
      [](GDBusConnection *, const gchar *, const gchar *path,
         const gchar *iface, const gchar *name, GError **,
         gpointer p) -> GVariant * {
        return static_cast<Ble *>(p)->property(path, iface, name);
      },
      nullptr,
      {nullptr}};
  for (auto pair : std::vector<std::pair<const char *, const char *>>{
           {ROOT, "org.freedesktop.DBus.ObjectManager"},
           {SERVICE, "org.bluez.GattService1"},
           {COMMAND, "org.bluez.GattCharacteristic1"},
           {RESPONSE, "org.bluez.GattCharacteristic1"},
           {ENROLL, "org.bluez.GattCharacteristic1"},
           {"/com/cta2000/advertisement", "org.bluez.LEAdvertisement1"},
           {"/com/cta2000/agent", "org.bluez.Agent1"}}) {
    GError *error = nullptr;
    if (!g_dbus_connection_register_object(
            platform.bus(), pair.first,
            g_dbus_node_info_lookup_interface(ble->info, pair.second), &vtable,
            ble, nullptr, &error)) {
      if (error)
        g_error_free(error);
      throw Failure("unavailable");
    }
  }
  auto *raw =
      dbus_call(platform.bus(), "org.bluez", "/",
                "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
  auto objects = variant_json(raw)[0];
  g_variant_unref(raw);
  for (auto &[path, interfaces] : objects.items())
    if (interfaces.contains("org.bluez.GattManager1") &&
        interfaces.contains("org.bluez.LEAdvertisingManager1")) {
      ble->adapter = path;
      break;
    }
  if (ble->adapter.empty())
    throw Failure("unsupported");
  // Clear stale manual settings at boot; a live enrollment file reopens them.
  ble->set_adapter("Discoverable", g_variant_new_boolean(false));
  ble->set_adapter("Pairable", g_variant_new_boolean(false));
  auto registerObject = [&](const char *iface, const char *method,
                            const char *path) {
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
    auto *reply = dbus_call(
        platform.bus(), "org.bluez", ble->adapter.c_str(), iface, method,
        g_variant_new("(o@a{sv})", path, g_variant_builder_end(&options)));
    g_variant_unref(reply);
  };
  registerObject("org.bluez.GattManager1", "RegisterApplication", ROOT);
  registerObject("org.bluez.LEAdvertisingManager1", "RegisterAdvertisement",
                 "/com/cta2000/advertisement");
  auto *reply =
      dbus_call(platform.bus(), "org.bluez", "/org/bluez",
                "org.bluez.AgentManager1", "RegisterAgent",
                g_variant_new("(os)", "/com/cta2000/agent", "DisplayOnly"));
  g_variant_unref(reply);
  reply = dbus_call(platform.bus(), "org.bluez", "/org/bluez",
                    "org.bluez.AgentManager1", "RequestDefaultAgent",
                    g_variant_new("(o)", "/com/cta2000/agent"));
  g_variant_unref(reply);
  g_timeout_add_seconds(
      1,
      [](gpointer data) -> gboolean {
        auto *b = static_cast<Ble *>(data);
        try {
          b->sync_window();
        } catch (const std::exception &error) {
          std::cerr << "BLE enrollment state update failed: " << error.what()
                    << "\n";
        }
        return G_SOURCE_CONTINUE;
      },
      ble);
}
} // namespace cta
