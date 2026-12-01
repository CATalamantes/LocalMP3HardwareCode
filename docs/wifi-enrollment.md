# Independent Wi-Fi enrollment and network management

## Implemented outcome

The companion can enroll through the existing HTTPS service without Bluetooth, then use the existing authenticated commands, WSS updates and music synchronization. Discovery and TCP reachability remain unauthenticated observations. A trusted certificate/device identity and an authorized token are still required for control.

The previous software dependency was in PairingService and the Connections UI: BLE provisioning was the only way to obtain the API credential and device certificate. Working mDNS and TCP connectivity could not establish authorization. This revision adds a separate administrator-authorized Wi-Fi enrollment flow; it does not troubleshoot or replace BLE. A BLE initialization failure no longer stops HTTPS startup. Newly enrolled Wi-Fi companions do not trigger BLE fallback attempts or automatically authorize a Bluetooth bond. Existing BLE-authorized records remain readable; attaching BLE to Wi-Fi-only trust is future work.

## Enrollment and security

Run the new --enroll-wifi command as the device owner. It reads the current configuration, identity, certificate and existing trust, refuses replacement of an authorized companion, and opens a five-minute window. Its terminal JSON bundle contains the device ID, canonical TLS hostname, full certificate, SHA-256 fingerprint, suggested endpoint, random session ID, expiry and a 256-bit one-time secret. No device identity, certificate, music file or database is regenerated.

The private session file is `<trust_file>.wifi-enrollment`, mode 0600. Only the secret hash is stored there. OpenSSL provides randomness, SHA-256/certificate digesting and constant-time secret comparison. Expired, superseded and consumed sessions are rejected. Redemption is serialized with existing Trust operations. Consumption is persisted and its directory synchronized before granting the token, so a crash or later revocation cannot make a consumed secret reusable. A failed trust write requires a new administrator window.

Flutter accepts the JSON directly from the trusted Linux terminal. The user confirms its fingerprint in the app. The app verifies the supplied certificate/fingerprint, performs normal TLS verification using the canonical certificate hostname, and checks the exact presented certificate before sending secrets. No permissive bad-certificate callback, trust-on-first-use from mDNS, short-code-only pairing, CA infrastructure or custom cryptographic algorithm is introduced.

The app generates the future 256-bit API token through the OS secure random generator. It durably stages that token and enrollment data in the existing protected credential storage before redeeming the secret. POST /v1/enrollment/wifi sends the session ID, one-time secret, device ID, companion ID and candidate API token over verified TLS. The backend persists only the API token hash and companion ID, then returns the enrolled device ID. The one existing authorized companion policy applies to Wi-Fi and legacy BLE trust records.

After authenticated status/device-ID verification, the app commits the normal credential/settings records and removes the encrypted pending record. Lost replies or interrupted storage commits remain recoverable with Resume Wi-Fi enrollment: authenticate the staged token first, without replaying enrollment if it already succeeded. If a window expired before acceptance, paste a newly opened bundle for the same device/certificate; the pending API token is retained. A different device cannot replace the pending identity. Bundle secrets, API tokens and Wi-Fi passwords are not logged or stored in the music database.

The installed Dart crypto package is now a direct dependency for fingerprint calculation; its existing version was resolved offline. Existing FlutterSecureStorage implementations protect both active and pending credentials. Automated storage-failure tests use in-memory stores; actual Windows credential-store persistence still needs physical acceptance.

## Identity across networks

DeviceCredentials has an optional tlsServerName field. New Wi-Fi and BLE records retain the verified certificate hostname there. Existing records remain readable; a legacy hostname is retained when a verified endpoint change is committed. The routing URI can be a discovered hostname, manually entered hostname/IP, or the 10.42.0.1:8443 hotspot shortcut. TLS still verifies the enrolled canonical hostname and exact certificate. This works when that canonical name does not resolve on the hotspot: only the routing endpoint is resolved. No internet access is required.

An endpoint becomes the saved address only after authentication as the already trusted device. Rediscovery skips unrelated certificate identities rather than replacing trust. Existing app recovery handles event/connection loss with saved credentials and bounded reconnect attempts. Manual disconnect and auto-reconnect preferences remain effective. Users join the hotspot through normal OS Wi-Fi settings; there is no new Windows Wi-Fi configuration bridge.

