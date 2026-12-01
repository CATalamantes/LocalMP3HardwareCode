# Physical BLE lifecycle correction

## Outcome and evidence

This revision implements the serialized BlueZ lifecycle and BLE-only Flutter diagnostics locally. The owner has verified the preceding revision on Debian 12 ARM64 and confirmed Wi-Fi discovery works. This revision has not been installed on the Radxa. Physical Windows/Radxa advertisement reception, authenticated pairing and credential storage are pending.

### Established code defects

The old enrollment timer replayed DiscoverableTimeout, PairableTimeout, Pairable and Discoverable after any partial failure because enrollment_active was committed only at the end. Timeout writes were unconditional. In BlueZ 5.66, changing DiscoverableTimeout while discoverable acknowledges D-Bus and then schedules an internal mode operation. Sequential synchronous Set replies therefore did not prove all controller operations had finished. The next property write could overlap that operation, and retries repeated it each second. BlueZ maps management Busy to org.bluez.Error.Failed with the message Busy; the old logging discarded that message and the property name.

The old code also pinned the daemon's unique D-Bus owner at startup, ignored advertisement/agent Release, retried advertising indefinitely and had no active-GATT verification after registration. It could not reliably recover registrations after a daemon/adapter lifecycle change.

### Remaining physical uncertainty

The reported logs do not identify the actual failed property or management opcode. The code path above explains a concrete overlap risk and retry storm; it does not prove that all Busy responses on this kernel/controller were caused by it. New logs identify the exact property/value, operation, attempt and BlueZ error. Driver/controller rejection remains a possibility if the serialized sequence still fails physically.

The missing custom UUID in bluetoothctl show is separate evidence of an inactive/missing local GATT service. It is not established whether a daemon restart, registration loss or another physical condition caused that event. An active advertising instance does not prove our payload or GATT service is present. This revision checks registration acknowledgments and the active adapter UUID list separately; actual over-air data still requires physical observation.

Sources reviewed against the deployed version:

