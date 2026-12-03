# Device protocol v1

Native Windows is the production integration target. Web retains local development functionality; iOS scaffolding and code are preserved, with physical integration deferred.

## Transport and authentication

Use HTTPS/WSS, one per-device self-signed server certificate and one 256-bit random bearer token. Native Dart validates the enrolled certificate and hostname using a private trust context. Neither redirects nor browser origins are accepted. Token and certificate pin are bootstrapped through passkey-authenticated LE Secure Connections, then stored using flutter_secure_storage. There are no client certificates, device CA, Windows crypto bridge or TLS-over-GATT protocol.

The device stores the token hash and authorized BlueZ peer identity in a mode-0600 private JSON file. BlueZ stores the actual bond. These are configuration, not music-database entities. Revoke removes both application authorization paths; it does not automatically erase the operating systems' bond records. Wi-Fi passwords are never returned or logged.

Publish `_cta2000._tcp.local`, port 8443 by default. Discovery information is untrusted. Normal access resolves the enrolled `.local` hostname, not a permanent IP. DNS-SD discovery lists candidates; enrollment remains BLE-only. No cloud service or public forwarding is used.

## Envelopes and routes

Commands use the existing Flutter envelope:

```json
{"protocol_version":1,"request_id":"random-correlation-id","operation":"seek","payload":{"position_ms":15000}}
```

Replies preserve version and request ID and contain either `result` or `error: {code: ...}`. Changing requests are sent once. A lost response has an uncertain outcome: query device state instead of automatically repeating the command. There is no persistent deduplication journal.

- `POST /v1/commands`: command envelopes, including reads.
- `GET /v1/status`, `GET /v1/library`: convenience reads, returning an envelope with request ID `read`.
- `GET /v1/events`: authenticated WSS upgrade; complete playback snapshots every 500 ms.
- `POST /v1/trust/revoke`: revocation, also available as the `revokeTrust` command.

HTTP command bodies are capped at 2 MiB; Windows caps received JSON at 16 MiB. Malformed JSON, missing fields, unsupported operations and invalid values fail without executing an unknown operation. No arbitrary filesystem path, shell command or executable is accepted from the app.

## Operations

| Operation | Payload / result |
| --- | --- |
| `status`, `capabilities` | Device ID and supported operation names; unavailable hardware telemetry is omitted |
| `playbackState` | Phase, song ID, actual position/duration, volume, occurrence queue, selected index and queue revision; monotonic `state_sequence` orders snapshots within a backend process |
| `play` | Optional `song_id`; explicit selection autoplays |
| `pause`, `resume`, `stop`, `next`, `previous` | Empty object |
| `seek`, `setVolume` | `position_ms` ≥ 0; `volume` from 0 to 1 |
| `setQueue` | Ordered `song_ids`, `index`, explicit `play` flag |
| `selectQueue` | Upcoming `occurrence_id`, queue `revision`, explicit `play`; legacy `index` plus optional `play` remains supported |
| `queueInsert` | `song_id`, `next` boolean; true inserts immediately after current, false appends to the full queue; empty queue prepares without autoplay |
| `queueRemove`, `queueMove` | Upcoming `occurrence_id`, queue `revision`, and move `index` (final absolute queue position after removal) |
| `library`, `scanLibrary` | Four-table snapshot; scan reconciles the configured music directory first |
| `saveSong` | `song_id`, supplied title/artist/lyrics fields; null lyrics explicitly clears |
| `savePlaylist` | `playlist_id`, name, description, complete occurrence entries; atomic replacement |
| `deletePlaylist` | `playlist_id`; music files remain |
| `removeFile` | `file_id` is a song ID; deletes file, song and dependent references |
| `wifiScan`, `wifiSaved`, `wifiStatus` | NetworkManager APs, saved profile UUIDs and connection state/reason/addresses |
| `wifiConnect` | Saved profile `uuid`, or `ssid_bytes`, display `ssid`, `security` (`wpa-psk`, `sae`, `open`), and credentials if needed |
| `wifiForget` | Saved NetworkManager profile `uuid` |
| `audioScan`, `audioDevices` | BlueZ discovery, device paths and actual pairing/connection state |
| `audioPair`, `audioConnect`, `audioDisconnect`, `audioSelect` | Selected BlueZ audio-device `path`, validated against current objects |
| `revokeTrust` | Revoke the one enrolled companion |

