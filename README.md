# uloghaul

Automatic flight log downloader and pipeline ingestor over MAVLink FTP. Downloads PX4 (`.ulg`) and ArduPilot (`.BIN`) flight logs from the autopilot, verifies stability and file integrity, stores state in SQLite, uploads to Flight Review instances (local and/or remote), and optionally triggers downstream pipeline hooks.

## How It Works

`uloghaul` does **not** blindly mirror an entire SD card on first boot. Instead:

- **Logs that appear while `uloghaul` is watching** are automatically downloaded, verified, and queued for upload / post-ingest hooks.
- **On a fresh database**, only the newest log is queued automatically (`download.latest_on_first_start = true`). Older logs remain indexed and fetchable on demand via the HTTP API.
- **SD card swap protection**: if a single listing discovers more than `download.max_auto_queue` new logs, `uloghaul` treats it as an unseen card and queues only the newest log.
- **Event-driven discovery**: `uloghaul` does not continuously poll the vehicle. It inspects the vehicle log directory on connection/reconnect, when flight/logging activity settles (`MAV_SYS_STATUS_LOGGING` on PX4 v1.16+ or disarm transition), and on explicit `POST /refresh` requests.
- **Two-pass size stability**: a log is only considered ready once two consecutive directory listings report the exact same byte size, preventing partial downloads of an active flight log.
- **Flight-safe transfers**: downloads and uploads pause while the vehicle is armed so SD card and telemetry bandwidth are never contested during flight.

## HTTP API

By default `uloghaul` exposes a local JSON/SSE control API on `127.0.0.1:3005` (`[api]` in `config.toml`):

| Method & Path | Description |
| --- | --- |
| `GET /status` | Connection, armed/logging state, active transfer progress, and configured upload targets |
| `GET /logs` | All known logs with download, local file, and per-target upload state |
| `GET /events` | Server-Sent Events (`text/event-stream`) streaming live status and log updates |
| `POST /refresh` | Trigger an immediate two-pass vehicle directory listing |
| `POST /logs/download` | Queue specific `{"ids": [1, 2]}` or `{"all": true}` (pass `"upload": false` to fetch only) |
| `POST /logs/upload` | Queue uploads for `{"ids": [1, 2]}` or `{"all": true}` across enabled or named `"targets"` |
| `POST /logs/cancel` | Cancel pending download/upload requests for `{"ids": [1, 2]}` |
| `DELETE /logs/{id}/file` | Delete a downloaded log file from local disk while preserving database history |

## Configuration

`uloghaul` resolves its configuration in the following order:
1. `--config <path>` or `--config=<path>`
2. `~/.config/uloghaul/config.toml`
3. `/etc/uloghaul/config.toml`

See [`config.toml`](config.toml) for all options, including `[upload] post_ingest_cmd` for handing downloaded logs off to downstream telemetry pipelines (for example, `meala ingest {path}`).

## Building & Testing

Dependencies:
- C++20 compiler (GCC 11+ / Clang 14+)
- CMake 3.16+
- OpenSSL 3.0.2+ (`libssl-dev`)
- SQLite3 (`libsqlite3-dev`)
- MAVSDK (`libmavsdk-dev`)

```bash
make          # Release build -> build/uloghaul
make test     # Build and run unit tests
make install  # Install binary to /usr/local/bin/uloghaul and default config to /etc/uloghaul/config.toml
```