## NetworkManager transactions

Wi-Fi status reports the current SSID, client/hotspot mode, profile, addresses and operation progress. Existing saved profiles and passwords remain NetworkManager-owned. The existing CTA-Hotspot profile is referenced by name and AP mode, not recreated or overwritten. Its development password is not embedded in source.

Authenticated Wi-Fi changes now reserve one transaction and create a native 90-second checkpoint. The accepted response contains operation_id and deadline. The HTTP server completes writing that response before invoking activation. A failed response-write callback cancels the prepared change. Successful local writes cannot prove peer receipt; therefore lost acknowledgments are also protected by confirmation/rollback rather than automatic mutation replay.

After NetworkManager activates the target, the app must reconnect with existing trust and send wifiConfirm(operation_id) before the deadline. Only then are changed/new profile settings saved and the checkpoint destroyed. Previous settings and necessary native secrets are temporarily retained in memory so a rejected password can be restored. They never enter SQLite or logs. Concurrent changes and stale/wrong confirmations are rejected.

Failure or missing confirmation rolls back through NetworkManager. If the previous connection cannot recover within another 30 seconds, the backend activates the existing CTA-Hotspot once. Failure to find/activate/reach that profile is reported; it is not a power-toggle loop or a promise of guaranteed radio recovery. Native checkpoint timeout remains useful if the backend exits. Physical checkpoint/autoconnect behavior is still subject to acceptance on the installed NetworkManager/driver.

No simultaneous AP/client operation is assumed. Hotspot-mode scans do not issue a disruptive RequestScan; cached results are labelled and manual SSID/security/password entry is offered. Users may need to join the target network in OS settings before confirmation; otherwise changes are undone. The fallback hotspot cannot be forgotten or have its password edited through these APIs. Forgetting an active client profile is rejected until the user connects another network/hotspot, preserving access.

Unexpected runtime loss is addressed in the separate [existing-service extension proposal](runtime-network-recovery-proposal.md). This update does not change the owner's installed startup script/service. Its current startup-only fallback remains as installed until an owner-reviewed extension is adopted.

## Verification

- Existing Debian WSL C++ build passed; all three CTest suites passed, including existing core/BlueZ regression coverage.
- Real local HTTPS tests passed secret hashing, wrong/expired/reused secrets, concurrent redemption (one winner), companion-replacement refusal, API authentication, library retrieval, play/pause/resume/next/previous/volume and trust across backend restart.
- The Windows Dart client enrolled against the real local C++ backend over 127.0.0.1 while verifying the existing localhost certificate identity, received WSS state, retrieved the library, rejected a wrong TLS hostname, and reconnected over another address without reenrollment. This is a disposable fixture, not the Radxa.
- Nine focused Dart unit tests passed staging/commit order, lost-reply recovery, secure-store/settings failures, expiry/fingerprint rejection, local companion preservation, trusted rediscovery and no BLE attempt for Wi-Fi-only trust. The live fixture test passed separately.
- NetworkManager private-bus tests passed the acknowledgment boundary, explicit confirmation, credential restoration, failed delivery, hotspot scan behavior and active/fallback profile protection. A real-deadline simulation passed rollback at 90 seconds and one fallback to the existing hotspot after another 30 seconds. These are mocks of NetworkManager, not physical radio tests.
- Full Flutter regression run: 304 passed, three optional fixtures skipped. Analysis passed. Windows release and Web release builds passed.

Local Linux is x86-64 Debian WSL, not the Debian 12 ARM64 Radxa. Existing playback tests use disposable audio copies and clocked fakesink, not speaker output. The owner previously verified Classic speaker audio and network-level home/hotspot connectivity. This revision's physical TLS enrollment, OS-protected storage, network switching and radio rollback remain pending. No SSH, Radxa deployment, profile/service modification, firmware change, system upgrade, commit or push was performed. Tests remain local-only and ignored.

## Owner-run backend update