WSS messages contain `device_id`, `instance_id`, `sequence` and `playback`. Every message is a full current snapshot, so missing a message does not require applying deltas. Reconnect restores actual state. Playback does not depend on the WSS connection.

### Queue synchronization

Each queue entry is one object with a unique `occurrence_id`, `song_id`, and legacy `manual` flag. Duplicate songs have distinct occurrence IDs. The manual flag no longer affects insertion priority. Queue mutation responses contain the full confirmed playback snapshot. No queue edit reloads the current audio source, except insertion into an empty queue prepares its first song.

Only entries strictly after `queue_index` can be removed, moved, or selected by occurrence. Stale revisions, missing occurrences, and entries that became current/past are rejected with `invalid_input` without mutation. Selecting an upcoming occurrence with `play: true` starts it immediately. Legacy index selection remains available for existing navigation callers. Structural changes increment `queue_revision`; playback advancement changes the selected index without changing this structural revision.

The companion renders Now Playing and Up Next, hiding previous entries. Hardware retains previous entries for navigation. EOS advances once when another entry exists and stops at the final entry; the app does not initiate remote EOS advancement. App disconnect does not stop playback. A service restart begins idle; queue persistence across hardware restart is not added.

`state_sequence` increases for every playback snapshot (command, read, or event). Reset ordering on a new authenticated connection session; reject delayed snapshots from old sessions. Deploy the updated backend before the updated app, since older backends do not support occurrence selection. After a rejected or uncertain mutation, fetch confirmed state; never automatically replay a write with an unknown outcome. No bulk-clear operation is exposed in the queue UI.

## BLE GATT

Service UUID: `672ba7a0-28b1-4ab8-b94f-0551354fce00`.

- `...ce01`: command writes, `secure-write`.
- `...ce02`: command-response reads, `secure-read`.
- `...ce03`: enrollment reads, `secure-read`, additionally requiring the live enrollment window and OS-authenticated pairing candidate.

BLE does not advertise unrestricted provisioning. A name, ordinary Paired property or Just Works bond is insufficient: BlueZ's GATT security permissions enforce authenticated Secure Connections before the backend receives protected requests. The backend additionally checks the enrolled peer for normal operations. Speaker/headphone bonds have no companion authorization.

Requests use acknowledged GATT writes. Each fragment begins with a start/continuation byte (0/1), then a more/final byte (0/1), followed by UTF-8 JSON bytes; maximum reassembled request is 16 KiB. Responses use repeated secure reads, each at most 20 bytes: a final flag (0/1), then up to 19 response bytes. This stays within even the default ATT MTU without relying on long attributes. Windows reads uncached through the BLE plugin. No secret-bearing notification characteristic exists.

BLE supports status, basic playback, Wi-Fi operations, audio settings and revocation. It does not synchronize the full library or edit playlists/queues. Its playback snapshot includes the actual current song and a read-only current-track queue view (`queue_read_only`, `queue_truncated`, total `queue_count`) to keep responses bounded; full occurrence editing returns with Wi-Fi. Selecting a cached song over BLE uses `play(song_id)` rather than transferring the source list.

## Database synchronization and deletion

Use the existing four tables and foreign keys. The app transactionally replaces its device cache after receiving and validating a consistent snapshot. Device files use private Linux paths; cache songs use `device:///<song_id>`. Preserve all IDs and duplicate playlist occurrences. Never copy a live SQLite file or upload laptop records.