- [BlueZ 5.66 adapter implementation](https://raw.githubusercontent.com/bluez/bluez/5.66/src/adapter.c): timeout side effects, management errors and active-service UUID reporting.
- [BlueZ 5.66 advertising implementation](https://raw.githubusercontent.com/bluez/bluez/5.66/src/advertising.c): discoverability flags, UUID advertising and local-name scan response.
- [BlueZ 5.66 advertising API](https://raw.githubusercontent.com/bluez/bluez/5.66/doc/advertising-api.txt): registration and Release behavior.

## Corrected lifecycle

All BLE lifecycle operations run asynchronously on the GLib context. Each transition owns one small shared lease that excludes conflicting backend audio scans/pair/connect operations. Existing speaker connections and bonds are preserved. Audio pair/connect/disconnect now return acceptance while native completion runs asynchronously, allowing the GLib context to answer Agent1 callbacks; refresh audio device status for the outcome.

The backend discovers the current capable adapter, registers the DisplayOnly/default agent and GATT application, verifies the custom UUID in Adapter1.UUIDs, unregisters its own existing advertisement, and reads adapter properties. It disables discoverability before changing its timeout, skips unchanged values, sets enrollment timeouts and pairability/discoverability sequentially, verifies readback, then registers the UUID-bearing peripheral advertisement. BLE readiness requires acknowledged agent/GATT/advertisement registration and the active GATT UUID.

Each lifecycle D-Bus call has a five-second deadline. Busy/InProgress, timeout and unsettled readback allow at most three attempts, delayed 250 ms and one second. Successful steps are retained. An uncertain registration is explicitly unregistered at this application's own object path before retrying; AlreadyExists is not treated as readiness. Existing active audio operations get at most 20 seconds to finish before an enrollment request fails.

Success, timeout and failure close enrollment without setting timeout properties back to zero. The backend disables discoverability/pairability and restores connectable advertising for the trusted bond when GATT is verified. Cleanup is also bounded. A rejected cleanup is recorded as cleanup_failed, without claiming the adapter is closed or restarting every second. Configured native timeouts provide an additional expiry mechanism; they are not proof that a rejected close operation succeeded.

BlueZ owner/adapter changes invalidate callbacks from the old generation and trigger fresh registration when the daemon/adapter is available. Unexpected Release or disappearance of the GATT UUID triggers bounded recovery (at most three registration-loss recoveries per owner/session); an active enrollment is failed and closed rather than silently resumed. Recovery preserves playback, HTTPS, stored trust and music.

The private status file now distinguishes preparing, ready, failed, cleanup_failed, closed, passkey_available, transferring_credentials and credentials_delivered. The CLI announces readiness only after backend confirmation, rejects stale-session status, reports operation failures and times out a missing backend acknowledgment after ten seconds. Final status is rechecked after request-file closure to avoid falsely rejecting a concurrently completed transfer. Passkeys remain in the private terminal/file, not journals.

Flutter keeps explicit Windows authenticated pairing and secure GATT credential transfer. Scans are serialized, bounded and cleaned up; adapter readiness listeners are canceled on failure/cancellation. UUID values are compared directly, and matches survive separate scan-response events. Bounded diagnostics report packet counts and advertised UUIDs without logging nearby addresses. Empty discovery distinguishes no received advertisements from packets lacking the expected UUID. Names and addresses never establish trust. The installed Windows plugin already uses active scanning; no plugin fork, pairing downgrade or Windows setting change was added.

Working Wi-Fi discovery, HTTPS implementation, API authentication and the four-table schema were not changed in this increment.

## Why the earlier mock missed this

The earlier mock immediately accepted adapter property assignments, did not model delayed management operations or Busy responses, and did not make RegisterApplication inspect/activate a GATT tree. It verified object flags and a successful enrollment sequence, not kernel/controller behavior. The expanded fixture now inspects the exported GATT/advertisement properties, models delayed method/property completion, injects failures and asserts operation serialization. It still does not emulate Bluetooth radio security.

## Local verification

- C++ build passed in the existing Debian WSL environment; three CTest suites passed.
- Thirteen private-bus scenarios passed: success, delayed property readback, transient Busy, exhausted Busy retries, permanent property rejection, advertisement InProgress, permanent advertisement failure, cleanup rejection, missing active GATT UUID, expiry, lost GATT, daemon owner replacement and unexpected advertisement Release.
- The real CLI passed failure, credential-delivery/passkey and stale-session/missing-acknowledgment tests using disposable private files.
- Flutter analysis passed with no issues. Full suite: 295 passed, two optional tests skipped. Six BLE-specific tests cover UUID values, scan responses, diagnostic distinction, serialized cancellation, start/stop failure and canceled adapter initialization.
- Native Windows Dart against the local C++ fixture passed pinned HTTPS/WSS, library retrieval, invalid-token rejection and hostname-mismatch rejection.
- Real local GStreamer/HTTPS integration passed WAV decoding to clocked fakesink, autoplay/pause/seek/volume, progress after clients close, and physical deletion of a disposable copy with synchronized database state. Original files were untouched.
- Windows release and Web builds passed. No iOS build was possible on Windows.

This is local x86-64 Linux/Windows evidence, not Debian 12 ARM64 or radio acceptance. Tests stay on disk and excluded from both repositories. There was no SSH session, device deployment, bond removal, package installation, commit or push.

## Files changed in this increment

Hardware:

- src/platform/ble.cpp: serialized lifecycle, diagnostics, bounded cleanup and registration recovery.
- src/platform/linux.hpp and src/platform/linux.cpp: shared Bluetooth operation lease and asynchronous audio completion.
- src/main.cpp: enrollment readiness/failure reporting.
- docs/deployment.md, docs/verification.md and docs/discovery-fixes.md: updated references and procedures.
- docs/ble-lifecycle-fixes.md: this report and repository outputs.

Flutter:

- lib/backend/services/device/platform_device_native.dart: BLE scan lifecycle, UUID observations and diagnostics.
- docs/discovery-fixes.md: follow-up evidence and instructions.

The Flutter working tree already contained the preceding increment's uncommitted controller, UI, Wi-Fi and Windows runner changes at the start of this task. The Git outputs below include those existing changes; this task preserves them. Ignored local test changes are not included in the Git outputs.

## Owner-run update

After reviewing and publishing the hardware revision to its existing remote, run on the Radxa as radxa:

```sh
cd /home/radxa/Projects/LocalMP3HardwareCode
git status --short
git pull --ff-only
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build -j2
```

Resolve local Git changes/divergence before updating; do not reset/clean the checkout. Continue only if the build succeeds. Use -j1 if memory is tight.

```sh
systemctl --user stop cta2000.service
sudo cmake --install build
systemctl --user start cta2000.service
systemctl --user status cta2000.service --no-pager
journalctl --user -u cta2000.service -b -n 100 --no-pager
```

Stop if installation fails. These commands preserve the existing private configuration, certificates, identity, trust, database, playlists, music and speaker bonds. Do not rerun configure.py or replace service/policy files. No additional dependencies are required by this revision.

## Flutter enrollment acceptance

Build the Windows release from the Flutter repository, then launch it only if the build succeeds:

```powershell
flutter build windows --release --no-pub
& .\build\windows\x64\runner\Release\cta2000.exe
```

1. Close duplicate app instances before testing. Wi-Fi discovery and Check connection should retain their current unauthenticated discovery behavior.
2. In an owner-controlled Radxa terminal run `/usr/local/bin/cta2000 --enroll ~/.local/state/cta2000/config.json`. Wait for Bluetooth enrollment ready. A preparation failure now gives the exact property/operation and safe BlueZ details; do not continue as though enrollment were open.
3. In Flutter Connections choose Discover via BLE, then Enroll. Windows must initiate authenticated OS pairing. Enter the code displayed in the Radxa terminal into the Windows prompt; manual Windows Settings pairing is unnecessary.
4. Verify passkey_available, transferring_credentials and credentials_delivered, then protected Windows trust saving. Verify authenticated Wi-Fi connection, real library synchronization and playback control.
5. Check bluetoothctl show: the custom UUID must be present after backend readiness. Discoverable/Pairable should be yes during ready enrollment and no after completion or expiry. Bonded BLE fallback and Bluetooth speaker output must remain usable afterward.
6. Repeat opening a window without enrolling and verify timeout cleanup. Verify no recurring one-second Set/Busy storm. A cleanup_failed status means actual adapter closure was not confirmed; inspect the exact rejection rather than assuming success.
7. If discovery/pairing still fails, collect the backend and bluetooth journals plus Flutter packet/UUID diagnostics. An owner-run btmon trace starting before backend startup/enrollment preparation can identify the management operation and actual advertising payload. Keep traces private: HCI captures can include pairing/enrollment material. Do not reset bonds, toggle power repeatedly, weaken pairing or upgrade drivers as a routine workaround.

Physical acceptance remains pending until these checks run on the updated Radxa. The assistant has not performed them.

## Repository outputs

Captured after the final source/documentation changes. New files appear in status; git diff --stat excludes untracked files and ignored tests.

### Hardward - git status --short

```text
 M docs/deployment.md
 M docs/discovery-fixes.md
 M docs/verification.md
 M src/main.cpp
 M src/platform/ble.cpp
 M src/platform/linux.cpp
 M src/platform/linux.hpp
?? docs/ble-lifecycle-fixes.md
```

### Hardward - git diff --stat

```text
 docs/deployment.md      |   6 +-
 docs/discovery-fixes.md |   4 +
 docs/verification.md    |   4 +
 src/main.cpp            |  59 +++-
 src/platform/ble.cpp    | 770 +++++++++++++++++++++++++++++++++++++++---------
 src/platform/linux.cpp  |  94 ++++--
 src/platform/linux.hpp  |   6 +
 7 files changed, 768 insertions(+), 175 deletions(-)
```

### cta2000 - git status --short

```text
 M lib/backend/controllers/device_controller.dart
 M lib/backend/services/device/connection_manager.dart
 M lib/backend/services/device/device_contracts.dart
 M lib/backend/services/device/platform_device_adapters.dart
 M lib/backend/services/device/platform_device_native.dart
 M lib/frontend/widgets/application_binding.dart
 M lib/frontend/widgets/hardware_device_panel.dart
 M windows/runner/CMakeLists.txt
 M windows/runner/flutter_window.cpp
 M windows/runner/flutter_window.h
?? docs/
?? lib/backend/services/device/native_network_discovery.dart
?? windows/runner/windows_pairing.cpp
?? windows/runner/windows_pairing.h
```

### cta2000 - git diff --stat

```text
 lib/backend/controllers/device_controller.dart     |  13 +-
 .../services/device/connection_manager.dart        |   1 +
 lib/backend/services/device/device_contracts.dart  |   5 +-
 .../services/device/platform_device_adapters.dart  |   1 +
 .../services/device/platform_device_native.dart    | 300 +++++++++++++++++----
 lib/frontend/widgets/application_binding.dart      |   1 +
 lib/frontend/widgets/hardware_device_panel.dart    |  51 +++-
 windows/runner/CMakeLists.txt                      |   5 +
 windows/runner/flutter_window.cpp                  |   2 +
 windows/runner/flutter_window.h                    |   2 +
 10 files changed, 323 insertions(+), 58 deletions(-)
```