Publish the reviewed hardware revision to its existing remote first. Then run these commands yourself on the Radxa as radxa, stopping if a command fails:

```sh
cd /home/radxa/Projects/LocalMP3HardwareCode
git status --short
git pull --ff-only
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build -j2
```

Resolve checkout changes/divergence before updating; do not reset/clean it. Use -j1 if memory is tight. After a successful build:

```sh
systemctl --user stop cta2000.service
sudo cmake --install build
systemctl --user start cta2000.service
systemctl --user status cta2000.service --no-pager
journalctl --user -u cta2000.service -b -n 100 --no-pager
```

Do not rerun configure.py, replace the unit/policy files, delete trust, regenerate certificates, touch CTA-Hotspot, or overwrite cta-network.sh/cta-network.service. Existing configuration paths and the four music tables are preserved. There is no new Linux package dependency. The existing development_enrollment flag must permit administrator enrollment.

## Windows build and first enrollment

From the Flutter repository, using the installed SDK/cache:

```powershell
flutter pub get --offline
flutter build windows --release --no-pub
& .\build\windows\x64\runner\Release\cta2000.exe
```

Run the build and launch separately so a failed build does not launch an old binary. No Windows settings change is required.

1. Leave both devices on the working home Wi-Fi. Discover the Radxa and check API reachability in Connections; these steps grant no trust.
2. Open an authenticated owner terminal and run:

```sh
/usr/local/bin/cta2000 --enroll-wifi /home/radxa/.local/state/cta2000/config.json
```

3. Copy the complete private JSON from that terminal. In Flutter select the discovered endpoint or enter its hostname/IP, paste the bundle into Private administrator enrollment JSON, and choose Enroll through Wi-Fi. Compare the displayed fingerprint/device identity with the Linux terminal and confirm.
4. Confirm authenticated connection, actual library synchronization, play/pause/skip/volume and progressing playback status. Close/reopen the companion and restart the backend deliberately; trust should remain valid. Backend restart starts playback idle as before.
5. If a reply/storage operation is interrupted, use Resume Wi-Fi enrollment. If the backend never accepted an expired window, open another window and paste its bundle for the same device. Do not discard pending credentials or replace an authorized companion automatically.
6. If a companion is already authorized, the Linux command refuses. Use the existing authenticated revoke flow for intentional replacement; unavailable old credentials require a separate deliberate administrator recovery action. This update performs no automatic trust reset.

## Hotspot and provisioning physical acceptance

- After home-Wi-Fi enrollment works, join the existing Radxa hotspot using normal Windows Wi-Fi settings. Choose Use hotspot gateway or enter 10.42.0.1:8443. Connect with the same trust; no new enrollment should occur. Test without internet.
- Verify client/hotspot status, cached hotspot scanning and manual network entry. A scan must not disconnect the hotspot.
- For an owner-approved provisioning test, select/enter a client network. Expect acknowledgment and the 90-second deadline before disconnection. Join that network through OS settings if necessary. Flutter should rediscover the same identity and confirm the change; check saved profile/autoconnect afterward.
- Test an incorrect password, missing confirmation, an unavailable prior network and one hotspot fallback. Inspect backend status/journal and native NetworkManager state. Perform these tests only when loss of the current SSH connection is acceptable to the owner.
- Keep Classic speaker playback active during network tests to check coexistence. Do not reconfigure the working audio stack.
- Check platform clocks for normal certificate validity. No TLS check is bypassed to compensate for an invalid/expired certificate or incorrect time.

Native iOS builds/physical local-network permissions require macOS testing. Android scaffolding is not present in this checkout; no new Android project or SDK was generated. Wi-Fi code uses portable native Dart APIs and existing mobile storage; BLE enrollment remains Windows-specific/optional. Browser hardware enrollment remains unavailable, preserving the existing browser security boundary.

## Changed files and repository state

Hardware source: src/main.cpp; src/services/trust.cpp; src/networking/server.hpp and server.cpp; src/controllers/device.hpp and device.cpp; src/platform/linux.hpp and linux.cpp. Documentation adds this report and the separate runtime proposal, with updated deployment/verification links. No BLE implementation, audio engine or music schema source was changed.

