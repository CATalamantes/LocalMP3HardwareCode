# Verification — December 1, 2026

## Independent Wi-Fi increment

See [Wi-Fi enrollment](wifi-enrollment.md) for the current build/test evidence and physical acceptance steps. BLE troubleshooting is paused; working network-level home/hotspot access now has an independent HTTPS enrollment path.

## Physical BLE lifecycle correction

The owner confirmed the earlier revision builds and runs on the Radxa and Wi-Fi discovery works, but reported recurring BlueZ Busy errors and missing BLE discovery. See [BLE lifecycle fixes](ble-lifecycle-fixes.md) for the current implementation, local evidence, repository outputs and physical acceptance procedure. Successful prior mocks did not establish radio compatibility.

## Discovery correction verification

See [discovery fixes](discovery-fixes.md) for the current changes, root causes, modified files, owner-run update and physical checks. The table below describes the earlier integration baseline; its debug build and physical-environment statements are historical. The owner subsequently built and deployed that baseline on Debian 12 ARM64. The discovery correction itself has only been built locally.

## Earlier integration baseline

| Check | Result |
| --- | --- |
| CMake/G++ build in Debian WSL | Passed |
| Core C++ suite | Passed: playback/queue state, four-table snapshot, cascades, symlink rejection, staged-deletion recovery, token persistence/revocation |
| NetworkManager private mock D-Bus suite | Passed: scan, saved profile reuse, password update, save after activation, failed activation rollback, forget |
| BlueZ private mock D-Bus suite | Passed: GATT/advertisement/agent registration, secure characteristic flags, direct forged D-Bus caller rejection |
| Real GStreamer/HTTPS integration | Passed with an existing WAV copied into disposable storage; decoding to clocked fakesink, autoplay, pause, seek, volume, independent progress after clients close, physical deletion of the copy |
| Native Windows Dart → local C++ | Passed: pinned HTTPS, library read, WSS playback event, incorrect token rejection and certificate-hostname mismatch rejection |
| Flutter regressions | 287 passed; one optional live-fixture test skipped in the default run and passed separately |
| Flutter analysis | Passed, no issues |
| Native Windows debug build | Passed |
| Web release build | Passed |
| Native executable smoke test | Stayed running for five seconds, with no console errors; not a visual or hardware acceptance test |

Local Linux is Debian 13 x86-64, GCC 14, GStreamer 1.26.2. The Radxa is Debian 12 ARM64, GCC 12 and GStreamer 1.22.9; that build/runtime remains unverified. No tests used the Radxa, its SSH session, real Wi-Fi credentials or Bluetooth audio output. Original audio files were not changed. Disposable copies and local server processes were cleaned up.

## Reproduce locally

Test sources are kept on the development computer and excluded from Git. These commands require that local `tests/` directory; a fresh clone builds the application without tests.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build -j2
ctest --test-dir build --output-on-failure
python3 tests/integration.py --binary build/cta2000 --wav /path/to/existing.wav
```

The integration script generates only temporary certificates/configuration and copies the supplied WAV. It performs real decoding into fakesink, not real audio routing. It deletes only its disposable copy. Runtime GStreamer plugins are needed in addition to development headers.

For the Windows Dart client test, start the integration script with `--serve --manifest /absolute/path/to/Hardward/build/local-fixture.json`, then run from the Flutter repository:

```powershell
flutter test --no-pub --dart-define=CTA_LOCAL_FIXTURE=../Hardward/build/local-fixture.json test/local_backend_protocol_test.dart
```

Stop the fixture with Ctrl+C afterward; its `finally` block stops the backend and deletes the temporary credential manifest. A temporary fixture's credentials never establish physical-device verification.

## Physical checks still required

Follow [deployment and physical acceptance](deployment.md). In particular, actual Windows/Radxa authenticated BLE pairing, radio coexistence, Wi-Fi changes, audio output selection, MP3 decoding and headless reboot playback have not been verified. Mock D-Bus tests do not satisfy those checks. iOS native build/testing was not performed on Windows.

## Deliberate boundaries

- Exactly the approved music tables; device security/configuration remain private files and native service state.
- No uploads, downloads, recording, physical display/buttons, battery functionality, new statistics accounting, shuffle or repeat implementation.
- Existing WAV/MP3 files are indexed by path; initial duration is filled from GStreamer during playback. Full metadata extraction during indexing is not implemented.
- BLE provides basic control and a bounded current-track view; full queues and database synchronization use Wi-Fi.
- Audio-device PIN/numeric-confirmation flows beyond the explicit basic audio-pair request require existing Linux tools.
- Backend restarts begin idle. The companion can close without interrupting backend playback.
- Local Windows symlink error 1314 was resolved with generated-directory junctions; no Developer Mode or system setting was changed. The installed MSVC coroutine deprecation requires a narrowly scoped compatibility define for the BLE plugin.

No commit, push or Radxa deployment was performed.
