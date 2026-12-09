# Changelog

## [1.3.0] - 2026-12-09

### Added
- A Fire TV in deep standby wakes. The DIAL wake (`POST :8009/apps/FireTVRemote`)
  only reaches a device in light standby; in deep standby a Fire TV closes 8009
  and 8080 and answers no ping, while its network card still answers ARP. A wake
  now probes 8009 first, and when it is closed sends a Wake-on-LAN magic packet
  to the device's MAC (UDP port 9, the /24 broadcast and the device itself),
  waits up to 20 s for 8009, then sends the DIAL wake as before.
- The MAC is not stored or typed in: it is read from the host's `/proc/net/arp`
  for the device's IP, which the 8009 probe has just made the kernel resolve.
  Where there is no entry (not Linux, a container without the host's network,
  another subnet) the wake is as before.
- Nothing wakes on its own: the packet goes only where a wake already happened
  (a command, an app sync, pairing).

## [1.2.3] - 2026-12-04

### Fixed
- Refreshing apps through the REST API (`POST /api/devices/{id}/apps/sync`)
  updates Home Assistant's app select. Only the Home Assistant "Refresh Apps"
  button did; the REST call stored the new list and the select kept the old
  options. Every successful sync now republishes the device once, whichever
  way it was asked for.

## [1.2.2] - 2026-12-04

