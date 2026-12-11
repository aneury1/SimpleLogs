# SimpleLogs 1.2.0

A DLT Viewer-inspired systemd journal viewer for Linux, written in C++20. The HTML, CSS and JavaScript interface is embedded in a raw string in `src/ui.hpp`. No Node.js, CDN, separate web files or external web server is required at runtime.

## What's new in 1.2.0

An independent negative filter excludes unwanted patterns while keeping positive filters active. The entire project-owned interface, documentation, source comments and diagnostic messages are in English.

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

The first configuration from a ZIP initializes a local Git repository if `.git` is missing, registers and downloads `https://github.com/aneury1/simple_server.git` as a real submodule in `third_party/simple_server`, using the `master` branch. If a gitlink is already registered, it runs `git submodule update --init --recursive`. Only the HTTP component is built, using the `simple_server::http` target from the published 7.6.0 API. The initial checkout follows `master`; for reproducible builds, retain and commit the generated gitlink. The ZIP does not include the dependency or a pinned commit.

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

**HTTP compatibility fix:** the legacy simple_server query parser splits queries on `;` and assumes every parameter has a value, causing failures with `&` and empty parameters. CMake generates a corrected copy of `simple_server_utils.cpp` in the build directory when it detects that parser, without modifying the submodule. Polling also uses a query-free path (`/api/logs/0/1000/initial`). Previous API query parameters remain supported. HTTP errors and journalctl stderr are reported separately in the status bar. The corrected parser accepts `&`, `;` and empty values; it does not URL-decode values (this API uses numbers and an ASCII identifier).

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

Optional HTTP Basic authentication (default username `logs`) protects the page and API. Basic authentication does not encrypt credentials or logs: use HTTPS through a reverse proxy and restrict port 9090 to authorized networks using a firewall. The API does not allow deleting or altering journal entries. Avoid recording secrets or payment information in journald. The upstream server uses a thread per connection; it is not intended for public exposure without a proxy and additional limits. The application does not store the password on disk.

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
   -> simple_server::http (0.0.0.0:PORT)
   -> GET /api/logs/ID/1000/EPOCH
   -> HTML/JS: incremental polling every ~750 ms, virtualized table
```

`SYSLOG_IDENTIFIER` identifies the application, falling back to `_COMM`, `_SYSTEMD_UNIT` or `_SYSTEMD_USER_UNIT`. The displayed context is the systemd unit, not an actual DLT CTID. `__REALTIME_TIMESTAMP` is the journald timestamp and `MESSAGE` is the payload. No temporary log file or shell is used to launch journalctl. The collector restarts on unexpected exit and requests the last known cursor. If it repeatedly fails, it requests history again; duplicates or gaps may occur. The cursor is not persisted across SimpleLogs restarts, and visible history depends on retained and accessible journal entries and optional buffer limits. This is not a persistent archive and does not guarantee zero loss if the journal rotates or event throughput exceeds limits.

The API returns `entries`, `epoch`, `first`, `last`, `next`, `more`, `gap`, `reset`, `retained`, `dropped`, `state`, `detail`. `/api/logs/0/1000/initial` (or `?after=0&limit=1000`) loads from the oldest retained record; pages are limited to 1,000 entries and approximately 1 MiB of record data before JSON serialization. `epoch` detects restarts; `gap` indicates that a consumer has fallen behind the buffer. Capture continues even without clients. Filters are local and do not reduce the data received by an authorized browser.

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
```

Core tests cover JSON parsing, priorities, binary messages, pagination, memory limits, retention of more than 50,000 entries, payloads larger than 32 KiB, and simulated process restart, cursor recovery and shutdown. Chromium tests use a mock API to cover positive and negative filters, invalid regex, row colors, safe text rendering, filtered exports, pause/resume and incremental messages. The HTTP query parser compatibility fix was also tested in isolation in the previous release. Full linking against the actual upstream library and testing on a running systemd journal remain to be verified on a Linux host with access to GitHub and journald; earlier development attempts were blocked by restricted network access.

After building the executable, run this manual integration test on the same host as SimpleLogs:

```sh
logger -t simplelogs-demo 'INFO: live message'
logger -t simplelogs-demo -p user.err 'ERROR: test timeout'
logger -t simplelogs-demo 'heartbeat: alive'
curl -i http://127.0.0.1:9090/api/logs/0/5/initial
python3 tests/http_smoke.py http://127.0.0.1:9090
```

Filter by `simplelogs-demo` in the UI and enter `heartbeat` in the negative filter. Verify that heartbeat messages disappear, and reappear when exclusions are disabled. Close the browser, generate more entries and reopen it to verify that capture is independent of the browser.
