# SimpleLogs 1.3.0

A DLT Viewer-inspired systemd journal viewer for Linux, written in C++20. The HTML, CSS and JavaScript interface is embedded in a raw string in `src/ui.hpp`. No Node.js, CDN, separate web files or external web server is required at runtime.

## What's new in 1.3.0

Real-time WebSocket streaming replaces periodic HTTP log polling. Each captured entry wakes the server poll loop through Linux eventfd. Clients subscribe once, receive pushed records and acknowledge frames. Reconnection resumes after the last complete page; epoch changes reload retained history. Independent positive/negative filters, row colors and all previous viewer controls remain available. All project-owned documentation and interface text are in English.

## Build

Ubuntu/Debian:

```sh
sudo apt install build-essential cmake git pkg-config libssl-dev libjson-c-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
ctest --test-dir build --output-on-failure
./build/simplelogs 9090
```

Fedora/RHEL (requires a C++20 compiler and CMake 3.20 or newer):

```sh
sudo dnf install gcc-c++ cmake git pkgconf-pkg-config openssl-devel json-c-devel
```

The first configuration from a ZIP initializes a local Git repository if `.git` is missing, registers and downloads `https://github.com/aneury1/simple_server.git` as a real submodule in `third_party/simple_server`, using the `master` branch. If a gitlink is already registered, it runs `git submodule update --init --recursive`. The HTTP and WebSocket components are built statically using the `simple_server::websocket` target from the published 7.6.0 API. The WebSocket listener serves both HTTP and WebSocket traffic on the same port. `cmake/RealtimeWebsocket.cmake` generates a build-tree copy of the upstream event loop with an eventfd wake descriptor and per-wake dispatch. It does not modify the Git submodule. Configuration fails explicitly if the expected upstream implementation has changed. The initial checkout follows `master`; for reproducible builds, retain and commit the generated gitlink. The ZIP does not include the dependency or a pinned commit.

To use a local library checkout or build offline:

```sh
cmake -S . -B build -DSIMPLE_SERVER_SOURCE=/path/to/simple_server
```

## Run

```sh
./build/simplelogs 9090
./build/simplelogs 9090 --history 5000 --capacity 100000 --memory-mb 128
sudo cmake --install build --prefix /usr/local
simplelogs 9090
```

The HTTP server binds to IPv4 `0.0.0.0`. Open `http://localhost:9090` or `http://SERVER_IP:9090`. The port argument is required.

**Default behavior:** `journalctl --follow --lines=all --output=json --all --no-pager`, with no server or browser record or memory limit. All accessible local journal entries are read (including all boots retained by journald), not just the last 2,000 messages. `--history N` limits the initial history; `--history 0` receives only new events. `--capacity N` and `--memory-mb N` optionally limit the server buffer; `0` means unlimited. The browser does not automatically discard entries. Messages are not truncated by SimpleLogs. **Warning:** unlimited retention uses RAM proportional to history size and can exhaust memory on high-volume systems; enable limits if needed. No persistent storage outside the journal is provided.

**Transport:** the browser connects to `/ws/logs` on the same port as the embedded page. It uses `ws://` for HTTP and `wss://` for HTTPS. The old `/api/logs/ID/LIMIT/EPOCH` polling path is no longer used or registered; the diagnostic HTTP API is `GET /api/logs?after=0&limit=10&epoch=`. HTTP uses the WebSocket server's exact-route matching and query parser. The earlier legacy parser build-tree compatibility patch remains for the linked HTTP component.

### Permissions and security

Without a password, anyone who can reach the port can read the logs. Do not expose it to the Internet. To access the system journal without running as root, add the running account to `systemd-journal` and start a new login session. Verify permissions with `journalctl -n 10`.

```sh
sudo usermod -aG systemd-journal "$USER"
# Log out and log back in.
read -rs -p 'SimpleLogs password: ' SIMPLELOGS_PASSWORD; echo
export SIMPLELOGS_PASSWORD
export SIMPLELOGS_USER=logs
simplelogs 9090
```

