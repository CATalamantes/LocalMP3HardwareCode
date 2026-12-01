#include "networking/server.hpp"
#include "platform/linux.hpp"
#include <fstream>
#include <glib-unix.h>
#include <iostream>
#include <memory>
#include <thread>
int main(int argc, char **argv) {
  using namespace cta;
  try {
    bool enrolling = argc == 3 && std::string(argv[1]) == "--enroll";
    if (argc != 2 && !enrolling) {
      std::cerr << "Usage: cta2000 [--enroll] config.json\n";
      return 2;
    }
    auto config = Json::parse(read_private(argv[enrolling ? 2 : 1]));
    read_private(config.at("private_key"));
    if (enrolling) {
      if (!config.value("development_enrollment", false))
        throw Failure("forbidden");
      auto expires = now_ms() + 120000;
      auto session = identifier();
      auto passkey = config.at("passkey_file").get<std::string>();
      if (fs::exists(passkey))
        fs::remove(passkey);
      write_private(config.at("enrollment_file"),
                    Json({{"expires", expires}, {"session", session}}).dump());
      std::cout
          << "Enrollment open for 120 seconds. In the Windows app, discover "
             "CT-A2000 and select Enroll; Windows will request the passkey.\n"
          << std::flush;
      std::string shown, shownPhase;
      while (now_ms() < expires) {
        auto statusPath =
            config.at("enrollment_file").get<std::string>() + ".status";
        if (fs::exists(statusPath)) {
          auto state = Json::parse(read_private(statusPath));
          auto phase = state.value("phase", "");
          if (state.value("session", "") == session && phase != shownPhase) {
            std::cout << "Enrollment status: " << phase << "\n" << std::flush;
            shownPhase = phase;
          }
        }
        if (fs::exists(passkey)) {
          auto value = read_private(passkey);
          if (value != shown) {
            std::cout << "Windows pairing passkey: " << value << "\n"
                      << std::flush;
            shown = value;
          }
        }
        auto window = Json::parse(read_private(config.at("enrollment_file")));
        if (!window.contains("expires")) {
          std::cout << "Credentials delivered to companion. Finish saving "
                       "trust in the Windows app.\n";
          return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
      write_private(config.at("enrollment_file"), "{}");
      std::cout << "Enrollment window closed.\n";
      return 0;
    }
    fs::create_directories(config.at("music_directory").get<std::string>());
    Library library(config.at("database"), config.at("music_directory"));
    library.scan();
    GstAudio audio(config.value("audio_sink", "pipewiresink"));
    std::unique_ptr<LinuxPlatform> platform;
    if (config.value("linux_services", true))
      platform = std::make_unique<LinuxPlatform>();
    Trust trust(config.at("trust_file"));
    Device device(library, audio, config.at("device_id"), platform.get());
    std::atomic_bool running{true};
    auto *loop = g_main_loop_new(nullptr, false);
    struct Context {
      Device *device;
      LinuxPlatform *platform;
      std::atomic_bool *running;
      GMainLoop *loop;
    } context{&device, platform.get(), &running, loop};
    g_timeout_add(
        100,
        [](gpointer p) -> gboolean {
          auto *ctx = static_cast<Context *>(p);
          try {
            ctx->device->tick();
          } catch (const Failure &) {
          }
          return G_SOURCE_CONTINUE;
        },
        &context);
    for (int signal : {SIGINT, SIGTERM})
      g_unix_signal_add(
          signal,
          [](gpointer p) -> gboolean {
            auto *ctx = static_cast<Context *>(p);
            *ctx->running = false;
            g_main_loop_quit(ctx->loop);
            return G_SOURCE_REMOVE;
          },
          &context);
    std::thread mainLoop([&] { g_main_loop_run(loop); });
    try {
      if (platform)
        run_ble(device, trust, *platform, config);
      std::cerr
          << "CT-A2000 listening (HTTPS); hardware verification required\n";
      serve(device, trust, config, running);
    } catch (...) {
      running = false;
      g_main_loop_quit(loop);
      mainLoop.join();
      g_main_loop_unref(loop);
      throw;
    }
    mainLoop.join();
    g_main_loop_unref(loop);
    return 0;
  } catch (const std::exception &error) {
    const auto *failure = dynamic_cast<const Failure *>(&error);
    std::cerr << "Backend failure: "
              << (failure
                      ? failure->what()
                      : "invalid configuration or unexpected runtime failure")
              << "\n";
    std::cerr << "Backend startup failed; check configuration permissions, "
                 "dependencies and service availability.\n";
    return 1;
  }
}