### Fixed
- Prime Video is in the app list after a refresh (#1). A Fire TV leaves its
  built-in Prime Video out of the app list it reports, so a refresh showed
  every app except Prime Video. The refresh now adds Prime Video
  (`com.amazon.avod`) whenever the device listed apps but not Prime Video,
  and keeps one entry if a firmware does list it.
- Prime Video and YouTube launch by their Fire TV packages
  (`com.amazon.avod`, `com.amazon.firetv.youtube`). The built-in list used
  the Android TV packages, which a Fire TV does not have.
- Discovery finds a Fire TV in deep sleep. The scan only looked at devices
  with port 8009 open, and a sleeping Fire TV can shut it. It now reads the
  DIAL description on port 60000 first, which answers while the device
  sleeps and does not wake it. A device counts as a Fire TV when its model
  is `AFT...` or its maker is not Amazon (a Fire TV Edition TV); an Echo Show
  is left out. The discover result names each device.

## [1.2.1] - 2026-11-28

### Fixed
- Deleting a device takes it out of Home Assistant. `DELETE /api/devices/{id}`
  removed the database row but left everything the service had retained for
  the device on the broker: a discovery config per button, the text input,
  the voice entity, the app picker, and the `online` availability. Home
  Assistant kept every deleted or re-paired Fire TV as a dead device. The
  delete now clears all of them with empty retained messages. The old
  removal cleared `homeassistant/media_player/<id>/config`, a topic the
  service never publishes. Devices deleted before this release are not
  cleaned up by it; their topics have to be cleared by hand.
- `/health` and `/status` report the running version. Both had said `1.0.7`
  since 1.0.7.

### Added
- `tests/test_discovery_publisher.cpp`: publishes two devices, deletes one,
  and checks that a fresh subscriber is handed nothing retained for it and
  everything for the other. It fails against 1.2.0. It needs a broker, so it
  is opt-in like the MQTT client tests (`TEST_MQTT_BROKER`); point it at a
  throwaway broker, never the one Home Assistant uses.

## [1.2.0] - 2026-11-20

### Security
- `Device::toJson()` no longer includes the client token. The REST device
  routes already sent only `is_paired` / `has_client_token`, and no HTTP or
  MQTT path calls the model's serializer today, so nothing leaked; this
  closes the door before something does. A test pins `/api/devices` and
  `/api/devices/{id}` to never carry the token.
- Private network details removed from docs, examples, scripts and tests
  (addresses, home paths, user names, container names), and a broker admin
  password that had been committed in a troubleshooting doc. That password
  is still in the git history and must be rotated.
- `MQTT_BROKER_HOST` now defaults to `localhost` and `MQTT_USER` to empty
  (anonymous). Set both explicitly if you relied on the old built-in values.
- The MQTT client and command-history tests no longer reach a hard-coded
  broker and database. They are opt-in (`TEST_MQTT_BROKER`, `TEST_PG_HOST`)
  and skipped otherwise. The history test used to fall back to the
  production database and delete `unittest_%` devices from it.

### Fixed
- `is_paired` no longer outlives the token. When a Fire TV drops its client
  token, every command comes back 401/403, but the service went on reporting
  the device as paired and `/pair/start` refused with 409 until someone knew
  to call `/pair/reset`. A 401/403 on any command now re-checks the token with
  `GET /v1/FireTV/status`, and only a second rejection clears the pairing. A
  late 403 for a token that has since been replaced is ignored, and a sleeping
  or absent device keeps its token. Nothing wakes a device to check.
- Cached clients now follow the token on file. The REST client cache (one
  hour) and the MQTT client cache (no expiry) kept sending the token they were
  built with, so commands after a re-pair still failed with 403.
- Media scan sends the direction in the JSON body the device expects
  (`direction`, `durationInSeconds`, `speed`) instead of a query parameter,
  and spells backward `backward`.
- Pause and stop (REST `media` with `pause`/`stop`, MQTT `media_pause` /
  `media_stop`) send the documented `media?action=play` toggle. The device
  has no `pause` action; nothing documents one.
- Requests send `Content-Type: application/json; charset=utf-8`, which
  `media?action=scan` needs, on both the synchronous and the async path.
- A wrong PIN on `/pair/verify` answers 400 "Incorrect PIN" instead of 500,
  and is no longer resent three times. Only the "OK, token pending" answer is
  retried.
- PINs and client tokens are no longer written to the log.
- The wake request and the reachability probe no longer wake-and-retry
  themselves. A refused connection on port 8009 used to call `wakeAndWait()`
  from inside the wake, recursing without bound.

### Added
- Text input learns which route each device takes. It tries
  `/v1/FireTV/keyboard` (or the route that worked last time) and, if the
  device answers with an error status, `/v1/FireTV/text`. The route that
  works is stored per device. Firmware disagrees here: current Fire OS 8 types
  only through `/keyboard`, while some other firmware needs `/text`. A 401/403
  or no answer does not trigger the fallback. The REST `text` response
  includes the `endpoint` used.
- `text_endpoint` column on `fire_tv_devices` (NULL until learned). It is
  added automatically on start for SQLite, and for PostgreSQL when the
  service user owns the table. Otherwise the service still starts and sends
  text, but does not remember the route until the owner runs
  `ALTER TABLE fire_tv_devices ADD COLUMN text_endpoint VARCHAR(20)`.
- `GET /api/devices/{id}/pair/status?verify=true` checks the token against
  the device and adds `token_check` (`valid`, `rejected`, `inconclusive`).
- `/pair/start` on a device that still holds a token checks it first and
  goes ahead when the device has rejected it.
- `power` navigation action over MQTT (`{"command":"navigate","action":"power"}`),
  a TV power toggle. REST `navigate` already passed it through.

## [1.1.3] - 2026-09-29

### Fixed
- Discovery no longer wakes Fire TVs. When a registered device was missing
  from its IP, every scan woke each unclaimed Fire TV on the subnet to test
  its pairing token, and a Fire TV that wakes powers its TV on over HDMI-CEC.
  One device that was simply switched off kept turning another room's TV back
  on every five minutes. Devices are now identified by their DIAL UDN
  (`:60000/dd.xml`), which answers while asleep and wakes nothing. A device
  whose UDN is not known yet is left alone rather than guessed at.
- Moving a device to its new IP now goes through the device repository, so
  it works on SQLite as well as PostgreSQL (it used to write to PostgreSQL
  directly).
- stdout is line-buffered, so journal timestamps match when a line was
  written instead of when a buffer happened to flush.

### Added
- `dial_udn` column on `fire_tv_devices`, learned while a device sits at its
  registered IP. Added automatically on start for SQLite, and for PostgreSQL
  when the service user owns the table (otherwise run
  `ALTER TABLE fire_tv_devices ADD COLUMN dial_udn VARCHAR(100)` as the owner).

## [1.1.2] - 2026-08-11

### Security
- Credentials removed from the source. The repository is public and carried
  the MQTT password as a compile-time default in `main.cpp` plus both
  PostgreSQL passwords across the tests, docs and `run_service.sh`. All of it
  now comes from the environment. The values remain in the git history, so
  they need rotating to be considered safe.

## [1.1.1] - 2026-08-11

### Fixed
- Live microphone sent nothing after the first few presses. The capture graph
  kept only the ScriptProcessor in a variable; the source and gain nodes were
  locals, and once they were collected the audio callback stopped firing while
  the socket stayed open and healthy, so a session opened and closed with zero
  bytes. Capture now uses an AudioWorklet and every node is retained.
- Audio spoken before the session was ready was dropped. Opening a session
  wakes the device and can take twelve seconds; the button now buffers from the
  moment it is pressed and flushes on ready, and releasing early still sends
  what was captured.
- The page reports how much audio it has sent, so a silent path is visible
  rather than having to be inferred from the service log.

### Added
- `__voiceSelfTest()` on the voice page, which pushes a tone through the same
  send path the microphone uses - the relay can be proven from a machine with
  no microphone.

## [1.1.0] - 2026-08-11

### Added
- Alexa voice control. The device voice channel carries raw PCM at 16 kHz mono
  over a WebSocket on port 9090, never text, so text is synthesised with a
  Wyoming TTS engine (`TTS_HOST`) and streamed to the device microphone.
  Three modes: session bookends, speak text or a file/URL, and a live relay.
- Live microphone relay at `/ws/voice`, with a push-to-talk page at
  `static/voice.html`. Needs TLS, so an optional listener was added behind
  `API_SSL_PORT` — browsers only grant a microphone to a secure context.
- Press and hold. Navigation can now send a keyDown/keyUp pair, which is what
  makes the device repeat a key; `POST /api/devices/:id/hold` and `/key`.
- Installed app list from the device itself via `appsV2`, stored by
  `AppSyncService` and exposed as `POST /api/devices/:id/apps/sync`. Home
  Assistant gets a select entity holding the real apps.
- Home Assistant dashboard rebuilt over the REST API, in `homeassistant/`.

### Changed
- A sleeping device is now woken and the command retried once, in both the
  synchronous client and the async one. Only a refused connection triggers it;
  retrying a timeout only doubles the wait for a device that is absent.
- Requests use a 2 second connect timeout, so an unreachable device fails fast
  instead of burning the full command timeout.

### Removed
- ADB. Its only purpose was listing installed apps, which `appsV2` now does
  without debugging mode or port 5555. `Device::adb_enabled` and the
  `discovered_via_adb` column are gone.

### Fixed
- `device_apps` was missing `sort_order` while `getAppsForDevice` selected it,
  so that query had been failing on PostgreSQL and no app list ever reached
  Home Assistant.
- Four test suites initialised the database service but never wired it into the
  repositories, so every repository call short-circuited and the controllers
  answered 500 — and the fallback pointed at the production database. Each now
  builds its own in-memory SQLite. Suite goes 6/10 to 10/10.
- `SELECT *` on `fire_tv_devices` replaced with explicit column lists; the
  SQLite parser reads by position and would have misaligned every field.

## [1.0.7] - 2026-08-09

### Fixed
- **Connection pool leaked a slot on every failed reconnect**: when `acquire()` popped a dead connection and could not replace it, it threw without returning the slot to the pool. A database outage therefore drained the pool permanently — once all 8 slots were lost the queue stayed empty forever and every subsequent query blocked for the full 5s timeout and reported `Connection pool timeout: no connection available within 5000ms`, **even after PostgreSQL came back**. The service reported `status: degraded` / `database: disconnected` from 2026-08-06 23:42 until manually restarted (4602 failed queries). The pool now tracks how many connections it owns, frees the slot on every failure path, and refills on demand — so it recovers by itself once the database returns, and a pool built while the database is down is no longer permanently dead.
- **Connectivity errors were reported as pool timeouts**: an unreachable database produced a misleading `Connection pool timeout` after a 5s wait instead of the actual connection error. Real errors now surface immediately.

### Added
- `tests/test_connection_pool.cpp` — regression coverage for the leak (fails against the old pool), plus RAII return, capacity stability across 50 acquire/release cycles, and on-demand refill. Live-database cases skip cleanly when no PostgreSQL is reachable; override the DSN with `TEST_PG_DSN`.
- `ConnectionPool::liveCount()` for pool diagnostics.

## [1.0.5] - 2026-05-03

### Added
- **Discovery UI**: Devices page now has a scan button that discovers Fire TVs on the network and lets you add them directly from results

### Fixed
- **Pairing flow**: fixed bug in pairing process that prevented successful device pairing
- **Service template**: sanitized `hms-firetv.service` — hardcoded credentials replaced with `CHANGE_ME` placeholders, username replaced with `%i` specifier, path corrected to `projects/hms-firetv/build/`

## [1.0.4] - 2026-04-28

### Fixed
- **Web UI controls broken**: Frontend called `/api/devices/{id}/navigation` and `/keyboard` but backend routes were `/navigate` and `/text` — commands silently returned SPA HTML instead of JSON
- **SPA fallback masking API 404s**: Drogon custom error handler now returns JSON 404 for `/api/*`, `/health`, `/status` paths instead of serving `index.html`

## [1.0.3] - 2026-04-17

### Added
- Angular 21 web UI replacing vanilla JS frontend (dashboard, remote, devices, apps, settings)
- DiscoveryService: automatic Fire TV IP detection via port 8009 probing + token-based matching
- Favorite apps quick-launch on Remote Control page
- SPA fallback in Drogon for Angular routing
- Enriched `/status` endpoint with DB/MQTT connection state and device counts
- `build_and_deploy.sh` script with env variable support
- GitHub Actions release workflow for binary artifacts

### Changed
- Dockerfile upgraded to 3-stage build (Angular + C++ + runtime)
- Static file cache enabled (1 hour TTL)

## [1.0.2] - 2026-03-05

### Fixed
- **MQTT reconnect zombie bug**: After connection loss, paho auto-reconnect restored TCP but
  `connected_` flag stayed `false` (no `set_connected_handler`). Service became deaf — running
  but unable to publish or receive commands. Added `onReconnected()` callback that restores
  `connected_` and re-subscribes all device topics (lost due to `clean_session=true`).
- **Pre-existing linker error**: Fixed paho-mqttpp3 CMake target mismatch that prevented main
  binary from building.

## [1.0.1] - 2026-02-25

### Added
- Multi-arch Docker image (amd64 + arm64) published to GHCR
- GitHub Actions CI/CD workflow for automated builds
- `.dockerignore` for optimized Docker context
- `VERSION` file for image tagging

### Changed
- Dockerfile rewritten: Debian trixie base with repo packages (no source builds)
- CMakeLists.txt: use PahoMqttCpp cmake target instead of hardcoded path
- Tests made optional via `BUILD_TESTS` cmake option

### Organized
- 18 documentation files moved from root to `docs/`

## [1.0.0] - 2026-02-03

### Added
- Initial release: Fire TV control via ADB + MQTT + REST API
- Background logger with LRU cache
- Connection pool for PostgreSQL
- Device auto-detection and wake support
- MQTT command handler with extensible architecture
- Drogon-based REST API on port 8888