Optional HTTP Basic authentication (default username `logs`) protects the page and API. Basic authentication does not encrypt credentials or logs: use HTTPS through a reverse proxy and restrict port 9090 to authorized networks using a firewall. The API does not allow deleting or altering journal entries. Avoid recording secrets or payment information in journald. The upstream WebSocket server multiplexes up to 256 connections in its poll loop. It is not intended for public exposure without a reverse proxy and access restrictions. A random process-scoped token from the protected `/api/stream-token` endpoint is required before WebSocket log data is sent. The token is fetched once per connection or reconnection, never placed in the URL, and expires when the server restarts. Basic authentication and the token do not encrypt traffic. The application does not store the password on disk.

## User interface

- Virtualized table with index, local timestamp (source precision in microseconds), application, unit, PID, priority and payload.
- Multi-select application filter (no selection means all applications), application/unit search, literal, exact or JavaScript regex payload matching, case sensitivity, include-filter inversion, timestamp range and priority.
- Independent negative filter: exclude multiple patterns (one per line, OR logic), matching payload, application, unit or any of those fields. Contains, Exact and Regex modes, independent case sensitivity, and an enable/disable switch that preserves entered patterns. Exclusions combine with positive filters, including during live capture. They hide records without deleting data from the server or browser. Exports include only filtered results. Negative filters start empty on every page load. Clear exclusions removes only negative expressions; Reset filters restores all filters. An invalid regex reports its line number and preserves the last valid view until corrected or disabled.
- Row color rules by application, unit or payload (literal, exact or regex). The first matching rule takes precedence; otherwise, priority coloring applies. Rules and theme are stored in localStorage.
- Auto-scroll, visual pause, local view clearing, history reload, record details, copy and TXT/CSV/JSON export of filtered results.
- Pausing does not stop server capture or browser reception; it freezes the table until resumed. Manual filter changes can refresh the view while paused. Regex matching runs locally; avoid expressions with catastrophic backtracking.

### Negative filter example

Set **Payload filter** to `ERROR|timeout` in Regular expression mode. In **Negative filter (exclude)**, select Regular expression and enter:

```text
heartbeat|healthcheck
retry [0-9]+
```

A record is displayed only if it matches the inclusion criteria and none of the enabled exclusions. Uncheck **Enable negative filter** to restore the excluded records without clearing the patterns. Use Contains mode for plain text (for example `heartbeat`, `keepalive` or `DEBUG`). Use Exact value to exclude only complete matching field values, such as a specific application name.

## Architecture

```text
systemd-journald
   -> journalctl --follow --output=json --all --no-pager
   -> POSIX pipe + std::jthread
   -> JSON parsing + mutex-protected buffer (optional limits)
   -> eventfd wakes simple_server::websocket poll loop
   -> /ws/logs (same 0.0.0.0:PORT as HTTP)
   -> pushed log pages + per-frame ACK
   -> HTML/JS: virtualized table, coalesced rendering (~30 ms)
```

`SYSLOG_IDENTIFIER` identifies the application, falling back to `_COMM`, `_SYSTEMD_UNIT` or `_SYSTEMD_USER_UNIT`. The displayed context is the systemd unit, not an actual DLT CTID. `__REALTIME_TIMESTAMP` is the journald timestamp and `MESSAGE` is the payload. No temporary log file or shell is used to launch journalctl. The collector restarts on unexpected exit and requests the last known cursor. If it repeatedly fails, it requests history again; duplicates or gaps may occur. The cursor is not persisted across SimpleLogs restarts, and visible history depends on retained and accessible journal entries and optional buffer limits. This is not a persistent archive and does not guarantee zero loss if the journal rotates or event throughput exceeds limits.

### WebSocket protocol

1. `GET /api/stream-token` returns `{"token":"..."}`. This endpoint uses the same optional Basic authentication as the HTML and diagnostic API.
2. Open `ws://SERVER:PORT/ws/logs` (or `wss://` through a TLS proxy). Send the text message `subscribe TOKEN 0 initial` to replay retained history, or `subscribe TOKEN LAST_ID EPOCH` to resume after a disconnect.
3. The server pushes a JSON page containing `entries`, `epoch`, `first`, `last`, `next`, `more`, `gap`, `reset`, `retained`, `dropped`, `state`, `detail`. Send the text message `ack` after each frame. Pages have up to 1,000 entries and approximately 1 MiB of record data before serialization. Large pages are split into JSON frames `{"chunk":"BASE64_BYTES","final":false}`; the final frame has `final:true`. Concatenate decoded bytes, then decode UTF-8 and parse JSON. This avoids the upstream 1 MiB WebSocket frame limit without truncating large records. Acknowledge each chunk, and advance the resume cursor only after the complete page is processed.
4. New entries and collector status changes wake the socket poll loop immediately. During idle periods, a status page is sent approximately every 10 seconds. An unacknowledged client is removed from the subscription after 30 seconds; the browser reconnects on error or timeout and requests the missing retained entries. No periodic HTTP requests are made for logs.
5. Multiple clients maintain independent cursors and at most one frame awaiting acknowledgment. Slow clients do not block collection. If entries are evicted due to configured limits, a gap is reported; server restarts are identified by epoch. Filters are local to the browser. Closing or pausing the viewer never stops the collector.

