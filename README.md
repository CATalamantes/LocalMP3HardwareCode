# CT-A2000 device backend

C++20 controller for the Radxa's existing GStreamer, BlueZ, NetworkManager and PipeWire/WirePlumber services. The Radxa owns playback, files and the four-table SQLite library. Flutter communicates through authenticated HTTPS/WSS or authenticated BLE.

- [Dependencies](docs/dependencies.md)
- [Deployment, first enrollment and physical acceptance](docs/deployment.md)
- [Communication contract](docs/protocol.md)
- [Verification results and limitations](docs/verification.md)

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
```

Run `cta2000 /absolute/path/private/config.json` after owner-run configuration. No deployment, service installation or device access happens during the build. The deployment guide is for an explicitly approved future Radxa session.

Tests are local-only and excluded from Git. Normal builds do not need them.
On the development computer where `tests/` is available, configure a separate
build with `-DBUILD_TESTING=ON` to run the checks in the verification report.
