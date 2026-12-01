# Windows discovery and enrollment fixes ? December 1, 2026

## Follow-up

The owner subsequently verified Wi-Fi discovery but reported physical BLE failure. The latest [BLE lifecycle correction](ble-lifecycle-fixes.md) supersedes the Bluetooth readiness and retry behavior described below. This original report records the preceding revision, not physical Bluetooth acceptance.

## Findings and implementation

- Backend enrollment enabled Pairable but never Discoverable, matching the owner's adapter report. It now manages both Adapter1 properties and timeouts during the enrollment window, disables them on expiry/completion, and refreshes the advertisement asynchronously because BlueZ caches advertisement properties. The UUID advertisement remains available for bonded BLE recovery after enrollment closes. This uses stable BlueZ properties rather than experimental advertising extensions.
- The Windows BLE plugin connects and discovers GATT but does not explicitly request OS pairing. A small runner method channel now calls Windows `PairAsync(EncryptionAndAuthentication)` for the LE address discovered by the plugin. Windows owns the passkey prompt. The backend's DisplayOnly agent supplies the code to the private enrollment terminal. No pairing request means no DisplayPasskey callback: opening enrollment alone cannot generate a code. The lack of incoming traffic in the owner's earlier btmon observation cannot be explained conclusively without a new radio trace.
- The app waits for asynchronous Windows adapter initialization, tries UUID-filtered discovery and then local UUID matching if necessary, and reports adapter, pairing and GATT errors. It never establishes trust from the advertised name. Existing secure-read/secure-write permissions still require authenticated Secure Connections; AlreadyPaired alone does not establish enrollment security.
- Enrollment now reports session-specific stages through a private sidecar file. The protected credential characteristic accepts one-byte opcode 0 to restart a paged read. A partial transfer can restart without rotating the already issued token. Completion closes the window only after the final page; the same authorized bond may retry the cached transfer. Enrollment remains limited to the trusted companion and preserves protected Windows credential storage.
- Earlier Wi-Fi discovery displayed candidate URI text without an action to connect. Candidates now have an unauthenticated TCP reachability check and, with saved trust, a real authenticated Connect action. Updating the endpoint preserves the expected device ID and credentials. Without trust the UI directs the user to BLE enrollment. A reachable port is explicitly not proof of identity.
- mDNS now sends on each IPv4 interface explicitly, handles partial interface failure, bounds discovery, deduplicates SRV endpoints and logs safe diagnostics. The old Windows reusePort warning was not established as a fatal cause; Windows now uses the supported socket option. No firewall, Developer Mode or network setting was changed.
- Windows resolution returned IPv6 candidates that failed while the Radxa API listens on IPv4. Connections now prefer IPv4 with bounded fallback across resolved addresses, preserving the advertised hostname for TLS/SNI. The custom HttpClient factory explicitly returns a TLS socket with the saved certificate trust and hostname verification. There is no bad-certificate override. Both HTTPS and WSS use it.
- Linux D-Bus failures now include the interface, method and remote error name in diagnostics without logging passwords or request contents. API ports must be JSON integers from 1 through 65535 before conversion to uint16_t.

The native Windows connection buttons use NativeDeviceAdapters and the real platform services. No dependency, music table, distributed sync layer, alternate network manager or custom cryptography was added. Web still builds; iOS native testing requires macOS.

## Verification

- Local Debian WSL C++ build and all three CTest suites passed. The BlueZ simulation checks registration, authenticated GATT flags, forged-caller rejection, discoverability transitions, advertisement re-registration with property callbacks, passkey delivery, paged credentials and interrupted-transfer retry. It does not emulate Bluetooth radio security.
- Invalid port configurations (0, negative, above 65535, fractional, string, null and oversized unsigned integer) were rejected by the real executable.
- Real local GStreamer/HTTPS integration passed using disposable copies of an existing WAV and a clocked fakesink: decoding, autoplay, pause, seek, volume, client-independent playback and deletion. Original music was untouched.
- Windows Dart against the local C++ fixture passed pinned HTTPS, WSS events, library read, invalid token rejection and hostname mismatch rejection using the new connection factory.
- Live Windows mDNS found `radxa-zero3.local`; TCP port 8443 was reachable from Windows over IPv4. This used discovery and TCP only, with no SSH, protected API call or device modification.
- Flutter analysis passed; full local regression suite passed 289 tests with two optional tests skipped. Optional network and backend fixtures were also exercised separately. Windows release and Web builds passed. The debug executable was already running and locked during relinking; it was left running and the release target was used.