This is event-driven streaming, not a hard real-time guarantee: system scheduling, network latency, backlog, and browser processing affect delivery. Rendering is coalesced at roughly 30 ms to avoid a redraw for every record. Unlimited retention still uses memory proportional to history size. Use retention options if required.

`GET /api/logs?after=0&limit=10&epoch=` remains available for diagnostics (maximum 100 entries per HTTP page). Very large JSON pages can exceed the upstream HTTP response limit; WebSocket streaming handles those pages with chunks. `/api/health` reports collector status.

For an HTTPS reverse proxy, forward WebSocket upgrades on `/ws/logs` using HTTP/1.1 and the `Upgrade` and `Connection` headers. The browser automatically chooses `wss://` when the viewer is served via HTTPS.

## Optional systemd service

```sh
sudo useradd --system --no-create-home --shell /usr/sbin/nologin simplelogs
sudo usermod -aG systemd-journal simplelogs
sudo install -m 0644 systemd/simplelogs.service /etc/systemd/system/simplelogs.service
sudo systemctl daemon-reload
sudo systemctl enable --now simplelogs
```

First configure `/etc/simplelogs.env` with permissions 0600 to enable authentication (`SIMPLELOGS_USER=logs` and `SIMPLELOGS_PASSWORD=...`), and configure the firewall/proxy. Edit the port in `ExecStart` as needed. The unit expects the binary at `/usr/local/bin/simplelogs`. `StandardOutput=null` prevents HTTP access messages from becoming new journal entries; errors remain available in the journal. `KillMode=mixed` allows SimpleLogs to shut down its child process.

## Tests and validation

Offline tests (without downloading simple_server):

```sh
cmake -S . -B build-core -DSIMPLELOGS_CORE_ONLY=ON
cmake --build build-core -j
ctest --test-dir build-core --output-on-failure
# Optional: install Playwright; requires Chromium at /usr/bin/chromium.
python3 -m pip install playwright
python3 tests/browser_smoke.py
# Optional real loopback transport test on an unrestricted host:
python3 -m pip install aiohttp
python3 tests/browser_websocket_integration.py
```

Core tests cover JSON parsing, priorities, binary messages, pagination, memory limits, retention of more than 50,000 entries, large payloads and simulated collector recovery. `live_tests` exercises the C++ subscription hub, eventfd notifications, authorization, immediate dispatch, ACK backpressure, reconnect, epoch reset and lossless 1.3 MB record chunking. `browser_smoke.py` exercises the browser using a simulated WebSocket transport, including reconnection, chunk decoding, filters and exports; it checks that no HTTP log polling takes place. Both core tests and the simulated browser test passed in the development environment. The real loopback Chromium test is included but could not run here because Chromium blocked local network navigation. Full upstream linking and testing on an active systemd journal remain unverified here because GitHub cloning is blocked.

After building the executable, run this manual integration test on the same host as SimpleLogs:

```sh
logger -t simplelogs-demo 'INFO: live message'
logger -t simplelogs-demo -p user.err 'ERROR: test timeout'
logger -t simplelogs-demo 'heartbeat: alive'
curl -i "http://127.0.0.1:9090/api/logs?after=0&limit=5"
python3 -m pip install websockets
python3 tests/websocket_smoke.py http://127.0.0.1:9090
```

Filter by `simplelogs-demo` in the UI and enter `heartbeat` in the negative filter. Verify that heartbeat messages disappear, and reappear when exclusions are disabled. Close the browser, generate more entries and reopen it to verify that capture is independent of the browser.
