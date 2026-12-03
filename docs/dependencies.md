# Build dependencies

The backend uses C++20, CMake, GStreamer core (not gst-plugins-base development headers), GLib/GIO, Boost.System/Beast, OpenSSL, nlohmann/json and SQLite. These provide playback, D-Bus, HTTPS/WebSockets, JSON and the approved four-table database respectively. No alternative playback service, CA, client certificates or cryptographic bridge is used.

Debian build packages: `build-essential cmake pkg-config libgstreamer1.0-dev libglib2.0-dev libboost-system-dev libssl-dev nlohmann-json3-dev libsqlite3-dev`. Inspect `apt-get --simulate install` before installing on Radxa OS; stop if it proposes removing or replacing Radxa graphics packages. Do not perform an OS upgrade.

Runtime uses the existing BlueZ, NetworkManager, PipeWire and WirePlumber services. Avahi publishes DNS-SD. Verify the `playbin`, `pipewiresink`, MP3 and WAV runtime plugins with `gst-inspect-1.0`; missing codecs are reported rather than installing a replacement player.

Song artwork additionally uses the existing GStreamer `fdsrc`, `pngdec`, `jpegdec`, and `fakesink` runtime elements to validate uploaded images independently of playback. Check `gst-inspect-1.0 pngdec` and `gst-inspect-1.0 jpegdec` before deployment. No new development library or database is introduced. Missing image decoders reject artwork commits and preserve the previous image; no package installation is performed automatically.

Windows uses the existing Visual Studio C++ workload and Windows SDK. Flutter adds bluetooth_low_energy and multicast_dns; sqflite_common_ffi becomes a runtime dependency. Existing flutter_secure_storage protects Windows credentials. No Windows OpenSSL package is required.

Local environment inspection: Windows has Flutter 3.47.2/Dart 3.13.2 and Visual Studio Community with CMake/Ninja. Local Debian WSL is Debian 13, with no compiler/build development packages initially present. Local Linux testing is distinct from Debian 12 ARM64 device acceptance.