Tests remain local-only and ignored in both repositories, as requested. No commit, push, installation or Radxa deployment was performed. The owner verified the earlier backend build on Debian 12 ARM64; this revision was compiled locally on Debian 13 x86-64/GCC 14. Physical Windows/Radxa passkey pairing, radio coexistence and enrollment credential storage remain unverified.

## Modified files

Hardware repository:

- `src/main.cpp`: enrollment terminal stages and safe startup errors.
- `src/models/types.hpp`: optional safe failure detail.
- `src/networking/server.cpp`: port range/type validation.
- `src/platform/ble.cpp`: enrollment/discoverability/advertisement lifecycle and retryable secure credentials.
- `src/platform/linux.cpp`: safe D-Bus error context.
- `docs/deployment.md`, `docs/verification.md`, `docs/discovery-fixes.md`: updated procedure and evidence.

Flutter repository:

- `lib/backend/controllers/device_controller.dart`
- `lib/backend/services/device/connection_manager.dart`
- `lib/backend/services/device/device_contracts.dart`
- `lib/backend/services/device/platform_device_adapters.dart`
- `lib/backend/services/device/platform_device_native.dart`
- `lib/backend/services/device/native_network_discovery.dart` (new)
- `lib/frontend/widgets/application_binding.dart`
- `lib/frontend/widgets/hardware_device_panel.dart`
- `windows/runner/CMakeLists.txt`
- `windows/runner/flutter_window.cpp`
- `windows/runner/flutter_window.h`
- `windows/runner/windows_pairing.cpp` (new)
- `windows/runner/windows_pairing.h` (new)
- `docs/discovery-fixes.md` (new)

## Owner-run update

After reviewing and publishing the hardware changes to its existing remote, run these commands yourself on the Radxa. They update the existing checkout and installed executable. They do not rerun configuration, replace device identity/certificates, or alter the private database/music. If Git reports local changes or a divergent branch, resolve that before continuing; do not reset or clean the checkout.

```sh
cd /home/radxa/Projects/LocalMP3HardwareCode
git status --short
git pull --ff-only
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build -j2
```

Continue only if the build succeeds. Use `-j1` instead if memory is tight.

```sh
systemctl --user stop cta2000.service
sudo cmake --install build
systemctl --user start cta2000.service
systemctl --user status cta2000.service --no-pager
journalctl --user -u cta2000.service -b -n 100 --no-pager
```

If installation fails, stop and inspect the error before starting the service. No dependencies or service/policy/configuration files need replacement for this update. In particular, do not rerun `deploy/configure.py` or remove `~/.local/state/cta2000`, NetworkManager profiles, BlueZ bonds, the music directory or the database.

On Windows, build and launch the updated release from the Flutter repository:

```powershell
flutter build windows --release --no-pub
& .\build\windows\x64\runner\Release\cta2000.exe
```

Run these separately so a failed build does not launch an old binary. Existing debug instances can remain open during the release build; close other app instances before testing pairing.

## Physical verification after owner update

1. In Connections choose Discover local Wi-Fi devices, then Check connection. An unenrolled app should discover and check reachability without obtaining permission for protected commands.
2. In an authenticated Radxa terminal run `/usr/local/bin/cta2000 --enroll ~/.local/state/cta2000/config.json`. No routine bluetoothctl configuration is required.
3. In the updated Windows app discover BLE and select Enroll within 120 seconds. Complete the Windows OS passkey prompt with the code from that terminal. Keep the terminal open throughout. There is no need to pair first through Windows Settings.
4. Expect terminal stages window_open, passkey_available, transferring_credentials and credentials_delivered; journal stage logs must contain no passkey/token/password. Verify the app saves trust, reads actual device status and synchronizes over authenticated Wi-Fi.
5. Verify Discoverable and Pairable return to no after transfer. Repeat an open window without pairing and verify they return to no on timeout. If there is no passkey, collect app pairing status, BlueZ/backend journal and an owner-run btmon trace; do not weaken the secure characteristic permissions.
6. Check Wi-Fi Connect uses the discovered hostname with saved trust. Incorrect tokens and incorrect hostnames must still be rejected. Check bonded BLE fallback, saved Wi-Fi recovery and Bluetooth speaker coexistence using the existing acceptance checklist.

An old unauthenticated bond can prevent a fresh authenticated negotiation. Only if the new diagnostics demonstrate this, explicitly remove that obsolete companion bond at both ends and retry enrollment; do not reset the speaker bond or device identity as a routine step.
