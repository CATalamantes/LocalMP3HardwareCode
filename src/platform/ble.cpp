#include "linux.hpp"
#include "networking/server.hpp"
#include <deque>
#include <fstream>
#include <functional>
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
  static constexpr auto UUID = "672ba7a0-28b1-4ab8-b94f-0551354fce00";
  static constexpr auto ADV = "/com/cta2000/advertisement";
  struct Operation {
    std::string path, interface, method;
    Json value;
  };
  std::deque<Operation> operations;
  bool enrollment_active = false, desired_open = false, transitioning = false;
  bool agent_registered = false, gatt_registered = false, gatt_verified = false,
       advertised = false;
  bool cleanup = false, halted = false, ready = false, gate_held = false,
       reset_gatt = false;
  bool advertisement_uncertain = false, gatt_uncertain = false,
       agent_uncertain = false;
  unsigned recoveries = 0;
  unsigned generation = 0, attempt = 0;
  int64_t waiting_since = 0;
  std::string session, phase, last_error;
  void status(const std::string &next, const std::string &detail = "") {
    phase = next;
    try {
      write_private(
          config.at("enrollment_file").get<std::string>() + ".status",
          Json({{"session", session}, {"phase", next}, {"detail", detail}})
              .dump());
    } catch (...) {
      std::cerr << "BLE: could not write private enrollment status\n";
    }
    std::cerr << "BLE enrollment: " << next;
    if (!detail.empty())
      std::cerr << " (" << detail << ")";
    std::cerr << "\n";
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
          halted = false;
          recoveries = 0;
          status("preparing");
        }
      }
      return open;
    } catch (...) {
      return false;
    }
  }
  using Completion = std::function<void(GVariant *, GError *)>;
  void request(const std::string &path, const std::string &interface,
               const std::string &method, GVariant *args, Completion complete) {
    struct Pending {
      Ble *ble;
      unsigned generation;
      Completion complete;
    };
    auto *pending = new Pending{this, generation, std::move(complete)};
    g_dbus_connection_call(
        platform.bus(), bluez_owner.c_str(), path.c_str(), interface.c_str(),
        method.c_str(), args, nullptr, G_DBUS_CALL_FLAGS_NONE, 5000, nullptr,
        [](GObject *source, GAsyncResult *result, gpointer data) {
          std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
          GError *error = nullptr;
          auto *reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                      result, &error);
          if (pending->generation == pending->ble->generation) {
            try {
              pending->complete(reply, error);
            } catch (const std::exception &) {
              pending->ble->failed("invalid BlueZ lifecycle response", false);
            }
          }
          if (reply)
            g_variant_unref(reply);
          if (error)
            g_error_free(error);
        },
        pending);
  }
  void later(unsigned delay, std::function<void()> work) {
    struct Timer {
      Ble *ble;
      unsigned generation;
      std::function<void()> work;
    };
    g_timeout_add_full(
        G_PRIORITY_DEFAULT, delay,
        [](gpointer data) -> gboolean {
          auto *timer = static_cast<Timer *>(data);
          if (timer->generation == timer->ble->generation)
            timer->work();
          return G_SOURCE_REMOVE;
        },
        new Timer{this, generation, std::move(work)},
        [](gpointer data) { delete static_cast<Timer *>(data); });
  }
  void release_gate() {
    if (gate_held) {
      platform.bluetooth_gate->store(false);
      gate_held = false;
    }
  }
  void failed(const std::string &reason, bool retryable) {
    auto label = operations.empty()
                     ? std::string("lifecycle")
                     : operations.front().interface + "." +
                           operations.front().method +
                           (operations.front().value.is_null()
                                ? ""
                                : "=" + operations.front().value.dump());
    std::cerr << "BLE " << label << " attempt " << attempt
              << " failed: " << reason << "\n";
    if (retryable && attempt < 3) {
      later(attempt == 1 ? 250 : 1000, [this] { execute(); });
      return;
    }
    last_error = label + ": " + reason;
    ready = enrollment_active = false;
    candidate.clear();
    if (!cleanup) {
      status("failed", last_error);
      try {
        write_private(config.at("enrollment_file"), "{}");
      } catch (...) {
      }
      operations.clear();
      cleanup = true;
      if (adapter.empty()) {
        finish();
        return;
      }
      if (advertised || advertisement_uncertain)
        operations.push_back({adapter, "org.bluez.LEAdvertisingManager1",
                              "UnregisterAdvertisement", nullptr});
      operations.push_back(
          {adapter, "org.bluez.Adapter1", "Discoverable", false});
      operations.push_back({adapter, "org.bluez.Adapter1", "Pairable", false});
      // Keep bonded BLE recovery if the GATT application is still present.
      if (gatt_verified)
        operations.push_back({adapter, "org.bluez.LEAdvertisingManager1",
                              "RegisterAdvertisement", nullptr});
      attempt = 0;
      execute();
    } else {
      operations.pop_front();
      status("cleanup_failed", last_error);
      attempt = 0;
      if (operations.empty())
        finish();
      else
        execute();
    }
  }
  bool error(GError *error) {
    if (!error)
      return false;
    auto *raw = g_dbus_error_get_remote_error(error);
    std::string name = raw ? raw : "D-Bus transport failure";
    g_free(raw);
    // These calls carry only BlueZ adapter/registration arguments, no secrets.
    std::string detail = name + ": " + error->message;
    bool transient =
        name.find("Busy") != std::string::npos ||
        name.find("InProgress") != std::string::npos ||
        (name.find("Failed") != std::string::npos &&
         detail.find("Busy") != std::string::npos) ||
        g_error_matches(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT) ||
        g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY) ||
        g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_TIMEOUT);
    failed(detail, transient);
    return true;
  }
  void done() {
    operations.pop_front();
    attempt = 0;
    if (operations.empty())
      finish();
    else
      execute();
  }
  void finish() {
    if (!cleanup && (!gatt_verified || !advertised || !agent_registered)) {
      failed("registration was lost before BLE readiness", false);
      return;
    }
    transitioning = false;
    release_gate();
    if (cleanup) {
      halted = true;
      cleanup = false;
      if (phase != "cleanup_failed")
        status("failed", last_error);
      return;
    }
    ready = true;
    enrollment_active = desired_open;
    std::cerr << "BLE ready: GATT UUID=" << UUID
              << ", advertisement registered, enrollment=" << enrollment_active
              << "\n";
    if (enrollment_active && window())
      status("ready");
    else if (phase != "credentials_delivered" && phase != "failed" &&
             phase != "cleanup_failed" && !session.empty())
      status("closed");
    sync_window();
  }
  void property(Operation op) {
    request(
        op.path, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.bluez.Adapter1", op.method.c_str()),
        [this, op](GVariant *reply, GError *err) {
          if (error(err))
            return;
          if (variant_json(reply)[0] == op.value) {
            done();
            return;
          }
          GVariant *value =
              op.value.is_boolean()
                  ? g_variant_new_boolean(op.value.get<bool>())
                  : g_variant_new_uint32(op.value.get<uint32_t>());
          request(
              op.path, "org.freedesktop.DBus.Properties", "Set",
              g_variant_new("(ssv)", "org.bluez.Adapter1", op.method.c_str(),
                            value),
              [this, op](GVariant *, GError *err) {
                if (error(err))
                  return;
                request(
                    op.path, "org.freedesktop.DBus.Properties", "Get",
                    g_variant_new("(ss)", "org.bluez.Adapter1",
                                  op.method.c_str()),
                    [this, op](GVariant *reply, GError *err) {
                      if (error(err))
                        return;
                      if (variant_json(reply)[0] != op.value) {
                        failed(
                            "adapter readback has not reached requested value",
                            true);
                        return;
                      }
                      done();
                    });
              });
        });
  }
  void execute() {
    if (operations.empty()) {
      finish();
      return;
    }
    ++attempt;
    auto op = operations.front();
    if (op.interface == "org.bluez.Adapter1") {
      property(op);
      return;
    }
    // A timed-out registration may have succeeded in BlueZ. Remove only our
    // own object before retrying; AlreadyExists is not readiness evidence.
    bool uncertain = op.method == "RegisterAdvertisement"
                         ? advertisement_uncertain
                     : op.method == "RegisterApplication" ? gatt_uncertain
                     : op.method == "RegisterAgent"       ? agent_uncertain
                                                          : false;
    if (uncertain) {
      auto unregister =
          op.method == "RegisterAdvertisement" ? "UnregisterAdvertisement"
          : op.method == "RegisterApplication" ? "UnregisterApplication"
                                               : "UnregisterAgent";
      auto path = op.method == "RegisterAdvertisement" ? ADV
                  : op.method == "RegisterApplication" ? ROOT
                                                       : "/com/cta2000/agent";
      request(op.path, op.interface, unregister, g_variant_new("(o)", path),
              [this, op](GVariant *, GError *err) {
                bool absent = false;
                if (err) {
                  auto *raw = g_dbus_error_get_remote_error(err);
                  absent =
                      raw && std::string(raw) == "org.bluez.Error.DoesNotExist";
                  g_free(raw);
                }
                if (!absent && error(err))
                  return;
                if (op.method == "RegisterAdvertisement") {
                  advertisement_uncertain = false;
                  advertised = false;
                }
                if (op.method == "RegisterApplication") {
                  gatt_uncertain = false;
                  gatt_registered = false;
                  gatt_verified = false;
                }
                if (op.method == "RegisterAgent") {
                  agent_uncertain = false;
                  agent_registered = false;
                }
                --attempt;
                execute();
              });
      return;
    }
    GVariant *args = nullptr;
    if (op.method == "GetManagedObjects") {
      request("/", op.interface, op.method, nullptr,
              [this](GVariant *reply, GError *err) {
                if (error(err))
                  return;
                auto objects = variant_json(reply)[0];
                adapter.clear();
                for (auto &[path, interfaces] : objects.items())
                  if (interfaces.contains("org.bluez.GattManager1") &&
                      interfaces.contains("org.bluez.LEAdvertisingManager1")) {
                    adapter = path;
                    break;
                  }
                if (adapter.empty()) {
                  failed("no GATT/advertising-capable adapter", false);
                  return;
                }
                operations.pop_front();
                attempt = 0;
                prepare();
              });
      return;
    }
    if (op.method == "VerifyGatt") {
      request(
          adapter, "org.freedesktop.DBus.Properties", "Get",
          g_variant_new("(ss)", "org.bluez.Adapter1", "UUIDs"),
          [this](GVariant *reply, GError *err) {
            if (error(err))
              return;
            auto uuids = variant_json(reply)[0];
            if (std::find(uuids.begin(), uuids.end(), UUID) == uuids.end()) {
              failed(
                  "registered service UUID is absent from active GATT database",
                  true);
              return;
            }
            gatt_verified = true;
            done();
          });
      return;
    }
    if (op.method == "RegisterAgent")
      args = g_variant_new("(os)", "/com/cta2000/agent", "DisplayOnly");
    else if (op.method == "RequestDefaultAgent")
      args = g_variant_new("(o)", "/com/cta2000/agent");
    else if (op.method == "UnregisterAdvertisement")
      args = g_variant_new("(o)", ADV);
    else if (op.method == "UnregisterApplication")
      args = g_variant_new("(o)", ROOT);
    else {
      GVariantBuilder options;
      g_variant_builder_init(&options, G_VARIANT_TYPE("a{sv}"));
      args = g_variant_new("(o@a{sv})",
                           op.method == "RegisterApplication" ? ROOT : ADV,
                           g_variant_builder_end(&options));
    }
    if (op.method == "RegisterAdvertisement")
      advertisement_uncertain = true;
    if (op.method == "RegisterApplication")
      gatt_uncertain = true;
    if (op.method == "RegisterAgent")
      agent_uncertain = true;
    request(op.path, op.interface, op.method, args,
            [this, op](GVariant *, GError *err) {
              // Idempotent cleanup only; AlreadyExists is not registration
              // proof.
              if (err && (op.method == "UnregisterAdvertisement" ||
                          op.method == "UnregisterApplication")) {
                auto *raw = g_dbus_error_get_remote_error(err);
                std::string name = raw ? raw : "";
                g_free(raw);
                if (name == "org.bluez.Error.DoesNotExist") {
                  if (op.method == "UnregisterAdvertisement") {
                    advertised = false;
                    advertisement_uncertain = false;
                  } else {
                    reset_gatt = false;
                    gatt_uncertain = false;
                  }
                  done();
                  return;
                }
              }
              if (error(err))
                return;
              if (op.method == "RegisterAgent") {
                agent_registered = true;
                agent_uncertain = false;
              }
              if (op.method == "RegisterApplication") {
                gatt_registered = true;
                gatt_uncertain = false;
              }
              if (op.method == "UnregisterApplication") {
                gatt_registered = false;
                reset_gatt = false;
                gatt_uncertain = false;
              }
              if (op.method == "RegisterAdvertisement") {
                advertised = true;
                advertisement_uncertain = false;
              }
              if (op.method == "UnregisterAdvertisement") {
                advertised = false;
                advertisement_uncertain = false;
              }

              done();
            });
  }
  void prepare() {
    if (!agent_registered)
      operations.push_back(
          {"/org/bluez", "org.bluez.AgentManager1", "RegisterAgent", nullptr});
    operations.push_back({"/org/bluez", "org.bluez.AgentManager1",
                          "RequestDefaultAgent", nullptr});
    if (reset_gatt)
      operations.push_back({adapter, "org.bluez.GattManager1",
                            "UnregisterApplication", nullptr});
    if (!gatt_registered)
      operations.push_back(
          {adapter, "org.bluez.GattManager1", "RegisterApplication", nullptr});
    operations.push_back(
        {adapter, "org.bluez.GattManager1", "VerifyGatt", nullptr});
    if (advertised)
      operations.push_back({adapter, "org.bluez.LEAdvertisingManager1",
                            "UnregisterAdvertisement", nullptr});
    // Timeout writes while Discoverable=true trigger hidden asynchronous mode
    // changes in BlueZ 5.66. Configure timeouts only after verified shutdown.
    operations.push_back(
        {adapter, "org.bluez.Adapter1", "Discoverable", false});
    if (desired_open) {
      operations.push_back(
          {adapter, "org.bluez.Adapter1", "PairableTimeout", 120});
      operations.push_back(
          {adapter, "org.bluez.Adapter1", "DiscoverableTimeout", 120});
    }
    operations.push_back(
        {adapter, "org.bluez.Adapter1", "Pairable", desired_open});
    if (desired_open)
      operations.push_back(
          {adapter, "org.bluez.Adapter1", "Discoverable", true});
    operations.push_back({adapter, "org.bluez.LEAdvertisingManager1",
                          "RegisterAdvertisement", nullptr});
    execute();
  }
  void sync_window() {
    bool open = window();
    if (transitioning || halted)
      return;
    if (bluez_owner.empty()) {
      if (open) {
        halted = true;
        status("failed", "BlueZ is unavailable; enrollment was not prepared");
        try {
          write_private(config.at("enrollment_file"), "{}");
        } catch (...) {
        }
      }
      return;
    }
    if (ready && open == enrollment_active)
      return;
    bool expected = false;
    if (!platform.bluetooth_gate->compare_exchange_strong(expected, true)) {
      if (!waiting_since)
        waiting_since = now_ms();
      if (now_ms() - waiting_since > 20000) {
        halted = true;
        status("failed",
               "Bluetooth audio operation did not finish within 20 seconds");
        try {
          write_private(config.at("enrollment_file"), "{}");
        } catch (...) {
        }
      }
      return;
    }
    waiting_since = 0;
    gate_held = true;
    transitioning = true;
    desired_open = open;
    ready = false;
    cleanup = false;
    attempt = 0;
    operations.clear();
    operations.push_back({"/", "org.freedesktop.DBus.ObjectManager",
                          "GetManagedObjects", nullptr});
    execute();
  }
  void lost(const std::string &reason) {
    ++generation;
    operations.clear();
    transitioning = false;
    ready = false;
    enrollment_active = false;
    candidate.clear();
    enrollment.clear();
    agent_registered = gatt_registered = gatt_verified = advertised = false;
    reset_gatt = false;
    advertisement_uncertain = gatt_uncertain = agent_uncertain = false;
    recoveries = 0;
    release_gate();
    halted = false;
    if (!session.empty()) {
      status("failed", reason);
      try {
        write_private(config.at("enrollment_file"), "{}");
      } catch (...) {
      }
    }
  }
  void recover(const std::string &reason, bool missing_gatt) {
    if (halted || transitioning)
      return;
    ++generation;
    ready = false;
    candidate.clear();
    enrollment.clear();
    if (!session.empty()) {
      status("failed", reason);
      try {
        write_private(config.at("enrollment_file"), "{}");
      } catch (...) {
      }
    }
    if (++recoveries > 3) {
      halted = true;
      status("failed", "registration recovery budget exhausted: " + reason);
      return;
    }
    if (missing_gatt) {
      gatt_registered = gatt_verified = false;
      reset_gatt = true;
    }
    sync_window();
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
    enrollment_active = true; // force the asynchronous closed transition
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
      // An expected unregister owns this transition; otherwise recover once.
      advertised = false;
      if (!transitioning)
        recover("advertisement released by BlueZ", false);
      g_dbus_method_invocation_return_value(invocation, nullptr);
      return;
    }
    if (!strcmp(iface, "org.bluez.Agent1")) {
      if (!strcmp(method, "Cancel") || !strcmp(method, "Release")) {
        if (!strcmp(method, "Release")) {
          agent_registered = false;
          if (!transitioning)
            recover("agent released by BlueZ", false);
        }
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
      if (!strcmp(method, "DisplayPasskey") && window() && enrollment_active &&
          ready) {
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
        if (!valid || ((!window() || !enrollment_active || !ready) &&
                       !trust.companion(addr)))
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
            (!trust.companion(addr) &&
             (!window() || !enrollment_active || !ready || addr != candidate)))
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
  // Every lifecycle callback belongs to the GLib context, including owner
  // discovery. Do not pin the BlueZ unique owner across daemon restarts.
  g_main_context_invoke(
      nullptr,
      [](gpointer data) -> gboolean {
        auto *ble = static_cast<Ble *>(data);
        g_bus_watch_name_on_connection(
            ble->platform.bus(), "org.bluez", G_BUS_NAME_WATCHER_FLAGS_NONE,
            [](GDBusConnection *, const gchar *, const gchar *owner,
               gpointer data) {
              auto *b = static_cast<Ble *>(data);
              b->lost("BlueZ owner changed");
              b->bluez_owner = owner;
              b->sync_window();
            },
            [](GDBusConnection *, const gchar *, gpointer data) {
              auto *b = static_cast<Ble *>(data);
              b->lost("BlueZ is unavailable");
              b->bluez_owner.clear();
            },
            ble, nullptr);
        g_dbus_connection_signal_subscribe(
            ble->platform.bus(), "org.bluez", "org.freedesktop.DBus.Properties",
            "PropertiesChanged", nullptr, "org.bluez.Adapter1",
            G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection *, const gchar *, const gchar *path,
               const gchar *, const gchar *, GVariant *args, gpointer data) {
              auto *b = static_cast<Ble *>(data);
              if (b->adapter != path || b->halted)
                return;
              auto changed = variant_json(args)[1];
              if (changed.contains("UUIDs")) {
                auto uuids = changed["UUIDs"];
                if (std::find(uuids.begin(), uuids.end(), Ble::UUID) ==
                    uuids.end()) {
                  b->gatt_verified = false;
                  if (!b->transitioning)
                    b->recover("local GATT UUID disappeared", true);
                }
              }
              if (!b->transitioning && b->enrollment_active &&
                  ((changed.contains("Discoverable") &&
                    changed["Discoverable"] == false) ||
                   (changed.contains("Pairable") &&
                    changed["Pairable"] == false)))
                b->recover("enrollment adapter mode was lost", false);
            },
            ble, nullptr);
        g_dbus_connection_signal_subscribe(
            ble->platform.bus(), "org.bluez",
            "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", nullptr,
            nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection *, const gchar *, const gchar *, const gchar *,
               const gchar *, GVariant *args, gpointer data) {
              auto *b = static_cast<Ble *>(data);
              if (variant_json(args)[0] == b->adapter) {
                bool agent = b->agent_registered;
                b->lost("Bluetooth adapter removed");
                b->agent_registered = agent;
                b->halted = true; // wait for a capable adapter, not a
                                  // one-second retry loop
              }
            },
            ble, nullptr);
        g_dbus_connection_signal_subscribe(
            ble->platform.bus(), "org.bluez",
            "org.freedesktop.DBus.ObjectManager", "InterfacesAdded", nullptr,
            nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
            [](GDBusConnection *, const gchar *, const gchar *, const gchar *,
               const gchar *, GVariant *args, gpointer data) {
              auto *b = static_cast<Ble *>(data);
              auto interfaces = variant_json(args)[1];
              if (interfaces.contains("org.bluez.GattManager1") &&
                  interfaces.contains("org.bluez.LEAdvertisingManager1") &&
                  !b->ready && !b->transitioning) {
                b->halted = false;
                b->sync_window();
              }
            },
            ble, nullptr);
        g_timeout_add_seconds(
            1,
            [](gpointer data) -> gboolean {
              static_cast<Ble *>(data)->sync_window();
              return G_SOURCE_CONTINUE;
            },
            ble);
        return G_SOURCE_REMOVE;
      },
      ble);
}
} // namespace cta
