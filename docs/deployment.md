# Debian 12 ARM64 deployment (owner approval required)

These instructions are for a future approved device session. No script connects to SSH, changes a Radxa, commits, or pushes automatically. Keep the Flutter and hardware repositories separate.

Test sources are local-only and excluded from Git. A fresh device checkout builds with tests disabled by default; the test commands in historical reports require the developer?s local files.

## Inspect first

On the Radxa, inspect `g++ --version`, `cmake --version`, `pkg-config --modversion gstreamer-1.0 gio-unix-2.0 sqlite3 openssl`, `systemctl status bluetooth NetworkManager avahi-daemon`, and `systemctl --user status pipewire wireplumber`. Inspect `wireplumber --version`, `wpctl status`, and `gst-inspect-1.0 playbin pipewiresink` separately. Confirm MP3 runtime decoders as well as WAV support.

Review [dependencies](dependencies.md). Simulate installation of missing build packages before installing them. Do not run a full upgrade, replace Radxa graphics packages, install gst-plugins-base development headers, or add another playback server. Linux runtime services already working on this device should be preserved.

## Build and private configuration

After the owner commits/pushes the reviewed repository, clone its actual GitHub URL or pull the existing checkout. From that checkout:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
sudo cmake --install build
python3 deploy/configure.py --music /home/radxa/Music --development-enrollment
```

Use `-j1` if the 2 GB board runs short of memory. Configure as `radxa`, not root. Configuration, device identity, API-token hash and database live in `~/.local/state/cta2000/`. The music database has exactly the approved four tables. The certificate is self-signed for the machine's `.local` hostname; there is no CA or client certificate. Private files must remain owned by `radxa` and mode 0600, inside a private directory. The setup command refuses to replace an existing identity. Back up private state securely before updates.

The default port is 8443. If changing it, update the private configuration and the Avahi service file together. Do not forward the port publicly. No operation depends on a fixed IP address.

## D-Bus authorization and automatic startup

Review `deploy/cta2000.policy.rules` before copying it to `/etc/polkit-1/rules.d/49-cta2000.rules`. It permits only listed NetworkManager actions for `radxa`. `settings.modify.system` is needed to forget or update pre-existing system-owned Wi-Fi profiles; omit that action if access should be restricted to user-owned profiles. It grants network-configuration permissions, not general root access. Do not add a blanket PolicyKit allow rule. The user service must be able to register a BlueZ GATT application, advertisement and default agent through the installed BlueZ D-Bus policy. Check policy denials in the journal before granting any additional permission.

After review, install `deploy/cta2000.service.xml` under `/etc/avahi/services/`. Install the user unit:

```sh
mkdir -p ~/.config/systemd/user
cp deploy/cta2000.service ~/.config/systemd/user/cta2000.service
sudo loginctl enable-linger radxa
systemctl --user daemon-reload
systemctl --user enable --now cta2000.service
journalctl --user -u cta2000.service -f
```

PipeWire and WirePlumber remain user services. Inspect the installed WirePlumber version and existing policy before applying any headless Bluetooth seat-monitoring change: 0.4 uses Lua fragments; 0.5 uses a different configuration format. Do not install a guessed configuration for the wrong version. A service being enabled does not prove reboot-time audio routing works.

## Independent Wi-Fi enrollment (current priority)

Follow [Wi-Fi enrollment and owner-run update](wifi-enrollment.md). It works on the existing home network or hotspot without BLE, preserves the current identity/certificate, and uses the existing private configuration. The runtime recovery extension is a separate proposal; do not replace the installed startup script/service during the backend update.

## Optional BLE companion enrollment

1. Keep an authenticated SSH terminal open and run `/usr/local/bin/cta2000 --enroll ~/.local/state/cta2000/config.json`.
2. Wait for the terminal to report `Bluetooth enrollment ready`. If it reports a preparation or cleanup failure, inspect its exact operation/property error and the backend journal. Within two minutes of opening the request, open Connections in the updated native Windows app, discover via BLE, and select Enroll. The app requests authenticated Windows LE pairing. Enter the passkey displayed in the SSH terminal into the Windows pairing prompt. Just Works is not accepted for companion enrollment.
3. Wait for credential transfer and trust saving to finish. The protected GATT exchange transfers the API token and certificate pin into Windows protected storage. Discoverability and pairability turn off after transfer or expiry. If Windows never starts pairing, inspect the app pairing error and backend agent callbacks; the terminal cannot display a passkey before BlueZ receives a pairing request.
4. The app connects over Wi-Fi when possible; otherwise it uses the authenticated BLE bond for status, playback controls and Wi-Fi configuration. Full database synchronization requires Wi-Fi.

Enrollment closes after success or timeout, and is not automatically reopened at boot. The terminal is only a development substitute for the future display/button. Keep the passkey out of logs. Remove obsolete Windows/Radxa bonds before re-enrollment if an old unauthenticated pairing prevents secure pairing. Only one companion is authorized; use reachable-device revocation before enrolling a different companion. If the old companion is lost, stop the service and explicitly remove its private trust record and BlueZ bond as an administrative recovery operation, then reopen enrollment. Do not delete music or the library database.

## Wi-Fi and audio

Connections exposes scans, saved networks, connect, status and forget. NetworkManager owns all profiles, passwords, saving and autoconnect. New/updated settings are staged in memory, persisted after authenticated companion reconnection and confirmation, and protected by a 90-second NetworkManager checkpoint. Existing saved profiles are reused. Failed or unconfirmed activation restores the prior state, with bounded fallback to the existing hotspot if necessary. BLE remains optional and is not required for recovery. No internet connectivity check is required. The fallback hotspot is protected from deletion; connect another network before forgetting an active client profile. WPA2/WPA3 Personal support depends on the installed radio/NetworkManager stack; enterprise Wi-Fi is unsupported.

Bluetooth Audio scans for speakers/headphones and exposes pair/connect/disconnect/output selection. Pair/connect/disconnect return acceptance while BlueZ finishes asynchronously; refresh device status to observe completion. Conflicting adapter transitions and audio operations are serialized; retry a request reported unavailable after the current operation finishes. Refresh after the scan to see new results. The backend uses BlueZ plus `pw-dump` and `wpctl`, without shell command interpolation. Basic audio devices that pair without numeric confirmation are supported only through an explicit audio-pair request for that selected device; this does not authorize companion GATT access. Audio devices requiring an additional PIN/confirmation flow are currently unsupported and must be paired using the existing Linux tools.

## Updates and physical acceptance

For this already configured device, follow the exact update commands in [Wi-Fi enrollment update](wifi-enrollment.md#owner-run-backend-update). Do not rerun initial configuration. After an approved Git update, rebuild, run the available local checks, install the executable, then `systemctl --user restart cta2000`. Read logs with `journalctl --user -u cta2000 -b`. SIGTERM stops the local backend gracefully; closing the companion does not stop playback. A backend restart begins idle.

- [ ] Reboot; verify backend, PipeWire and WirePlumber without an SSH session.
- [ ] Discover from Windows, authenticate and retrieve the actual device library.
- [ ] Hear WAV and owner-provided MP3 playback through the connected speaker.
- [ ] Test autoplay on song selection, pause/resume, seek, next/previous, volume and queue duplicates.
- [ ] Verify progress reflects the device and advances after closing the app; reopen and restore current state.
- [ ] Edit a playlist and metadata, reconnect, and verify the cached database matches.
- [ ] Delete an expendable song: confirm the physical file, database record and playlist references are gone.
- [ ] Configure two saved Wi-Fi networks and verify NetworkManager autoconnect.
- [ ] Recover from an incorrect password, an unavailable network and forgetting the active profile using BLE.
- [ ] Verify BLE playback fallback and return to Wi-Fi, without replaying an uncertain command.
- [ ] Verify BLE provisioning and Bluetooth audio coexist on this radio.
- [ ] Reject an untrusted client, Just Works provisioning and an incorrect API token/certificate.

Hardware acceptance remains pending until these checks are performed on the Radxa.