Flutter source: lib/backend/app_dependencies.dart; lib/backend/controllers/device_controller.dart; lib/backend/models/device_models.dart; device services connection_manager.dart, device_contracts.dart, mobile_trust_storage.dart, pairing_service.dart, platform_device_native.dart, new wifi_enrollment.dart and wifi_identity.dart; lib/frontend/widgets/hardware_device_panel.dart; pubspec.yaml/pubspec.lock; ios/Runner/Info.plist; and documentation.

The Flutter checkout also contains earlier uncommitted discovery/controller/runner work. The Git outputs below include that pre-existing work, not only this increment. Ignored tests and build/credential fixtures are excluded from Git outputs.

### Hardward - git status --short

```text
 M docs/deployment.md
 M docs/verification.md
 M src/controllers/device.cpp
 M src/controllers/device.hpp
 M src/main.cpp
 M src/networking/server.cpp
 M src/networking/server.hpp
 M src/platform/linux.cpp
 M src/platform/linux.hpp
 M src/services/trust.cpp
?? docs/runtime-network-recovery-proposal.md
?? docs/wifi-enrollment.md
```

### Hardward - git diff --stat

```text
 docs/deployment.md         |  10 +-
 docs/verification.md       |   4 +
 src/controllers/device.cpp |  19 ++-
 src/controllers/device.hpp |   4 +-
 src/main.cpp               |  25 +++-
 src/networking/server.cpp  |  33 ++++-
 src/networking/server.hpp  |   3 +
 src/platform/linux.cpp     | 341 +++++++++++++++++++++++++++++++++++++++++----
 src/platform/linux.hpp     |  11 ++
 src/services/trust.cpp     | 117 ++++++++++++++++
 10 files changed, 525 insertions(+), 42 deletions(-)
```

### cta2000 - git status --short

```text
 M ios/Runner/Info.plist
 M lib/backend/app_dependencies.dart
 M lib/backend/controllers/device_controller.dart
 M lib/backend/models/device_models.dart
 M lib/backend/services/device/connection_manager.dart
 M lib/backend/services/device/device_contracts.dart
 M lib/backend/services/device/mobile_trust_storage.dart
 M lib/backend/services/device/pairing_service.dart
 M lib/backend/services/device/platform_device_adapters.dart
 M lib/backend/services/device/platform_device_native.dart
 M lib/frontend/widgets/application_binding.dart
 M lib/frontend/widgets/hardware_device_panel.dart
 M pubspec.lock
 M pubspec.yaml
 M windows/runner/CMakeLists.txt
 M windows/runner/flutter_window.cpp
 M windows/runner/flutter_window.h
?? docs/
?? lib/backend/services/device/native_network_discovery.dart
?? lib/backend/services/device/wifi_enrollment.dart
?? lib/backend/services/device/wifi_identity.dart
?? windows/runner/windows_pairing.cpp
?? windows/runner/windows_pairing.h
```

### cta2000 - git diff --stat

```text
 ios/Runner/Info.plist                              |   2 +
 lib/backend/app_dependencies.dart                  |  10 +-
 lib/backend/controllers/device_controller.dart     |  44 ++-
 lib/backend/models/device_models.dart              |   1 +
 .../services/device/connection_manager.dart        |  80 ++++-
 lib/backend/services/device/device_contracts.dart  |  26 +-
 .../services/device/mobile_trust_storage.dart      |  24 +-
 lib/backend/services/device/pairing_service.dart   | 177 ++++++++++
 .../services/device/platform_device_adapters.dart  |   1 +
 .../services/device/platform_device_native.dart    | 380 ++++++++++++++++++---
 lib/frontend/widgets/application_binding.dart      |   1 +
 lib/frontend/widgets/hardware_device_panel.dart    | 256 ++++++++++++--
 pubspec.lock                                       |   2 +-
 pubspec.yaml                                       |   1 +
 windows/runner/CMakeLists.txt                      |   5 +
 windows/runner/flutter_window.cpp                  |   2 +
 windows/runner/flutter_window.h                    |   2 +
 17 files changed, 915 insertions(+), 99 deletions(-)
```