Music/playlist mutations commit on the device, followed by a full cache refresh; artwork uses confirmed song receipts as described below. Disconnected changes are rejected; there is no offline merge or distributed conflict resolver. Existing history is synchronized; new listening-history collection is deferred.

Deletion stages the file under `.cta-delete/<song_id>`, commits cascades/order normalization, then permanently unlinks the staged file. Startup restores staged files still represented in SONG and finishes unlinking files whose deletion committed. A failed final unlink produces `cleanup_pending`; the app refreshes its cache and reports incomplete physical cleanup. Music scanning excludes staging and symlinks.

Queue and current playback remain in the backend process when the app disconnects. Backend restart starts idle. Supported runtime codecs determine MP3/WAV playback; decoder/audio-output failures are exposed, not reported as successful playback.


## Song artwork (Increment 2)

Artwork operations use the existing authenticated `/v1/commands` Wi-Fi endpoint and protocol version 1. They are not available over BLE. They are advertised only when private artwork storage initializes successfully; failed artwork initialization leaves ordinary playback available. Existing request-body limits and TLS/authentication checks are unchanged.

| Operation | Payload | Result |
| --- | --- | --- |
| `artworkBegin` | `song_id`, positive `size` up to 5 MiB, lowercase hex `sha256`, `expected_artwork_path` (string or null) | `upload_id`, reserved `artwork_path`, `chunk_size` = 65536 |
| `artworkChunk` | `upload_id`, sequential byte `offset`, canonical `data_base64` containing 1?65536 decoded bytes | `accepted: true`, next byte `offset` |
| `artworkCommit` | `upload_id` | `accepted: true`, confirmed `song` with `device:///` audio reference |
| `artworkAbort` | `upload_id` | `accepted: true`; safe if already absent; never removes committed images |
| `artworkRead` | `artwork_id` (32 lowercase hex characters), byte `offset` (defaults to 0) | `offset`, total `size`, up to 65536 bytes in `data_base64`; offset 0 also returns `sha256` |
| `artworkRemove` | `song_id`, `expected_artwork_path` | `accepted: true`, confirmed `song` with null artwork |

`SONG.artwork_path` stores `artwork:///` followed by a generated 32-character ID, or null for the existing default artwork. Image files live under `artwork/` beside the configured SQLite database, outside the music directory. Images are immutable PNG/JPEG byte streams stored as private `.image` files. No audio tags or original audio files are edited. Schema version and the four tables remain unchanged.

The backend permits two staged uploads, expires inactive staging after ten minutes when the next artwork request arrives, and removes abandoned staging at startup. Commits verify complete byte count, SHA-256, PNG/JPEG signatures and header dimensions (1?4096 each), and successful GStreamer decoding within five seconds. Validation runs outside the playback/database lock. The image file and containing directory are synced before the database reference commits. A failed update preserves the previous reference; unreferenced images are collected after successful writes/removal and on startup.

Begin and removal require the caller's expected current reference; commit rechecks that reference in a database transaction. Changed references, invalid bytes/offsets/IDs/checksums, and incomplete/expired uploads are rejected. Decoder absence returns `unsupported`; storage failures return `unavailable`. Cleanup after a committed write is best-effort so a cleanup failure does not turn a confirmed save into a reported failure.

Readers may fetch only generated images still referenced by a song. Files are opened without following symlinks; requests never accept a filesystem path. Flutter caches fully downloaded and validated images under the same immutable ID. A lost commit/removal response is reconciled through the existing library snapshot and reserved reference, never by replaying the mutation. Cache failures produce a warning after a confirmed hardware save. A delayed older library snapshot cannot overwrite a subsequently confirmed song receipt.

No new real-time statistics collection or queue behavior is introduced. Reconnect synchronizes existing metadata, and existing view-refresh orchestration updates artwork in library, playback, queue, and statistics presentations. Browser hardware access and platform scaffolding are unchanged.
