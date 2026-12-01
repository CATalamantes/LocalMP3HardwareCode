# Proposed extension of the existing network startup service

This is a separate owner-review proposal. It does not install a second network controller or replace `/usr/local/bin/cta-network.sh`, `/etc/systemd/system/cta-network.service`, or the existing CTA-Hotspot profile. Those installed files are not present in this repository, so an exact patch must be based on their actual contents.

## Single recovery owner

Keep NetworkManager responsible for profiles, secrets, autoconnect, DHCP and checkpoints. Extend the existing startup script/service to supervise unexpected runtime loss. The C++ backend owns only explicit user-requested, checkpointed transitions; it does not periodically hunt for networks or activate hotspots during normal operation.

Preserve the existing 30-second startup behavior. For runtime monitoring use the same process, rather than adding a competing service. If the installed unit is Type=oneshot, an owner-reviewed supervision change is needed before adding a persistent loop; do not blindly overwrite its current directives.

## Proposed behavior

1. Resolve the existing wireless device and CTA-Hotspot profile UUID through NetworkManager. Do not create another profile, change its password, force autoconnect or toggle radio power.
2. Observe NetworkManager state (or poll every five seconds through its existing D-Bus/nmcli functionality). Base elapsed time on a monotonic clock.
3. When a checkpoint covers that device, suppress runtime intervention and reset the unexpected-loss grace timer. This includes the backend's acknowledged network changes and native rollback. Checkpoints are exposed on the existing NetworkManager D-Bus API.
4. While connected as a Wi-Fi client, clear the loss timer. While CTA-Hotspot is active, remain there until an explicit user network request; do not periodically leave the hotspot to scan or try saved networks.
5. After an unexpected loss, leave NetworkManager 60 seconds to reconnect to available saved profiles. Reset the timer on recovered connectivity or an intentional checkpoint.
6. If still disconnected and no checkpoint exists, activate the existing CTA-Hotspot UUID with a bounded native timeout. Allow at most three attempts separated by two seconds. Do not create profiles through `nmcli device wifi connect` or enumerate guessed passwords.
7. After exhausted attempts, log a safe failure and wait for a meaningful NetworkManager/device change before starting a new recovery cycle. A missing/off/unmanaged device is a reported condition, not permission to repeatedly power-cycle it.

The backend's intentional-switch rollback allows 30 seconds for the prior connection before trying the existing hotspot. Suppressing the independent monitor during checkpoints and resetting its 60-second grace period lets that recovery finish first. If the backend exits, NetworkManager's checkpoint timer still runs; the existing service can provide unexpected-loss fallback afterward.

## Before adoption

The owner should provide/review the actual script and unit, confirm the installed NetworkManager version and checkpoint property support, and test startup without a saved network separately. No script/service/profile is changed by the application update described in `wifi-enrollment.md`.

Physical acceptance requires an owner-approved test: lose a client connection unexpectedly; verify native reconnect opportunities, one hotspot fallback, stable hotspot use by Windows, no interference during provisioning, and recovery after backend restart. Keep Bluetooth speaker playback running during that test to check coexistence without reconfiguring its stack.
